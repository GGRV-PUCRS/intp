/* SPDX-License-Identifier: MIT */
/*
 * plugin_loader.c — dlopen-based plugin loader (ADR-0004).
 *
 * Flow per plugin: trust-gate the dir + .so -> dlopen(RTLD_NOW|RTLD_LOCAL)
 * -> dlsym(intp_plugin_descriptor) -> validate ABI range + kind +
 * requirements (BEFORE running plugin code) -> optional
 * intp_plugin_self_test() -> init() -> metrics into the schema, or
 * shutdown() for a name that a plugin cannot have -> register.
 *
 * Trust model (the dlopen of a .so is arbitrary code execution): a plugin
 * directory and the .so itself must be owned by root (or, for user dirs
 * like --plugin-dir / $XDG_DATA_HOME, by the invoking user) and must not
 * be writable by everyone, nor, in the system dirs, by a group. When intp can
 * have more rights than the user who started it (setuid, file capabilities),
 * user-controlled dirs are skipped entirely. The self-test is a smoke gate,
 * not a sandbox.
 */

#include "plugin_loader.h"

#include <sys/auxv.h>
#include <sys/stat.h>

#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../output/prom_common.h"
#include "../plugins/portable-metrics/portable.h"
#include "core.h"

#define SO_PREFIX "intp-plugin-"
#define SCAN_MAX  64

/* Log at -v (level 1) and up; default runs stay quiet. */
static void plog(int min_level, const char *fmt, ...)
{
	if (intp_core_log_level() < min_level)
		return;

	va_list ap;

	va_start(ap, fmt);
	fputs("intp: plugin: ", stderr);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
}

/* The plugins that the operator named. */
struct plugin_choice {
	const char *const *enabled;  /* load only these, if any */
	const char *const *disabled; /* do not load these */
	unsigned long long found;    /* bit i: there is a disabled[i] */
};

/* Index of `name` in the list, or -1. */
static int name_index(const char *const *list, const char *name)
{
	for (int i = 0; list && list[i]; i++)
		if (strcmp(list[i], name) == 0)
			return i;
	return -1;
}

static bool is_disabled(struct plugin_choice *choice, const char *name)
{
	int i = name_index(choice->disabled, name);

	if (i < 0)
		return false;
	if (i < 64)
		choice->found |= 1ULL << i;
	plog(2, "%s: disabled by request", name);
	return true;
}

static struct intp_plugin_set *set_of(struct intp_ctx *ctx)
{
	if (!ctx->plugins)
		ctx->plugins = calloc(1, sizeof(struct intp_plugin_set));
	return ctx->plugins;
}

static bool provider_loaded(struct intp_ctx *ctx, const char *name)
{
	struct intp_plugin_set *set = ctx->plugins;

	if (!set)
		return false;
	for (size_t i = 0; i < set->n_providers; i++)
		if (strcmp(set->providers[i].desc->name, name) == 0)
			return true;
	return false;
}

/* Writable bits the loader refuses. System dirs (root-owned) must not be
 * group- or other-writable. A user-supplied dir (--plugin-dir / $XDG) is
 * the user's responsibility, so only world-writable is refused there
 * (umask 002 makes a user's own private-group dirs group-writable). */
static mode_t forbidden_write(bool allow_euid)
{
	return allow_euid ? (mode_t)S_IWOTH : (mode_t)(S_IWGRP | S_IWOTH);
}

/* Owned by root, or (user dirs only) by us; not writable by others. */
static bool owner_ok(const struct stat *st, bool allow_euid)
{
	if (st->st_mode & forbidden_write(allow_euid))
		return false;
	if (st->st_uid == 0)
		return true;
	return allow_euid && st->st_uid == geteuid();
}

static bool requirements_ok(const struct intp_plugin_requirements *r)
{
	if (r->needs_btf && access("/sys/kernel/btf/vmlinux", R_OK) != 0)
		return false;
	if (r->needs_paths) {
		for (const char *const *p = r->needs_paths; *p; p++)
			if (access(*p, R_OK) != 0)
				return false;
	}
	/* min_kernel / vendor_filter checks are deferred (M4 follow-up);
	 * the conservative default is to load and let the plugin's own
	 * self_test / init fail closed on an unsupported host. */
	return true;
}

