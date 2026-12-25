/* SPDX-License-Identifier: MIT */
/*
 * core.c — context lifecycle (open/close), target resolution, schema
 * construction, and the JSON schema dump behind intp_print_schema().
 *
 * Target resolution ported from across-intp:
 *   variants/v2.1-c-abi-cgroup/intp-hybrid.c @ 2e87b30fc762
 * (cgroup targets resolve their member PIDs from cgroup.procs at open
 * time; PID targets bind directly). The origin accepted a target that did
 * not exist: the backends that need it declined, those of the whole host
 * took over, and the run looked valid. Such a target is refused here.
 */

#include "core.h"

#include <sys/stat.h>

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../backends/common/procutil.h"
#include "../backends/netp/netp.h"
#include "../output/output.h"
#include "../plugins/portable-metrics/portable.h"
#include "detect.h"
#include "plugin_loader.h"

/* Backends keep file-scope state (ported design); enforce one ctx per
 * process until the backends are made reentrant (post-1.0). */
static struct intp_ctx *g_open_ctx;

/* Verbosity (opts.log_level), set at open and read by subsystems such as
 * the eBPF loader's libbpf print callback. 0 quiet, 1 warn, 2 info, 3 debug. */
static int g_log_level;

void intp_core_set_log_level(int level)
{
	g_log_level = level;
}

int intp_core_log_level(void)
{
	return g_log_level;
}

static const char *const metric_descriptions[INTP_CORE_METRICS_COUNT] = {
	"network utilization (traffic as a share of the link speed)",
	"network stack utilization (CPU time in NET_TX/NET_RX softirq)",
	"block I/O utilization (see per-backend semantic model)",
	"memory bandwidth utilization (share of the peak DRAM bandwidth)",
	"last-level cache miss ratio (misses / references)",
	"last-level cache occupancy (share of LLC capacity)",
	"CPU utilization (busy share of total CPU time)",
};

/* One-liners for the system.portable.* set, canonical provider order
 * (schedlat psi_mem membw_est psi_io schedthr steal psp idle_preempt;
 * ADR-0009). */
static const char *const portable_descriptions[INTP_CORE_PORTABLE_COUNT] = {
	"run-queue/scheduling latency (eBPF wakeup->switch wait, per-thread "
	"schedstat run-delay, or PSI cpu)",
	"memory-capacity pressure (PSI memory.pressure 'some')",
	"DRAM bandwidth estimate (LLC misses x 64B cacheline / interval)",
	"block I/O pressure (PSI io.pressure 'some')",
	"CFS bandwidth throttling (cpu.stat throttled_usec, cgroup-only)",
	"hypervisor-stolen vCPU time (/proc/stat field 8, VM-global)",
	"involuntary preemption rate of the target's threads (eBPF "
	"sched_switch or nonvoluntary_ctxt_switches)",
	"idle-CPU takeover rate (eBPF sched_switch; unavailable without "
	"eBPF)",
};

/* Add the process that `id` names, once. The ID may be that of a thread,
 * and a list may name one process twice, whose use then counted twice. */
static int add_process(struct intp_core_target *t, pid_t id)
{
	pid_t pid = procutil_read_tgid(id);

	if (pid <= 0)
		return procutil_is_hidden(id) ? -EACCES : -ESRCH;
	for (int i = 0; i < t->n_pids; i++)
		if (t->pids[i] == pid)
			return 0;
	if (t->n_pids >= INTP_CORE_MAX_PIDS)
		return -E2BIG;
	t->pids[t->n_pids++] = pid;
	return 0;
}

_Static_assert(sizeof(((struct intp_ctx *)0)->cgroup_path_buf) +
			       sizeof("/cpuset.cpus.effective") <=
		       PROCUTIL_CGROUP_FILE_LEN,
	       "the files of the longest cgroup path need more room");

/* Bind a cgroup and the processes of its whole subtree: under the cgroup v2
 * no-internal-processes rule a container cgroup (incus ".lxc", systemd
 * init.scope) lists no PIDs at its top, and an empty set sends per-task
 * backends such as llcmr perf_hwcache to system-wide counting. Same walk
 * as v3.3 read_cgroup_pids_rec (across-intp D15). */
static int bind_cgroup(struct intp_ctx *ctx, const char *path)
{
	struct intp_core_target *t = &ctx->target;
	char procs[sizeof(ctx->cgroup_path_buf) + 16];
	size_t len = strlen(path);
	struct stat sb;

	if (len >= sizeof(ctx->cgroup_path_buf))
		return -ENAMETOOLONG;
	memcpy(ctx->cgroup_path_buf, path, len + 1);
	snprintf(procs, sizeof(procs), "%s/cgroup.procs", ctx->cgroup_path_buf);
	if (stat(path, &sb) != 0 || access(procs, F_OK) != 0)
		return -ENOENT;
	ctx->cgroup = sb.st_ino;
	t->cgroup_path = ctx->cgroup_path_buf;
	t->n_pids = procutil_read_cgroup_procs_rec(t->cgroup_path, t->pids,
						   INTP_CORE_MAX_PIDS);
	return 0;
}

static int resolve_target(struct intp_ctx *ctx, const struct intp_options *opts)
{
	struct intp_core_target *t = &ctx->target;
	int rc;

	memset(t, 0, sizeof(*t));

	switch (opts->target.kind) {
	case INTP_TARGET_SYSTEM:
		break;
	case INTP_TARGET_PID:
		if (opts->target.pid <= 0)
			return -EINVAL;
		rc = add_process(t, opts->target.pid);
		if (rc)
			return rc;
		ctx->opts.target.pid = t->pids[0];
		break;
	case INTP_TARGET_CGROUP:
		if (!opts->target.cgroup_path)
			return -EINVAL;
		rc = bind_cgroup(ctx, opts->target.cgroup_path);
		if (rc)
			return rc;
		t->kind = INTP_CORE_TARGET_CONTAINER;
		break;
	case INTP_TARGET_VM:
		/* VM netp comes from the host-side tap iface; the other
		 * metrics, except nets, are scoped by the VM's qemu-scope
		 * cgroup when cgroup_path is set in the union alongside
		 * (ported v2.1 --target-vm semantics). */
		if (!opts->target.tap_iface || !opts->target.tap_iface[0])
			return -EINVAL;
		if (procutil_iface_name(opts->target.tap_iface,
					ctx->tap_iface_buf) != 0)
			return -ENODEV;
		t->tap_iface = ctx->tap_iface_buf;
		t->kind = INTP_CORE_TARGET_VM;
		if (opts->target.cgroup_path) {
			rc = bind_cgroup(ctx, opts->target.cgroup_path);
			if (rc)
				return rc;
		}
		break;
	default:
		return -EINVAL;
	}
	return 0;
}

