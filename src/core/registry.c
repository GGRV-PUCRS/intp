/* SPDX-License-Identifier: MIT */
/*
 * registry.c — backend registry: linker-section collection, ordered
 * per-metric candidate lists, probe-driven selection, init fall-through.
 *
 * Selection semantics ported from across-intp:
 *   variants/v2.1-c-abi-cgroup/src/backend_registry.c @ 2e87b30fc762
 * (metric_select_backend / metric_init / metric_read / metric_cleanup /
 * metric_force_backend), reshaped onto ADR-0001: candidates come from
 * the "intp_backends" linker section instead of per-metric accessor
 * singletons, every probe/init rejection is recorded with a reason,
 * and a metric whose whole list fails is *marked unavailable*, never
 * silently zeroed.
 */

#include <sys/stat.h>

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../backends/common/procutil.h"
#include "core.h"

/* Linker-generated bounds of the registration section. */
extern const struct intp_core_backend *const __start_intp_backends[];
extern const struct intp_core_backend *const __stop_intp_backends[];

static struct intp_core_target g_target;

void intp_core_target_set(const struct intp_core_target *t)
{
	if (t)
		g_target = *t;
}

const struct intp_core_target *intp_core_target_get(void)
{
	return &g_target;
}

/* Target-spec helpers ported from across-intp:
 *   variants/v2.1-c-abi-cgroup/src/backend_registry.c @ 2e87b30fc762
 * (intp_parse_pid_list / intp_find_pids_by_comm). The origin dropped the
 * rest of a list from the first bad item on; here the list is refused. */

int intp_parse_pid_list(const char *spec, pid_t *out, int max)
{
	if (!spec || !out || max <= 0)
		return 0;
	static const char sep[] = ", \t\n";
	const char *p = spec + strspn(spec, sep);
	int n = 0;

	while (*p && n < max) {
		char *end;
		long v = strtol(p, &end, 10);

		if (end == p || v <= 0 || v > INT_MAX ||
		    (*end && !strchr(sep, *end)))
			return 0;
		out[n++] = (pid_t)v;
		p = end + strspn(end, sep);
	}
	return n;
}

int intp_find_pids_by_comm(const char *comm, pid_t *out, int max)
{
	if (!comm || !out || max <= 0)
		return 0;
	DIR *d = opendir("/proc");

	if (!d)
		return 0;
	struct dirent *e;
	int n = 0;

	while ((e = readdir(d)) != NULL && n < max) {
		if (e->d_type != DT_DIR && e->d_type != DT_UNKNOWN)
			continue;
		if (e->d_name[0] < '0' || e->d_name[0] > '9')
			continue;
		char path[320], buf[256];

		snprintf(path, sizeof(path), "/proc/%.32s/comm", e->d_name);
		FILE *f = fopen(path, "r");

		if (!f)
			continue;
		if (fgets(buf, sizeof(buf), f)) {
			size_t len = strlen(buf);

			while (len &&
			       (buf[len - 1] == '\n' || buf[len - 1] == '\r'))
				buf[--len] = '\0';
			if (strcmp(buf, comm) == 0)
				out[n++] = (pid_t)atoi(e->d_name);
		}
		fclose(f);
	}
	closedir(d);
	return n;
}

const char *const intp_core_metric_short_names[INTP_CORE_METRICS_COUNT] = {
	"netp", "nets", "blk", "mbw", "llcmr", "llcocc", "cpu",
};

const char *intp_core_status_str(enum intp_core_status s)
{
	switch (s) {
	case INTP_CORE_OK:
		return "ok";
	case INTP_CORE_DEGRADED:
		return "degraded";
	case INTP_CORE_PROXY:
		return "proxy";
	case INTP_CORE_UNAVAILABLE:
	default:
		return "unavailable";
	}
}

double intp_core_now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

int intp_core_count(unsigned long long *prev, unsigned long long now,
		    unsigned long long *count)
{
	unsigned long long before = *prev;

	*prev = now;
	if (now < before)
		return INTP_CORE_REBASED;
	*count = now - before;
	return 0;
}

int intp_core_cpus(double *cpus, bool of_cgroup)
{
	const struct intp_core_target *t = intp_core_target_get();
	double before = *cpus;

	*cpus = of_cgroup ? procutil_cgroup_cpu_capacity(t->cgroup_path)
			  : procutil_online_cpus();
	if (*cpus <= 0.0)
		return -1;
	return *cpus == before ? 0 : INTP_CORE_REBASED;
}

double intp_core_share(double used, double all, double most, double *left)
{
	double sum = used + *left;
	double fits = sum < 0.0 ? 0.0 : sum < all ? sum : all;
	double rest = sum - fits;

	*left = rest > most ? most : rest < -most ? -most : rest;
	return all > 0.0 ? fits / all * 100.0 : 0.0;
}