bool intp_plugin_abi_fits(uint32_t min, uint32_t max, uint32_t host)
{
	return min <= host && host <= max;
}

/* Whether two metrics are one series for Prometheus, as "a.b" and "a-b" of the
 * same unit are. One that is declared without a unit can have any. */
static bool same_series(const char *a, enum intp_unit unit_a, const char *b,
			enum intp_unit unit_b)
{
	char name_a[INTP_PROM_NAME_LEN], name_b[INTP_PROM_NAME_LEN];

	return (unit_a == unit_b || !unit_a || !unit_b) &&
	       strcmp(intp_prom_short_name(name_a, sizeof(name_a), a),
		      intp_prom_short_name(name_b, sizeof(name_b), b)) == 0;
}

/* Why a plugin cannot have the metric m, or NULL when it can. */
static const char *refusal(const struct intp_ctx *ctx,
			   const struct intp_metric_schema *m)
{
	if (intp_core_own_name(m->name))
		return "is in a namespace of intp";
	if (!strchr(m->name, '.'))
		return "has no namespace";
	if (strlen(m->name) >= INTP_PROM_NAME_LEN)
		return "has a name that is too long";
	for (size_t i = 0; i < ctx->schema_len; i++) {
		const struct intp_metric_schema *old = &ctx->schema[i];

		if (strcmp(old->name, m->name) == 0 ||
		    same_series(old->name, old->unit, m->name, m->unit))
			return "is there already";
	}
	/* Also when intp does not measure these now. */
	for (size_t i = 0; i < intp_portable_count(); i++)
		if (same_series(intp_portable_name(i), intp_portable_unit(i),
				m->name, m->unit))
			return "has the name of one of intp in Prometheus";
	if (same_series("scrape.staleness", INTP_UNIT_SECONDS, m->name,
			m->unit))
		return "has the name of one of --serve in Prometheus";
	return NULL;
}

/* Put the metrics that a plugin declares into the schema. Returns false when
 * it cannot have one of them, which is told without -v too. */
static bool add_metrics(struct intp_ctx *ctx, struct intp_plugin_ctx *pc)
{
	const struct intp_metric_schema *m = pc->desc->metrics;

	pc->first = ctx->schema_len;
	for (; m && m->name; m++) {
		const char *why = refusal(ctx, m);

		if (!why && intp_core_schema_add(ctx, m) != 0)
			why = "does not fit in the memory";
		if (why) {
			fprintf(stderr,
				"intp: %s is not loaded: its metric '%s' %s\n",
				pc->origin, m->name, why);
			ctx->schema_len = pc->first;
			return false;
		}
	}
	pc->n_metrics = ctx->schema_len - pc->first;
	return true;
}

/* These return whether the plugin is in use now. */
static bool register_provider(struct intp_ctx *ctx, void *handle,
			      const struct intp_plugin_descriptor *desc,
			      const char *path)
{
	struct intp_plugin_set *set = set_of(ctx);

	if (!set || set->n_providers >= INTP_MAX_PLUGINS) {
		plog(1, "%s: too many plugins; skipping", path);
		return false;
	}

	struct intp_plugin_ctx *pc = &set->providers[set->n_providers];

	memset(pc, 0, sizeof(*pc));
	pc->handle = handle;
	pc->desc = desc;
	snprintf(pc->origin, sizeof(pc->origin), "%s", path);

	if (desc->vt.metric_provider.init &&
	    desc->vt.metric_provider.init(pc) != 0) {
		plog(1, "%s: init() failed; skipping", path);
		return false;
	}
	/* After init(), which can fill the table of the metrics. */
	if (!add_metrics(ctx, pc)) {
		if (desc->vt.metric_provider.shutdown)
			desc->vt.metric_provider.shutdown(pc);
		return false;
	}
	pc->initialized = true;
	set->n_providers++;
	plog(2, "loaded metric-provider '%s' (%s)", desc->name, path);
	return true;
}