/* The operator's choices, for a core metric or for one of the portable
 * provider, which has its own chains. A name that does not exist changes
 * nothing, so say it. */
static void disable_metric(struct intp_ctx *ctx, const char *name)
{
	if (intp_core_disable_metric(ctx, name) &&
	    intp_portable_disable_metric(name))
		fprintf(stderr,
			"intp: --disable-metric %s: no such metric (see "
			"--list-backends)\n",
			name);
}

static void disable_backend(struct intp_ctx *ctx, const char *name)
{
	bool known = intp_portable_disable_backend(name) == 0;

	/* intp_core_select() reads those of the core metrics from opts. */
	for (size_t m = 0; m < INTP_CORE_METRICS_COUNT; m++) {
		const struct intp_core_selection *sel = &ctx->sel[m];

		for (int i = 0; i < sel->n_candidates; i++)
			known |=
				intp_core_names_backend(name, sel->metric,
							sel->candidates[i]->id);
	}
	if (!known)
		fprintf(stderr,
			"intp: --disable-backend %s: no such backend in this "
			"build (see --list-backends)\n",
			name);
}

static void force_backend(struct intp_ctx *ctx, const struct intp_core_force *f)
{
	int rc = intp_core_force_backend(ctx, f->metric, f->backend_id);
	const char *why = NULL;

	if (rc == -ENOENT) {
		rc = intp_portable_force(f->metric, f->backend_id);
		if (rc == 0 && !ctx->portable_enabled)
			why = " needs --experimental --portable-metrics";
	}
	if (rc == -ENOENT)
		why = ": no such metric or backend (see --list-backends)";
	else if (rc == -ECANCELED)
		why = ": left out by --disable-metric or --disable-backend";
	else if (rc)
		why = " failed (probe rejected); keeping the selected backend";
	if (why)
		fprintf(stderr, "intp: --force-backend %s:%s%s\n", f->metric,
			f->backend_id, why);
}

const char *intp_core_own_name(const char *name)
{
	static const char *const own[] = {"system.interference.",
					  "system.portable."};

	for (size_t i = 0; i < sizeof(own) / sizeof(own[0]); i++)
		if (strncmp(name, own[i], strlen(own[i])) == 0)
			return name + strlen(own[i]);
	return NULL;
}

int intp_core_schema_add(struct intp_ctx *ctx,
			 const struct intp_metric_schema *m)
{
	struct intp_metric_schema *all =
		realloc(ctx->schema, (ctx->schema_len + 1) * sizeof(*all));

	if (!all)
		return -ENOMEM;
	all[ctx->schema_len++] = *m;
	ctx->schema = all;
	return 0;
}

/* The schema of the core and of the portable metrics. */
static int add_own_metrics(struct intp_ctx *ctx)
{
	int rc = 0;

	for (size_t m = 0; m < INTP_CORE_METRICS_COUNT && !rc; m++) {
		const struct intp_metric_schema s = {
			.name = intp_core_metric_names[m],
			.unit = INTP_UNIT_RATIO,
			.description = metric_descriptions[m],
			.always_present = ctx->sel[m].active != NULL,
		};

		rc = intp_core_schema_add(ctx, &s);
	}
	for (size_t i = 0;
	     ctx->portable_enabled && i < intp_portable_count() && !rc; i++) {
		const struct intp_metric_schema s = {
			.name = intp_portable_name(i),
			.unit = intp_portable_unit(i),
			.description = portable_descriptions[i],
		};

		rc = intp_core_schema_add(ctx, &s);
	}
	return rc;
}

/* intp_core_open_ex(), or -ESTALE when the cgroup of the target went away
 * meanwhile. */
static int open_target(const struct intp_options *opts,
		       const struct intp_core_extras *extras,
		       struct intp_ctx **out)
{
	static const struct intp_options defaults;

	if (!out)
		return -EINVAL;
	if (g_open_ctx)
		return -EBUSY;
	if (!opts)
		opts = &defaults;

	/* Experimental fence (ADR-0008): the library enforces the gate
	 * even when the CLI's friendly message was bypassed. */
	if (opts->target.kind == INTP_TARGET_VM && !opts->experimental)
		return -EPERM;
	if (extras && extras->portable_metrics && !opts->experimental)
		return -EPERM;

	/* What a target is made of are processes, which intp looks up there. */
	if ((opts->target.kind != INTP_TARGET_SYSTEM ||
	     (extras && extras->n_pids > 0)) &&
	    procutil_is_foreign())
		return -EREMOTE;

	struct intp_ctx *ctx = calloc(1, sizeof(*ctx));

	if (!ctx)
		return -ENOMEM;

	/* What failed in the last sample of another context is tried again. */
	intp_core_next_tick();
	ctx->opts = *opts;
	if (ctx->opts.interval_ms == 0)
		ctx->opts.interval_ms = 1000;
	intp_core_set_log_level(ctx->opts.log_level);

	int rc = resolve_target(ctx, opts);

	if (rc) {
		free(ctx);
		return rc;
	}

	if (gethostname(ctx->host, sizeof(ctx->host) - 1) != 0)
		snprintf(ctx->host, sizeof(ctx->host), "unknown");