static unsigned int g_tick;

unsigned int intp_core_tick(void)
{
	return g_tick;
}

void intp_core_next_tick(void)
{
	g_tick++;
}

static unsigned int g_reopened;

bool intp_core_reopened(void)
{
	return g_reopened == g_tick;
}

static bool g_reopening;

bool intp_core_reopening(void)
{
	return g_reopening;
}

ino_t intp_core_target_cgroup(void)
{
	const struct intp_core_target *t = intp_core_target_get();
	struct stat sb;

	return t && t->cgroup_path && stat(t->cgroup_path, &sb) == 0 ? sb.st_ino
								     : 0;
}

void intp_core_start_base(struct intp_core_base *base, bool of_cgroup)
{
	base->at = intp_core_now();
	base->cgroup = of_cgroup ? intp_core_target_cgroup() : 0;
	base->closed = false;
}

int intp_core_read_backend(const struct intp_core_ops *b,
			   struct intp_core_base *base,
			   struct intp_core_sample *out)
{
	ino_t cgroup = base->cgroup ? intp_core_target_cgroup() : 0;
	bool reopened = false;

	if (base->cgroup && !cgroup)
		return -1;
	if (cgroup != base->cgroup || base->closed) {
		g_reopening = true;
		if (b->cleanup)
			b->cleanup();
		reopened = !b->init || b->init() == 0;
		g_reopening = false;
		base->cgroup = cgroup;
		base->closed = !reopened;
		g_reopened = g_tick;
		if (!reopened)
			return -1; /* the next try begins with cleanup() */
	}

	/* Right after init() the value is not used. The reading gives all the
	 * counters the same baseline: to open them can take a while. */
	double now = intp_core_now();
	int rc = b->read(out, now - base->at);

	if (rc == INTP_CORE_REOPEN) {
		base->closed = true;
		return reopened ? -1 : intp_core_read_backend(b, base, out);
	}
	if (rc >= 0 || reopened)
		base->at = now;
	return rc == 0 && reopened ? INTP_CORE_REBASED : rc;
}

bool intp_core_names_backend(const char *name, const char *metric,
			     const char *id)
{
	size_t n = strlen(metric);

	if (strncmp(name, metric, n) == 0 && name[n] == ':')
		name += n + 1;
	return strcmp(name, id) == 0;
}

static bool backend_disabled(const struct intp_ctx *ctx,
			     const struct intp_core_backend *b)
{
	const char *const *p = ctx->opts.disabled_backends;

	for (; p && *p; p++)
		if (intp_core_names_backend(*p, b->metric, b->id))
			return true;
	return false;
}

static enum intp_core_engine g_engine = INTP_ENGINE_AUTO;

void intp_core_engine_set(enum intp_core_engine e)
{
	g_engine = e;
}

enum intp_core_engine intp_core_engine_get(void)
{
	return g_engine;
}

const char *intp_core_engine_name(enum intp_core_engine e)
{
	switch (e) {
	case INTP_ENGINE_STABLE:
		return "stable";
	case INTP_ENGINE_EBPF:
		return "ebpf";
	case INTP_ENGINE_AUTO:
	default:
		return "auto";
	}
}

int intp_core_lineage_allowed(unsigned int lineage)
{
	if (lineage == 0)
		lineage = INTP_LINEAGE_STABLE;
	switch (g_engine) {
	case INTP_ENGINE_STABLE:
		return (lineage & INTP_LINEAGE_STABLE) != 0;
	case INTP_ENGINE_EBPF:
		return (lineage & INTP_LINEAGE_EBPF) != 0;
	case INTP_ENGINE_AUTO:
	default:
		return 1;
	}
}

static const char LOWER_PRIORITY[] = "lower priority than the selected backend";

/* Whether the probe of candidate i passes; if not, it says why. */
static bool probe_candidate(struct intp_core_selection *sel, int i)
{
	const struct intp_core_backend *b = sel->candidates[i];

	if (!b->probe || b->probe() == 0)
		return true;
	sel->rejected[i] =
		(b->requires ? b->requires : "capability probe failed");
	return false;
}

const char *intp_core_init_error(int err, char *out)
{
	snprintf(out, INTP_CORE_INIT_ERROR_LEN, "init failed%s%s",
		 err ? ": " : "", err ? strerror(err) : "");
	return out;
}

/* Bind candidate i, whose probe passed. */
static bool init_candidate(struct intp_core_selection *sel, int i)
{
	const struct intp_core_backend *b = sel->candidates[i];

	errno = 0;
	if (!b->init || b->init() == 0) {
		sel->rejected[i] = NULL;
		sel->active = b;
		return true;
	}
	sel->rejected[i] = intp_core_init_error(errno, sel->init_error[i]);
	if (b->cleanup)
		b->cleanup();
	return false;
}