static bool start_plugin(struct intp_ctx *ctx, void *h,
			 const struct intp_plugin_descriptor *desc,
			 const char *path)
{
	int (*self_test)(void) = dlsym(h, "intp_plugin_self_test");

	if (self_test && self_test() != 0) {
		plog(1, "%s: self-test failed; skipping", path);
		return false;
	}
	if (desc->kind == INTP_PLUGIN_KIND_METRIC_PROVIDER)
		return register_provider(ctx, h, desc, path);

	/* Output-sink and backend plugins need, respectively, sink-ctx
	 * dispatch plumbing and frozen-core selection surgery; both are
	 * deferred past the metric_provider keystone (ADR-0004). */
	plog(1, "%s: only metric-provider plugins load today; skipping", path);
	return false;
}

static void load_one(struct intp_ctx *ctx, const char *dir, const char *fname,
		     uid_t dir_owner, bool allow_euid,
		     struct plugin_choice *choice)
{
	char path[PATH_MAX], name[NAME_MAX + 1];

	/* dlopen() runs the constructors: go by the name of the file first. */
	snprintf(name, sizeof(name), "%.*s",
		 (int)(strlen(fname) - strlen(SO_PREFIX ".so")),
		 fname + strlen(SO_PREFIX));
	if (is_disabled(choice, name))
		return;
	if (snprintf(path, sizeof(path), "%s/%s", dir, fname) >=
	    (int)sizeof(path))
		return;

	struct stat st;

	if (stat(path, &st) != 0)
		return;
	if (st.st_mode & forbidden_write(allow_euid)) {
		plog(1, "skip %s: writable by others", path);
		return;
	}
	if (st.st_uid != 0 && st.st_uid != dir_owner) {
		plog(1, "skip %s: owner does not match the plugin dir", path);
		return;
	}

	void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);

	if (!h) {
		plog(1, "dlopen %s: %s", path, dlerror());
		return;
	}

	const struct intp_plugin_descriptor *desc =
		dlsym(h, "intp_plugin_descriptor");

	if (!desc) {
		plog(1, "%s: no intp_plugin_descriptor symbol", path);
		dlclose(h);
		return;
	}

	/* Validate BEFORE running any plugin code beyond constructors. */
	if (!intp_plugin_abi_fits(desc->abi_min, desc->abi_max,
				  INTP_PLUGIN_ABI_VERSION)) {
		plog(1, "%s: ABI v%u-%u incompatible (host v%u)", path,
		     desc->abi_min, desc->abi_max, INTP_PLUGIN_ABI_VERSION);
		dlclose(h);
		return;
	}
	if (desc->kind != INTP_PLUGIN_KIND_BACKEND &&
	    desc->kind != INTP_PLUGIN_KIND_METRIC_PROVIDER &&
	    desc->kind != INTP_PLUGIN_KIND_OUTPUT_SINK) {
		plog(1, "%s: unknown plugin kind %d", path, (int)desc->kind);
		dlclose(h);
		return;
	}
	if (!desc->name) {
		plog(1, "%s: descriptor has no name", path);
		dlclose(h);
		return;
	}

	if (is_disabled(choice, desc->name)) {
		dlclose(h);
		return;
	}
	if (choice->enabled && choice->enabled[0] &&
	    name_index(choice->enabled, desc->name) < 0) {
		dlclose(h);
		return; /* allowlist active and this isn't on it */
	}
	if (provider_loaded(ctx, desc->name)) {
		dlclose(h);
		return; /* first (highest-precedence dir) wins */
	}
	if (!requirements_ok(&desc->requires)) {
		plog(1, "%s: host requirements not met; skipping", desc->name);
		dlclose(h);
		return;
	}

	if (!start_plugin(ctx, h, desc, path))
		dlclose(h);
}

static int cmp_name(const void *a, const void *b)
{
	return strcmp((const char *)a, (const char *)b);
}

static void scan_dir(struct intp_ctx *ctx, const char *dir, bool allow_euid,
		     struct plugin_choice *choice)
{
	struct stat st;