	if (extras) {
		ctx->target.nic_speed_bps_override =
			extras->nic_speed_bps_override;
		ctx->target.mem_bw_max_bps_override =
			extras->mem_bw_max_bps_override;
		ctx->target.llc_size_bytes_override =
			extras->llc_size_bytes_override;
		ctx->target.disk_bw_max_bps_override =
			extras->disk_bw_max_bps_override;
		if (extras->iface)
			ctx->target.iface = extras->iface;
		if (extras->disk)
			ctx->target.disk = extras->disk;
		ctx->target.exact = extras->exact;
		ctx->target.cpu_norm_cgroup = extras->cpu_norm_cgroup;
		/* Multi-PID targets (--pids/--comm) OVERRIDE the single
		 * -p pid from the public options. */
		if (extras->pids && extras->n_pids > 0) {
			struct intp_core_target *t = &ctx->target;

			t->n_pids = 0;
			for (int i = 0; i < extras->n_pids; i++) {
				rc = add_process(t, extras->pids[i]);
				if (rc && rc != -ESRCH)
					break;
				/* One that just ended is no reason to refuse
				 * the others. */
				if (rc)
					fprintf(stderr,
						"intp: no such process: %d\n",
						(int)extras->pids[i]);
			}
			if (t->n_pids == 0 || (rc && rc != -ESRCH)) {
				free(ctx);
				return rc;
			}
			/* The output names what is measured: a set of
			 * processes, not the whole system or the -p pid
			 * that the list replaced. */
			if (!t->cgroup_path &&
			    ctx->opts.target.kind != INTP_TARGET_VM) {
				ctx->opts.target.kind = INTP_TARGET_PID;
				ctx->opts.target.pid =
					t->n_pids == 1 ? t->pids[0] : 0;
			}
		}
		ctx->portable_enabled =
			ctx->opts.experimental && extras->portable_metrics;
	}

	intp_core_target_set(&ctx->target);

	/* Engine before the registry: it filters every chain, the
	 * portable provider's included. */
	{
		int e = extras ? extras->engine : INTP_ENGINE_AUTO;

		if (e != INTP_ENGINE_AUTO && e != INTP_ENGINE_STABLE &&
		    e != INTP_ENGINE_EBPF) {
			free(ctx);
			return -EINVAL;
		}
		intp_core_engine_set((enum intp_core_engine)e);
	}

	/* One detection pass before any backend probes; backends read
	 * the cached result via detect_cached(). */
	(void)detect_cached();

	rc = intp_core_registry_build(ctx);
	if (rc) {
		free(ctx);
		return rc;
	}

	for (const char *const *p = extras ? extras->disabled_metrics : NULL;
	     p && *p; p++)
		disable_metric(ctx, *p);
	for (const char *const *p = ctx->opts.disabled_backends; p && *p; p++)
		disable_backend(ctx, *p);

	/* Selection or init binding nothing is not an open() failure:
	 * the context stays introspectable (--print-schema explains why
	 * every metric is unavailable); intp_sample() returns -ENODEV. */
	(void)intp_core_select(ctx);

	/* Operator forcing overrides the selection before init (the
	 * v2.1 flow: --force-backend falls back to normal selection
	 * when the forced backend's probe rejects). */
	for (size_t i = 0; extras && i < extras->n_forces; i++)
		force_backend(ctx, &extras->forces[i]);

	(void)intp_core_init_backends(ctx);

	/* Portable-metrics provider (ADR-0009): probe + init its own
	 * fallback chains after the core backends, only when enabled.
	 * Metrics that bind nothing read as unavailable, never zero. */
	if (!ctx->portable_enabled)
		intp_portable_forget_choices();
	else if (intp_portable_select_and_init() == 0)
		ctx->n_active++; /* one or more */

	if (intp_core_target_cgroup() != ctx->cgroup) {
		intp_core_close(ctx);
		return -ESTALE;
	}

	rc = add_own_metrics(ctx);
	if (rc) {
		intp_core_close(ctx);
		return rc;
	}

	size_t own = ctx->schema_len;

	/* Load plugins last, so their metrics append after the frozen seven
	 * and the portable set (preserving tsv-legacy column order). A bad
	 * plugin is skipped, never failing the open. */
	intp_plugin_load_all(ctx, ctx->opts.plugin_dirs,
			     extras ? extras->enabled_plugins : NULL,
			     ctx->opts.disabled_plugins);
	if (ctx->schema_len > own)
		ctx->n_active++; /* the metrics of plugins */

	g_open_ctx = ctx;
	*out = ctx;
	return 0;
}

int intp_core_open_ex(const struct intp_options *opts,
		      const struct intp_core_extras *extras,
		      struct intp_ctx **out)
{
	int rc = -ESTALE;

	/* To open takes a while, and a service may restart just then. What was
	 * opened is of the old cgroup, or was chosen while there was none, for
	 * the whole host: start over with the new one. Not without end: one
	 * that cannot start may be restarted all the time. */
	for (int i = 0; rc == -ESTALE && i < 5; i++)
		rc = open_target(opts, extras, out);
	return rc;
}

int intp_core_open(const struct intp_options *opts, struct intp_ctx **out)
{
	return intp_core_open_ex(opts, NULL, out);
}

void intp_core_close(struct intp_ctx *ctx)
{
	if (!ctx)
		return;
	intp_plugin_unload_all(ctx);
	if (ctx->portable_enabled)
		intp_portable_cleanup();
	intp_core_cleanup_backends(ctx);
	free(ctx->buf.vals);
	free(ctx->schema);
	if (g_open_ctx == ctx)
		g_open_ctx = NULL;
	free(ctx);
}

/* ------------------------------------------------------------------------ */
/* JSON schema dump                                                          */
/* ------------------------------------------------------------------------ */

/* Defined in the mbw backend: "imc_sysfs_alias", "imc_fixed_skx", or NULL
 * when the uncore IMC backend is not active (ADR-0016). */
extern const char *intp_mbw_event_encoding(void);