/* Reason a candidate may not be chosen automatically, or NULL. Order:
 * operator disable, engine lineage, then the backend's own defer hook
 * (AUTO only). The probe is checked separately by the callers. */
static const char *selection_gate(const struct intp_ctx *ctx,
				  const struct intp_core_backend *b)
{
	if (backend_disabled(ctx, b))
		return "disabled by operator";
	if (!intp_core_lineage_allowed(b->lineage))
		return g_engine == INTP_ENGINE_STABLE
			       ? "excluded by --engine=stable"
			       : "excluded by --engine=ebpf";
	if (g_engine == INTP_ENGINE_AUTO && b->defer) {
		const char *why = b->defer();

		if (why)
			return why;
	}
	return NULL;
}

/* Order: priority descending, then chain_order ascending, then id
 * (last-resort determinism). Section order is deliberately NOT used as
 * a tie-break — compilers may emit file-scope objects in reverse
 * definition order. */
static int backend_before(const struct intp_core_backend *a,
			  const struct intp_core_backend *b)
{
	if (a->priority != b->priority)
		return a->priority > b->priority;
	if (a->chain_order != b->chain_order)
		return a->chain_order < b->chain_order;
	return strcmp(a->id, b->id) < 0;
}

/**
 * intp_core_registry_build — collect section entries into per-metric
 * candidate lists, deterministically ordered (see backend_before).
 */
int intp_core_registry_build(struct intp_ctx *ctx)
{
	for (size_t m = 0; m < INTP_CORE_METRICS_COUNT; m++) {
		struct intp_core_selection *sel = &ctx->sel[m];

		sel->metric = intp_core_metric_short_names[m];
		sel->full_name = intp_core_metric_names[m];
		memset(sel->rejected, 0, sizeof(sel->rejected));
		sel->n_candidates = 0;
		sel->active = NULL;
		sel->forced = NULL;
		sel->disabled = false;

		const struct intp_core_backend *const *it;

		for (it = __start_intp_backends; it < __stop_intp_backends;
		     it++) {
			const struct intp_core_backend *b = *it;

			if (!b || !b->metric || !b->id)
				continue;
			if (strcmp(b->metric, sel->metric) != 0)
				continue;
			if (sel->n_candidates >= INTP_CORE_MAX_BACKENDS)
				return -ENOSPC;

			/* Insertion sort by backend_before. */
			int pos = sel->n_candidates;

			while (pos > 0 &&
			       backend_before(b, sel->candidates[pos - 1])) {
				sel->candidates[pos] = sel->candidates[pos - 1];
				pos--;
			}
			sel->candidates[pos] = b;
			sel->n_candidates++;
		}
	}
	return 0;
}

/**
 * intp_core_select — pick the first candidate whose probe() passes,
 * per metric. Ported metric_select_backend(); operator disables and
 * probe failures are recorded instead of dropped.
 */
int intp_core_select(struct intp_ctx *ctx)
{
	int any = 0;

	for (size_t m = 0; m < INTP_CORE_METRICS_COUNT; m++) {
		struct intp_core_selection *sel = &ctx->sel[m];

		sel->active = NULL;
		if (sel->disabled)
			continue;
		for (int i = 0; i < sel->n_candidates; i++) {
			const char *gate =
				selection_gate(ctx, sel->candidates[i]);

			if (gate) {
				sel->rejected[i] = gate;
			} else if (sel->active) {
				sel->rejected[i] = LOWER_PRIORITY;
			} else if (probe_candidate(sel, i)) {
				sel->active = sel->candidates[i];
				any++;
			}
		}
	}
	return any > 0 ? 0 : -ENODEV;
}

/* Bind the forced backend, if any: true when it is the one in use. */
static bool init_forced(struct intp_core_selection *sel)
{
	int forced = 0;

	if (!sel->forced)
		return false;
	while (sel->candidates[forced] != sel->forced)
		forced++;
	if (!init_candidate(sel, forced)) {
		fprintf(stderr,
			"intp: --force-backend %s:%s failed (%s); keeping the "
			"selected backend\n",
			sel->metric, sel->forced->id, sel->rejected[forced]);
		return false;
	}
	for (int i = 0; i < sel->n_candidates; i++)
		if (i != forced &&
		    (!sel->rejected[i] || sel->rejected[i] == LOWER_PRIORITY))
			sel->rejected[i] = "another backend was forced";
	return true;
}

/* Bind the selected backend, or the first one after it that works. The
 * others pass the same gates as in intp_core_select(), and their probe,
 * which has not run yet. */