	if (!dir || !dir[0] || stat(dir, &st) != 0)
		return; /* missing dir: silent */
	if (!S_ISDIR(st.st_mode))
		return;
	if (!owner_ok(&st, allow_euid)) {
		plog(1, "skip plugin dir %s: untrusted owner/permissions", dir);
		return;
	}
	uid_t dir_owner = st.st_uid;

	DIR *dp = opendir(dir);

	if (!dp)
		return;

	static char names[SCAN_MAX][256];
	size_t n = 0;
	struct dirent *e;

	while ((e = readdir(dp)) != NULL && n < SCAN_MAX) {
		if (strncmp(e->d_name, SO_PREFIX, strlen(SO_PREFIX)) != 0)
			continue;
		const char *dot = strrchr(e->d_name, '.');

		if (!dot || strcmp(dot, ".so") != 0)
			continue;
		snprintf(names[n++], sizeof(names[0]), "%s", e->d_name);
	}
	closedir(dp);

	qsort(names, n, sizeof(names[0]), cmp_name); /* deterministic order */
	for (size_t i = 0; i < n; i++)
		load_one(ctx, dir, names[i], dir_owner, allow_euid, choice);
}

void intp_plugin_load_all(struct intp_ctx *ctx, const char *const *extra_dirs,
			  const char *const *enabled,
			  const char *const *disabled)
{
	/* An intp that can have more rights than the user who started it must
	 * not load user-controlled plugins (classic privesc): skip --plugin-dir
	 * / $INTP_PLUGIN_DIR / $XDG dirs. AT_SECURE is what the dynamic linker
	 * goes by, too: setuid, setgid, file capabilities, and some changes of
	 * the SELinux or AppArmor domain. */
	bool elevated = getauxval(AT_SECURE) != 0 || getuid() != geteuid();
	const char *env = getenv("INTP_PLUGIN_DIR");
	struct plugin_choice choice = {.enabled = enabled,
				       .disabled = disabled};

	if (elevated && ((extra_dirs && extra_dirs[0]) || (env && env[0]) ||
			 intp_core_log_level() >= 1))
		fputs("intp: the plugin directories of the user are ignored "
		      "(--plugin-dir, $INTP_PLUGIN_DIR, $XDG_DATA_HOME): intp "
		      "can have more rights than the user who started it "
		      "(setuid, setgid, setcap, SELinux or AppArmor)\n",
		      stderr);

	if (!elevated && extra_dirs) {
		for (const char *const *d = extra_dirs; *d; d++) {
			char self[PATH_MAX];

			/* With "/." a file is an error too. */
			snprintf(self, sizeof(self), "%s/.", *d);
			if (access(self, R_OK | X_OK) != 0)
				fprintf(stderr, "intp: --plugin-dir %s: %s\n",
					*d, strerror(errno));
			scan_dir(ctx, *d, true, &choice);
		}
	}
	if (!elevated && env && env[0]) {
		char *copy = strdup(env);

		if (copy) {
			char *save = NULL;

			for (char *tok = strtok_r(copy, ":", &save); tok;
			     tok = strtok_r(NULL, ":", &save))
				scan_dir(ctx, tok, true, &choice);
			free(copy);
		}
	}

	scan_dir(ctx, "/usr/local/lib/intp/plugins", false, &choice);
	scan_dir(ctx, "/usr/lib/intp/plugins", false, &choice);

	if (!elevated) {
		char xdg[PATH_MAX];
		const char *base = getenv("XDG_DATA_HOME");
		const char *home = getenv("HOME");

		xdg[0] = '\0';
		if (base && base[0])
			snprintf(xdg, sizeof(xdg), "%s/intp/plugins", base);
		else if (home && home[0])
			snprintf(xdg, sizeof(xdg),
				 "%s/.local/share/intp/plugins", home);
		if (xdg[0])
			scan_dir(ctx, xdg, true, &choice);
	}

	/* The operator named these: tell without -v that it had no effect. */
	for (int i = 0; enabled && enabled[i]; i++)
		if (!provider_loaded(ctx, enabled[i]))
			fprintf(stderr,
				"intp: --enable-plugin %s: no such plugin was "
				"loaded (-v says which ones intp refused)\n",
				enabled[i]);
	for (int i = 0; disabled && disabled[i] && i < 64; i++)
		if (!(choice.found >> name_index(disabled, disabled[i]) & 1))
			fprintf(stderr,
				"intp: --disable-plugin %s: no such plugin was "
				"found (-v says which ones intp refused)\n",
				disabled[i]);
}