/* What a backend without a scope of its own measures. */
static const char *target_scope(const struct intp_core_target *t)
{
	if (t->cgroup_path)
		return "cgroup";
	return t->n_pids > 0 ? "pid" : "system";
}

const char *intp_core_scope(const struct intp_ctx *ctx,
			    const struct intp_core_backend *b)
{
	return b->scope ? b->scope : target_scope(&ctx->target);
}

/* The same for people and programs outside. Some backends read the counters of
 * the interfaces that intp sees. These are not those of the host in a container
 * with a network of its own. */
static const char *told_scope(const struct intp_ctx *ctx,
			      const struct intp_core_backend *b)
{
	bool netp = strcmp(b->metric, "netp") == 0;
	bool by_iface = (netp && strcmp(b->id, "procfs") == 0) ||
			(netp && strcmp(b->id, "sysfs") == 0) ||
			strcmp(b->id, "procfs_throughput") == 0;

	return by_iface && detect_own_netns() ? "netns"
					      : intp_core_scope(ctx, b);
}

/* What 100 % is for a metric that is a share of a speed. */
struct ceiling {
	long bps; /* bytes per second */
	bool guess;
	const char *option; /* it sets the speed */
	char source[256];
};

/* That of the metric of b. Returns whether it is a share of a speed. */
static bool ceiling_of(const struct intp_ctx *ctx,
		       const struct intp_core_backend *b, struct ceiling *c)
{
	const struct intp_core_target *t = &ctx->target;
	const char *iface =
		t->iface && t->iface[0] ? t->iface : detect_default_iface();
	long over;

	if (strcmp(b->metric, "mbw") == 0) {
		over = t->mem_bw_max_bps_override;
		c->option = "--mem-bw-max-bps";
		c->bps = detect_cached()->mem_bw_max_bps;
		c->guess = detect_memory_bandwidth_is_fallback();
		snprintf(c->source, sizeof(c->source), "%s",
			 detect_memory_bandwidth_source());
	} else if (strcmp(b->metric, "netp") == 0) {
		struct detect_ifaces here;
		char card[64];
		int assumed;

		over = t->nic_speed_bps_override;
		c->option = "--nic-speed-bps";
		c->bps = netp_resolve_speed(iface, &assumed);
		detect_ifaces_here(&here);
		detect_card_below(iface, card);
		/* That of a veth is always 10 Gbit/s, and that of a bridge the
		 * highest one of its ports. */
		c->guess = assumed || here.foreign ||
			   detect_nic_speed_bps(card) != c->bps;
		snprintf(
			c->source, sizeof(c->source),
			assumed ? "1 Gbit/s: the speed of %s is not known"
			: here.foreign
				? "the speed of %s in another network namespace"
			: c->guess ? "the speed of %s, which is no network card"
				   : "the speed of %s",
			iface[0] ? iface : "the network");
	} else if (strcmp(b->metric, "blk") == 0 &&
		   strcmp(b->id, "cgroup") == 0) {
		long bps = detect_disk_max_bps(t->disk);

		over = t->disk_bw_max_bps_override;
		c->option = "--disk-bw-max-bps";
		c->bps = bps > 0 ? bps : 500000000;
		c->guess = true;
		snprintf(c->source, sizeof(c->source), "%ld MB/s%s",
			 c->bps / 1000000,
			 bps > 0 ? " for this kind of disk" : "");
	} else {
		return false;
	}
	if (over > 0) {
		c->bps = over;
		c->guess = false;
		snprintf(c->source, sizeof(c->source), "%s", c->option);
	}
	return true;
}

/* --print-schema: what 100 % is and where that came from, so a guess
 * (across-intp C34) is visible up front. */
static void print_ceiling(FILE *f, const struct intp_ctx *ctx,
			  const struct intp_core_backend *b)
{
	struct ceiling c;

	if (!ceiling_of(ctx, b, &c))
		return;
	fprintf(f, "      \"ceiling_bps\": %ld,\n", c.bps);
	fprintf(f, "      \"ceiling_source\": \"");
	intp_json_text(f, c.source);
	fprintf(f, "\",\n");
	fprintf(f, "      \"ceiling_fallback\": %s,\n",
		c.guess ? "true" : "false");
}

/* --print-schema: the cpu normalization basis, so a consumer can tell
 * a share of the whole machine from a share of the cgroup's own
 * allotment. Only the cgroup-scoped backends honor --cpu-norm=cgroup. */
static void print_cpu_norm(FILE *f, const struct intp_ctx *ctx,
			   const struct intp_core_backend *b)
{
	const char *cg = ctx->target.cgroup_path;
	int scoped = cg && b->scope && strcmp(b->scope, "cgroup") == 0;
	double cap = (scoped && ctx->target.cpu_norm_cgroup)
			     ? procutil_cgroup_cpu_capacity(cg)
			     : -1.0;

	if (cap > 0.0) {
		fprintf(f, "      \"normalization\": \"cgroup\",\n");
		fprintf(f, "      \"normalization_cpus\": %.2f,\n", cap);
		return;
	}
	fprintf(f, "      \"normalization\": \"online\",\n");
	fprintf(f, "      \"normalization_cpus\": %d,\n",
		procutil_online_cpus());
}

/* Whether b is one of the BPF programs and measures the target cgroup. */
static bool is_ebpf_of_cgroup(const struct intp_core_backend *b, const char *id)
{
	return strcmp(b->id, id) == 0 && b->scope &&
	       strcmp(b->scope, "cgroup") == 0;
}

/* How the eBPF blk backend decides that a request is the cgroup target's
 * (ADR-0015). The request owner (bio blkcg) when the target has its own io
 * controller, else the submitting task; the loader reads the same file once
 * at attach. NULL for another backend. */
static const char *blk_attribution(const struct intp_ctx *ctx,
				   const struct intp_core_backend *b)
{
	const char *cg = ctx->target.cgroup_path;

	if (!cg || !is_ebpf_of_cgroup(b, "ebpf_svctm"))
		return NULL;
	return procutil_cgroup_has_controller(cg, "io") == 1 ? "request_owner"
							     : "submitter";
}