static bool init_selected(struct intp_ctx *ctx, struct intp_core_selection *sel)
{
	const struct intp_core_backend *selected = sel->active;
	bool reached = false;

	for (int i = 0; i < sel->n_candidates; i++) {
		const struct intp_core_backend *b = sel->candidates[i];

		if (b == selected)
			reached = true;
		if (!reached || b == sel->forced ||
		    (b != selected &&
		     (selection_gate(ctx, b) || !probe_candidate(sel, i))))
			continue;
		if (init_candidate(sel, i))
			return true;
	}
	return false;
}

/**
 * intp_core_init_backends — init each forced or selected backend; on
 * failure fall through to the next probing candidate (ported metric_init()).
 */
int intp_core_init_backends(struct intp_ctx *ctx)
{
	ctx->n_active = 0;

	for (size_t m = 0; m < INTP_CORE_METRICS_COUNT; m++) {
		struct intp_core_selection *sel = &ctx->sel[m];

		if (!init_forced(sel) && !init_selected(ctx, sel)) {
			sel->active = NULL;
			continue;
		}
		/* No scope of its own: that of the target. */
		intp_core_start_base(&sel->base,
				     !sel->active->scope ||
					     strcmp(sel->active->scope,
						    "cgroup") == 0);
		ctx->n_active++;
	}
	return 0;
}

/**
 * intp_core_read_metric — read via the active backend, or report
 * UNAVAILABLE. Ported metric_read(): a failing read degrades the
 * sample to unavailable for that tick rather than emitting stale or
 * zero values.
 */
static struct {
	int have;
	double value;
} g_last[INTP_CORE_METRICS_COUNT];

static const char *g_llcmr_family;

static int metric_index(const char *metric)
{
	if (!metric)
		return -1;
	for (size_t m = 0; m < INTP_CORE_METRICS_COUNT; m++)
		if (strcmp(intp_core_metric_short_names[m], metric) == 0)
			return (int)m;
	return -1;
}

double intp_core_last_value(const char *metric)
{
	int i = metric_index(metric);

	return (i >= 0 && g_last[i].have) ? g_last[i].value : NAN;
}

void intp_core_set_llcmr_family(const char *family)
{
	g_llcmr_family = family;
}

const char *intp_llcmr_event_family(void)
{
	return g_llcmr_family;
}

void intp_core_read_metric(struct intp_core_selection *sel,
			   struct intp_core_sample *out)
{
	if (!out)
		return;
	out->value = NAN;
	out->status = INTP_CORE_UNAVAILABLE;
	out->backend_id = "none";
	out->note = NULL;

	if (sel && sel->active && sel->active->read) {
		const struct intp_core_ops ops = {sel->active->init,
						  sel->active->read,
						  sel->active->cleanup};

		if (intp_core_read_backend(&ops, &sel->base, out) != 0) {
			out->status = INTP_CORE_UNAVAILABLE;
			out->backend_id = sel->active->id;
		}
	}

	int i = metric_index(sel ? sel->metric : NULL);

	if (i >= 0) {
		g_last[i].have = 1;
		g_last[i].value = out->value;
		if (out->status == INTP_CORE_UNAVAILABLE)
			g_last[i].value = NAN;
	}
}

void intp_core_cleanup_backends(struct intp_ctx *ctx)
{
	for (size_t m = 0; m < INTP_CORE_METRICS_COUNT; m++) {
		struct intp_core_selection *sel = &ctx->sel[m];

		for (int i = 0; i < sel->n_candidates; i++) {
			const struct intp_core_backend *b = sel->candidates[i];

			if (b && b->cleanup)
				b->cleanup();
		}
		sel->active = NULL;
	}
	ctx->n_active = 0;
	memset(g_last, 0, sizeof(g_last));
}

int intp_core_force_backend(struct intp_ctx *ctx, const char *metric,
			    const char *backend_id)
{
	if (!metric || !backend_id)
		return -EINVAL;

	for (size_t m = 0; m < INTP_CORE_METRICS_COUNT; m++) {
		struct intp_core_selection *sel = &ctx->sel[m];

		if (strcmp(sel->metric, metric) != 0)
			continue;
		for (int i = 0; i < sel->n_candidates; i++) {
			const struct intp_core_backend *b = sel->candidates[i];

			if (strcmp(b->id, backend_id) != 0)
				continue;
			if (sel->disabled || backend_disabled(ctx, b))
				return -ECANCELED;
			if (!probe_candidate(sel, i))
				return -ENODEV;
			sel->forced = b;
			return 0;
		}
		return -ENOENT;
	}
	return -ENOENT;
}

int intp_core_disable_metric(struct intp_ctx *ctx, const char *metric)
{
	int m = metric_index(metric);

	if (m < 0)
		return -ENOENT;
	ctx->sel[m].disabled = true;
	return 0;
}