/* Lay out a buffer for what a plugin gives: an entry for each metric that it
 * declares, in this order. What it does not declare comes after them. It is not
 * the buffer of the sample, where a plugin could replace a value.
 *
 * The program of 0.12.0 passes that one to a plugin, which appends to it by the
 * libintp.so.0 that is installed: struct intp_sample_buffer has to stay as it
 * was. */
static bool lay_out(const struct intp_ctx *ctx,
		    const struct intp_plugin_ctx *pc,
		    struct intp_sample_buffer *given)
{
	if (given->cap < pc->n_metrics) {
		struct intp_metric_value *vals =
			realloc(given->vals,
				pc->n_metrics * sizeof(*given->vals));

		if (!vals)
			return false;
		given->vals = vals;
		given->cap = pc->n_metrics;
	}
	for (size_t i = 0; i < pc->n_metrics; i++)
		given->vals[i] = (struct intp_metric_value){
			.name = ctx->schema[pc->first + i].name,
		};
	given->len = pc->n_metrics;
	return true;
}

/* Take from there what the plugin declares, and say once what else it gave. */
static void take(const struct intp_ctx *ctx, struct intp_plugin_ctx *pc,
		 const struct intp_sample_buffer *given,
		 struct intp_sample_buffer *buf)
{
	bool units = pc->told_units;

	for (size_t i = 0; i < pc->n_metrics; i++) {
		const struct intp_metric_schema *m =
			&ctx->schema[pc->first + i];
		const struct intp_metric_value *v = &given->vals[i];
		enum intp_unit unit = m->unit ? m->unit : v->unit;
		bool other = v->unit && v->unit != unit;

		if (other && !units) {
			fprintf(stderr,
				"intp: plugin '%s' gives %s in %s and declares "
				"it in %s; it is left out\n",
				pc->desc->name, m->name,
				intp_unit_name(v->unit), intp_unit_name(unit));
			pc->told_units = true;
		}
		intp_core_buf_append(buf, m->name, unit,
				     other ? INTP_VALUE_NONE : v->kind, v->d,
				     v->i64, v->u64);
	}
	if (given->len > pc->n_metrics && !pc->told_more) {
		fprintf(stderr,
			"intp: plugin '%s' gives metrics that it does not "
			"declare; they are left out\n",
			pc->desc->name);
		pc->told_more = true;
	}
}

void intp_plugin_sample_providers(struct intp_ctx *ctx,
				  struct intp_sample_buffer *buf)
{
	struct intp_plugin_set *set = ctx->plugins;

	if (!set)
		return;
	for (size_t i = 0; i < set->n_providers; i++) {
		struct intp_plugin_ctx *pc = &set->providers[i];

		if (pc->faults >= 8)
			continue; /* quarantined */
		if (!pc->desc->vt.metric_provider.sample)
			continue;

		if (!lay_out(ctx, pc, &set->given))
			continue;

		int rc = pc->desc->vt.metric_provider.sample(pc, &set->given);

		take(ctx, pc, &set->given, buf);
		pc->faults = rc ? pc->faults + 1 : 0;
		if (pc->faults == 8)
			fprintf(stderr,
				"intp: plugin '%s' failed in 8 samples in a "
				"row; it is not asked again\n",
				pc->desc->name);
	}
}

void intp_plugin_unload_all(struct intp_ctx *ctx)
{
	struct intp_plugin_set *set = ctx->plugins;

	if (!set)
		return;
	for (size_t i = 0; i < set->n_providers; i++) {
		struct intp_plugin_ctx *pc = &set->providers[i];

		if (pc->initialized && pc->desc->vt.metric_provider.shutdown)
			pc->desc->vt.metric_provider.shutdown(pc);
		if (pc->handle)
			dlclose(pc->handle);
	}
	free(set->given.vals);
	free(set);
	ctx->plugins = NULL;
}