/* The root cgroup has all processes. */
static bool target_is_root(const struct intp_ctx *ctx)
{
	return ctx->target.cgroup_path &&
	       procutil_cgroup_is_root(ctx->target.cgroup_path);
}

/* The metrics that a backend of the whole host serves although intp has a
 * target. */
static void print_host_metrics(FILE *f, const struct intp_ctx *ctx)
{
	bool any = false;

	if (ctx->opts.target.kind == INTP_TARGET_SYSTEM)
		return;
	/* As the path of a container that does not run, which is empty. */
	if (target_is_root(ctx)) {
		fprintf(f,
			"intp: the target is the root of all cgroups, so the "
			"whole host%s\n",
			ctx->opts.target.kind == INTP_TARGET_VM
				? ", but for netp"
			: ctx->target.exact
				? ", but for what --exact leaves out"
				: "");
		return;
	}
	for (size_t m = 0; m < INTP_CORE_METRICS_COUNT; m++) {
		const struct intp_core_backend *b = ctx->sel[m].active;

		if (!b || strcmp(told_scope(ctx, b), "system") != 0)
			continue;
		fprintf(f, "%s%s",
			any ? ", " : "intp: ", intp_core_metric_short_names[m]);
		any = true;
	}
	for (size_t i = 0; ctx->portable_enabled && i < intp_portable_count();
	     i++) {
		if (!intp_portable_of_host(i))
			continue;
		fprintf(f, "%s%s", any ? ", " : "intp: ",
			strrchr(intp_portable_name(i), '.') + 1);
		any = true;
	}
	if (any)
		fprintf(f, ": of the whole host, not only of the target\n");
}

/* What 100 % of the metric is, when that is a guess. */
static void print_guess(FILE *f, const struct intp_ctx *ctx,
			const struct intp_core_backend *b)
{
	struct ceiling c;

	if (ceiling_of(ctx, b, &c) && c.guess)
		fprintf(f, "intp: %s: 100 %% is a guess, %s (%s sets it)\n",
			b->metric, c.source, c.option);
}

/* While a CPU has counters of a cgroup, the kernel does extra work at each
 * change of cgroup there, and with those of a process at each change to or
 * from one of its threads. This changes a load that goes idle very often
 * (ADR-0021). Counters of the whole host do not. */
static void print_target_counters(FILE *f, const struct intp_ctx *ctx)
{
	bool any = false;

	if (strcmp(target_scope(&ctx->target), "system") == 0)
		return;
	for (size_t m = 0; m < INTP_CORE_METRICS_COUNT; m++) {
		if (!ctx->sel[m].active ||
		    strcmp(intp_core_metric_short_names[m], "llcmr") != 0)
			continue;
		fprintf(f, "intp: llcmr");
		any = true;
	}
	for (size_t i = 0; ctx->portable_enabled && i < intp_portable_count();
	     i++) {
		if (!intp_portable_backend(i) ||
		    !strstr(intp_portable_name(i), "membw_est"))
			continue;
		fprintf(f, "%smembw_est", any ? ", " : "intp: ");
		any = true;
	}
	if (any)
		fprintf(f, ": the counters can change a network load, and then "
			   "read too low\n");
}

static bool is_blk_by_kernel(const struct intp_core_backend *b)
{
	return strcmp(b->metric, "blk") == 0 &&
	       (strcmp(b->id, "diskstats") == 0 || strcmp(b->id, "sysfs") == 0);
}

static bool disk_has(const char *disk, const char *file)
{
	char path[128];

	return detect_disk_path(path, sizeof(path), disk, file) == 0 &&
	       procutil_access(path, F_OK) == 0;
}

/* Where the busy time that the kernel has of a disk is wrong. */
static void print_disk_time(FILE *f, const char *disk)
{
	if (detect_disk_time_old()) {
		fprintf(f, "intp: blk: can be far too high or far too low on "
			   "Linux before 5.0\n");
		return;
	}
	if (detect_disk_time_late()) {
		fprintf(f, "intp: blk: can be too high for short requests that "
			   "come several at a time, too low for long ones, and "
			   "too high when these end\n");
		return;
	}
	if (!detect_kernel_before(5, 18) && detect_kernel_before(6, 10))
		fprintf(f, "intp: blk: can be far too high or far too low on "
			   "Linux 5.18 to 6.9 without the stable updates of "
			   "mid-2024\n");
	if (disk && disk[0] && disk_has(disk, "partition"))
		fprintf(f, "intp: blk: too high when several requests start at "
			   "the same moment after a pause\n");
	else
		fprintf(f, "intp: blk: too low while several partitions of a "
			   "disk are in use at a time, and too high or too low "
			   "when several requests start at the same moment "
			   "after a pause\n");
}

/* What the kernel knows only by its clock tick: the time in softirqs, how
 * long a disk was busy, and with nohz=off how long a CPU was idle. Where blk
 * goes by the time of the requests, the kernel counts only that of what has no
 * queue of its own so, such as a volume or an array. */
static bool is_by_tick(const struct intp_ctx *ctx,
		       const struct intp_core_backend *b)
{
	const char *disk = ctx->target.disk;

	if (strcmp(b->id, "procfs_system") == 0)
		return detect_nohz_off();
	return strcmp(b->id, "procfs_softirq") == 0 ||
	       (is_blk_by_kernel(b) &&
		(!detect_disk_time_late() ||
		 (disk && disk[0] && !disk_has(disk, "mq") &&
		  !disk_has(disk, "../mq"))));
}

/* When b counts all disks although one is given, or only one although none
 * is. */
static void print_disks(FILE *f, const struct intp_ctx *ctx,
			const struct intp_core_backend *b)
{
	bool blk = strcmp(b->metric, "blk") == 0;
	bool disk = ctx->target.disk && ctx->target.disk[0];
	bool host = b->scope && strcmp(b->scope, "system") == 0;
	/* A backend that counts all disks leaves these out, and none counts a
	 * RAM disk. */
	bool ram = disk && strncmp(ctx->target.disk, "ram", 3) == 0;
	bool zram = disk && strncmp(ctx->target.disk, "zram", 4) == 0;
	char first[64];

	if (blk && disk && !is_blk_by_kernel(b))
		fprintf(f,
			"intp: blk: of all disks%s, --disk does not pick "
			"one%s\n",
			ram || zram ? " but zram and RAM disks" : "",
			host && !ram ? " (it does with --force-backend "
				       "blk:diskstats)"
				     : "");
	if (blk && !disk && strcmp(b->id, "sysfs") == 0 &&
	    detect_default_disk(first, sizeof(first)) == 0)
		fprintf(f, "intp: blk: only of %s (--disk picks another one)\n",
			first);
}

/* Which interfaces netp and nets are of, when that can surprise. */
static void print_interfaces(FILE *f, const struct intp_ctx *ctx,
			     const struct intp_core_backend *b)
{
	const char *scope = b->scope ? b->scope : "";
	bool given = ctx->target.iface && ctx->target.iface[0];
	bool all = strcmp(scope, "system") == 0;
	bool host = all && (ctx->opts.target.kind == INTP_TARGET_SYSTEM ||
			    target_is_root(ctx));
	bool ebpf = strcmp(b->id, "ebpf_bytes") == 0;
	bool from_container = ebpf && detect_own_netns();
	const char *remedy = ebpf ? "--force-backend netp:procfs " : "";
	struct detect_ifaces here;

	if (strcmp(told_scope(ctx, b), "netns") == 0)
		fprintf(f, "intp: %s: %s\n", b->metric,
			host ? "only of the network namespace of intp, not of "
			       "the host"
			     : "of the whole network namespace of intp, not "
			       "only of the target");
	if (strcmp(b->metric, "netp") != 0)
		return;
	detect_ifaces_here(&here);
	/* From there, --iface cannot pick an interface of the host. */
	if (from_container)
		here.main[0] = '\0';
	/* The BPF programs see all network namespaces. The interface of a
	 * container can leave no trace in this one, as a macvlan. */
	if (all && !given && (ebpf || here.several)) {
		fprintf(f,
			"intp: netp: what passes through several interfaces");
		if (ebpf || here.other[0])
			fprintf(f, ", as the traffic of %s does,",
				here.other[0] ? here.other : "a container");
		/* What the BPF programs see of a packet that is received
		 * through a bond or a VLAN is only one of the interfaces. */
		fprintf(f, " %s for each of them",
			ebpf ? "can count" : "counts");
		if (here.main[0])
			fprintf(f, " (%s--iface %s counts only that one)",
				remedy, here.main);
		else if (!from_container)
			fprintf(f, " (%s--iface picks one)", remedy);
		fprintf(f, "\n");
	}
	/* A process can have a network namespace of its own. Of that the other
	 * backends count all interfaces, too. */
	if (given && (strcmp(b->id, "cgroup") == 0 ||
		      (ebpf && strcmp(scope, "vm") != 0)))
		fprintf(f,
			"intp: netp: of all interfaces, --iface does not "
			"pick one%s\n",
			host ? " (it does with --force-backend netp:procfs)"
			     : "");
}

/* The BPF programs count requests, which a pmem disk does not have. Nor do
 * zram and RAM disks, but without --disk no backend counts these. */
static void print_pmem(FILE *f, const struct intp_core_backend *b)
{
	DIR *d = strcmp(b->id, "ebpf_svctm") == 0
			 ? procutil_opendir("/sys/block")
			 : NULL;
	bool any = false;

	for (struct dirent *e; d && !any && (e = readdir(d));)
		any = strncmp(e->d_name, "pmem", 4) == 0;
	if (d)
		closedir(d);
	if (any)
		fprintf(f, "intp: blk: without the pmem disks, whose I/O the "
			   "BPF programs do not see\n");
}

static void print_by_tick(FILE *f, const struct intp_ctx *ctx)
{
	const char *disk = ctx->target.disk, *but = "";
	bool any = false;

	for (size_t m = 0; m < INTP_CORE_METRICS_COUNT; m++) {
		const struct intp_core_backend *b = ctx->sel[m].active;

		if (!b || !is_by_tick(ctx, b))
			continue;
		fprintf(f, "%s%s",
			any ? ", " : "intp: ", intp_core_metric_short_names[m]);
		any = true;
		if (is_blk_by_kernel(b) && disk && disk[0])
			but = strncmp(disk, "zram", 4) == 0 ||
					      strncmp(disk, "pmem", 4) == 0 ||
					      strncmp(disk, "ram", 3) == 0
				      ? ", but not the I/O of zram, pmem and "
					"RAM disks"
				      : ", but blk only of all disks";
	}
	if (any)
		fprintf(f,
			": by the clock tick of the kernel: short work in step "
			"with it can read 0 or far too much (eBPF measures "
			"it%s)\n",
			but);
}

/* When the kernel does not bring the CPU time of all tasks up to date in time
 * for a sample. That of the whole host goes by the idle time instead. */
static void print_cpu_time(FILE *f, const char *backend)
{
	if (strcmp(backend, "ebpf_sched") == 0 && detect_kernel_before(5, 16))
		fprintf(f, "intp: cpu: without real-time tasks, which Linux "
			   "reports from 5.16 on\n");
	if (strcmp(backend, "procfs_system") != 0 && detect_nohz_full())
		fprintf(f, "intp: cpu: brought up to date only about once a "
			   "second on the CPUs with nohz_full\n");
}

void intp_core_print_caveats(FILE *f, const struct intp_ctx *ctx)
{
	const char *family = intp_llcmr_event_family();

	print_host_metrics(f, ctx);
	print_target_counters(f, ctx);
	print_by_tick(f, ctx);
	for (size_t m = 0; m < INTP_CORE_METRICS_COUNT; m++) {
		const struct intp_core_backend *b = ctx->sel[m].active;
		const char *metric = intp_core_metric_short_names[m];

		if (!b)
			continue;
		print_guess(f, ctx, b);
		print_disks(f, ctx, b);
		print_interfaces(f, ctx, b);
		print_pmem(f, b);
		/* The raw codes, which are for Intel, count the same. */
		if (strcmp(metric, "llcmr") == 0 && family &&
		    strcmp(family, "ll_read") != 0)
			fprintf(f, "intp: llcmr: %s\n",
				detect_cached()->vendor == VENDOR_INTEL
					? "from the generic cache events, not "
					  "comparable with other hosts"
					: "not of the last-level cache, which "
					  "the cores of this CPU do not count");
		if (strcmp(b->id, "procfs_throughput") == 0)
			fprintf(f, "intp: nets: a guess by the number of "
				   "packets, 1 us for each\n");
		if (b->model &&
		    strcmp(b->model, "softirq_byteshare_proxy") == 0)
			fprintf(f, "intp: nets: a guess by the bytes of the "
				   "sockets that were made in the cgroup\n");
		if (strcmp(metric, "netp") == 0 && strcmp(b->id, "cgroup") == 0)
			fprintf(f, "intp: netp: of all processes in the "
				   "network namespace of the target\n");
		if (is_ebpf_of_cgroup(b, "ebpf_bytes"))
			fprintf(f, "intp: netp: only of the sockets that were "
				   "made in the cgroup\n");

		const char *by = blk_attribution(ctx, b);

		if (by && strcmp(by, "submitter") == 0)
			fprintf(f, "intp: blk: without what the kernel writes "
				   "back later, since the cgroup has no io "
				   "controller\n");
		if (is_blk_by_kernel(b))
			print_disk_time(f, ctx->target.disk);
		if (strcmp(b->id, "proxy_from_miss_ratio") == 0)
			fprintf(f, "intp: llcocc: repeats llcmr, it is not the "
				   "occupancy of the cache\n");
		if (strcmp(metric, "cpu") == 0)
			print_cpu_time(f, b->id);
	}
	for (size_t i = 0; ctx->portable_enabled && i < intp_portable_count();
	     i++) {
		const char *note = intp_portable_note(i);

		if (note)
			fprintf(f, "intp: %s: %s\n",
				strrchr(intp_portable_name(i), '.') + 1, note);
	}
}

/* --print-schema: the same as a list of strings. */
static void print_caveat_list(FILE *f, const struct intp_ctx *ctx)
{
	char *text = NULL;
	size_t len = 0;
	FILE *lines = open_memstream(&text, &len);
	const char *sep = "";

	if (lines) {
		intp_core_print_caveats(lines, ctx);
		fclose(lines);
	}
	fprintf(f, "  \"caveats\": [");
	for (char *l = text, *end; l && (end = strchr(l, '\n')); l = end + 1) {
		*end = '\0';
		fprintf(f, "%s\n    \"", sep);
		intp_json_text(f, l + strlen("intp: "));
		fprintf(f, "\"");
		sep = ",";
	}
	fprintf(f, "%s],\n", *sep ? "\n  " : "");
	free(text);
}

static const char *target_kind_str(const struct intp_ctx *ctx)
{
	switch (ctx->opts.target.kind) {
	case INTP_TARGET_PID:
		return "pid";
	case INTP_TARGET_CGROUP:
		return "cgroup";
	case INTP_TARGET_VM:
		return "vm";
	case INTP_TARGET_SYSTEM:
	default:
		return "system";
	}
}

int intp_core_output_target(struct intp_output_target *out)
{
	out->kind = "system";
	out->pid = 0;
	out->cgroup = NULL;
	out->up = -1;
	if (!g_open_ctx)
		return -1;

	const struct intp_ctx *ctx = g_open_ctx;

	out->kind = target_kind_str(ctx);
	if (ctx->opts.target.kind == INTP_TARGET_PID)
		out->pid = ctx->opts.target.pid;
	if (ctx->opts.target.kind == INTP_TARGET_CGROUP &&
	    ctx->cgroup_path_buf[0])
		out->cgroup = ctx->cgroup_path_buf;
	if (ctx->target.cgroup_path || ctx->target.n_pids > 0)
		out->up = !ctx->target_gone;
	return 0;
}

static const char *portable_scope(const struct intp_ctx *ctx, size_t i)
{
	return intp_portable_of_host(i) ? "system" : target_scope(&ctx->target);
}

int intp_core_origin(size_t i, struct intp_core_origin *out)
{
	const struct intp_ctx *ctx = g_open_ctx;

	if (!ctx)
		return -1;
	if (i < INTP_CORE_METRICS_COUNT) {
		const struct intp_core_backend *b = ctx->sel[i].active;
		struct ceiling c;

		if (!b)
			return 0;
		out->metric = ctx->sel[i].full_name;
		out->backend = b->id;
		out->model = b->model;
		out->scope = told_scope(ctx, b);
		out->guess = ceiling_of(ctx, b, &c) ? c.guess : -1;
		return 1;
	}
	i -= INTP_CORE_METRICS_COUNT;
	if (!ctx->portable_enabled || i >= intp_portable_count())
		return -1;
	out->metric = intp_portable_name(i);
	out->backend = intp_portable_backend(i);
	out->model = NULL;
	out->scope = portable_scope(ctx, i);
	out->guess = -1;
	return out->backend != NULL;
}

const char *intp_core_metric_help(const char *name)
{
	if (!g_open_ctx || !name)
		return "";

	const struct intp_metric_schema *s = intp_schema_find(g_open_ctx, name);

	return (s && s->description) ? s->description : "";
}

/* Begin the entry of a metric that is not one of the seven. intp has
 * nothing to say about the stability (NULL) of those of a plugin. */
static void print_metric(FILE *f, const struct intp_metric_schema *s,
			 const char *stability)
{
	fprintf(f, ",\n    \"");
	intp_json_text(f, s->name);
	fprintf(f, "\": {\n      \"unit\": \"%s\",\n", intp_unit_name(s->unit));
	if (stability)
		fprintf(f, "      \"stability\": \"%s\",\n", stability);
	fprintf(f, "      \"description\": \"");
	intp_json_text(f, s->description);
	fprintf(f, "\",\n");
}

int intp_core_print_schema(struct intp_ctx *ctx, int fd)
{
	if (!ctx || fd < 0)
		return -EINVAL;

	int dupfd = dup(fd);

	if (dupfd < 0)
		return -errno;

	FILE *f = fdopen(dupfd, "w");

	if (!f) {
		int err = -errno;

		close(dupfd);
		return err;
	}

	fprintf(f, "{\n");
	fprintf(f, "  \"intp_version\": \"%s\",\n", intp_version_string());
	fprintf(f, "  \"schema_version\": \"%s\",\n", INTP_SCHEMA_VERSION_STR);
	fprintf(f, "  \"host\": \"");
	intp_json_text(f, ctx->host);
	fprintf(f, "\",\n");

	fprintf(f, "  \"target\": { \"kind\": \"%s\"", target_kind_str(ctx));
	if (ctx->opts.target.kind == INTP_TARGET_PID &&
	    ctx->opts.target.pid > 0)
		fprintf(f, ", \"pid\": %d", (int)ctx->opts.target.pid);
	if (ctx->opts.target.kind == INTP_TARGET_CGROUP) {
		fprintf(f, ", \"cgroup\": \"");
		intp_json_text(f, ctx->cgroup_path_buf);
		fprintf(f, "\"");
	}
	fprintf(f, " },\n");

	fprintf(f, "  \"interval_ms\": %u,\n", ctx->opts.interval_ms);
	fprintf(f, "  \"engine\": \"%s\",\n",
		intp_core_engine_name(intp_core_engine_get()));
	print_caveat_list(f, ctx);
	fprintf(f, "  \"metrics\": {\n");

	for (size_t m = 0; m < INTP_CORE_METRICS_COUNT; m++) {
		const struct intp_core_selection *sel = &ctx->sel[m];
		const struct intp_core_backend *b = sel->active;

		fprintf(f, "%s    \"%s\": {\n", m ? ",\n" : "", sel->full_name);
		fprintf(f, "      \"unit\": \"%s\",\n",
			intp_unit_name(INTP_UNIT_RATIO));
		/* Stability per ADR-0008, sourced internally: the seven
		 * core metrics are stable; system.portable.* below is
		 * experimental until its validation campaign passes. */
		fprintf(f, "      \"stability\": \"stable\",\n");
		fprintf(f, "      \"description\": \"");
		intp_json_text(f, metric_descriptions[m]);
		fprintf(f, "\",\n");
		fprintf(f, "      \"available\": %s,\n", b ? "true" : "false");
		if (sel->disabled)
			fprintf(f, "      \"disabled\": true,\n");
		if (b) {
			fprintf(f, "      \"backend\": \"%s\",\n", b->id);
			fprintf(f, "      \"model\": \"%s\",\n",
				b->model ? b->model : "unspecified");
			fprintf(f, "      \"scope\": \"%s\",\n",
				told_scope(ctx, b));
			const char *metric = intp_core_metric_short_names[m];
			const char *family = intp_llcmr_event_family();

			if (strcmp(metric, "llcmr") == 0 && family)
				fprintf(f, "      \"event_family\": \"%s\",\n",
					family);
			const char *encoding = intp_mbw_event_encoding();

			if (strcmp(metric, "mbw") == 0 && encoding)
				fprintf(f,
					"      \"event_encoding\": \"%s\",\n",
					encoding);
			print_ceiling(f, ctx, b);
			if (strcmp(metric, "cpu") == 0)
				print_cpu_norm(f, ctx, b);

			const char *by = blk_attribution(ctx, b);

			if (by)
				fprintf(f, "      \"attribution\": \"%s\",\n",
					by);
		}
		fprintf(f, "      \"rejected\": [");
		int n = 0;

		for (int i = 0; i < sel->n_candidates; i++) {
			if (!sel->rejected[i])
				continue;
			fprintf(f,
				"%s\n        { \"backend\": \"%s\", "
				"\"reason\": \"",
				n++ ? "," : "", sel->candidates[i]->id);
			intp_json_text(f, sel->rejected[i]);
			fprintf(f, "\" }");
		}
		fprintf(f, "%s]\n    }", n ? "\n      " : "");
	}

	/* system.portable.* (ADR-0009): present only when the provider
	 * is enabled; every entry is marked experimental (ADR-0008). */
	for (size_t i = 0; ctx->portable_enabled && i < intp_portable_count();
	     i++) {
		const char *backend = intp_portable_backend(i);

		print_metric(f, &ctx->schema[INTP_CORE_METRICS_COUNT + i],
			     "experimental");
		fprintf(f, "      \"available\": %s",
			backend ? "true" : "false");
		if (intp_portable_disabled(i))
			fprintf(f, ",\n      \"disabled\": true");
		if (backend)
			fprintf(f,
				",\n      \"backend\": \"%s\",\n"
				"      \"scope\": \"%s\"",
				backend, portable_scope(ctx, i));
		fprintf(f, "\n    }");
	}

	const struct intp_plugin_set *set = ctx->plugins;

	for (size_t i = 0; set && i < set->n_providers; i++) {
		const struct intp_plugin_descriptor *plugin =
			set->providers[i].desc;

		for (const struct intp_metric_schema *s = plugin->metrics;
		     s && s->name; s++) {
			print_metric(f, s, NULL);
			fprintf(f, "      \"available\": true,\n"
				   "      \"plugin\": \"");
			intp_json_text(f, plugin->name);
			fprintf(f, "\"\n    }");
		}
	}

	fprintf(f, "\n  }\n}\n");

	int rc = intp_output_flush(f) == 0 ? 0 : -errno;

	fclose(f);
	return rc;
}
