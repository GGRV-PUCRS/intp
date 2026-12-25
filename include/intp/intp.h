/* SPDX-License-Identifier: MIT */
/*
 * intp/intp.h — public C API for libintp.
 *
 * libintp is the Linux interference profiler library. It collects the
 * seven core IntP metrics (see metrics.h) plus any plugin-defined
 * metrics, and emits them as structured samples that callers can
 * read synchronously (intp_sample) or stream live (intp_subscribe).
 *
 * Lifecycle:
 *
 *	struct intp_ctx *ctx;
 *	int err = intp_open(&(struct intp_options) {
 *		.target = INTP_TARGET_SYSTEM,
 *		.interval_ms = 1000,
 *	}, &ctx);
 *	if (err)
 *		exit_or_handle(err);
 *
 *	struct intp_sample sample;
 *	while (intp_sample(ctx, &sample) == 0)
 *		consume(&sample);
 *
 *	intp_close(ctx);
 *
 * For live streaming consumers, use intp_subscribe instead of polling
 * intp_sample.
 *
 * This header is the only one libintp consumers need to include for
 * the synchronous polling API. metrics.h, schema.h, and plugin.h are
 * pulled in transitively where relevant.
 */

#ifndef INTP_INTP_H
#define INTP_INTP_H

#include <intp/metrics.h>
#include <intp/schema.h>
#include <intp/version.h>

#include <sys/types.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------------ */
/* Versioning                                                                */
/* ------------------------------------------------------------------------ */

/**
 * intp_version_string — return the libintp version as a static string.
 *
 * Format: "MAJOR.MINOR.PATCH" with optional "-suffix" for pre-release
 * builds. The string is statically allocated; do not free.
 */
const char *intp_version_string(void);

/* ------------------------------------------------------------------------ */
/* Targets                                                                   */
/* ------------------------------------------------------------------------ */

/**
 * enum intp_target_kind — what to profile.
 *
 * INTP_TARGET_SYSTEM	 - the whole host (no PID/cgroup attachment).
 * INTP_TARGET_PID	 - a single process, all its threads. Set
 *			   target.pid.
 * INTP_TARGET_CGROUP	 - a cgroup-v2 path. Set target.cgroup_path.
 * INTP_TARGET_VM	 - a KVM/QEMU virtual machine. EXPERIMENTAL
 *			   (ADR-0008): requires opts.experimental;
 *			   intp_open() returns -EPERM otherwise. Set
 *			   tap_iface to the host-side tap/vnet interface
 *			   (drives netp); optionally set cgroup_path in
 *			   the union to the VM's qemu scope so the other
 *			   metrics, except nets, attribute to the VM's
 *			   cgroup.
 */
enum intp_target_kind {
	INTP_TARGET_SYSTEM = 0,
	INTP_TARGET_PID,
	INTP_TARGET_CGROUP,
	INTP_TARGET_VM,
};

struct intp_target {
	enum intp_target_kind kind;
	union {
		pid_t pid;
		const char *cgroup_path;
	};
	/** Host-side tap/vnet interface for INTP_TARGET_VM netp; used
	 *  together with cgroup_path (in the union above) for the other
	 *  metrics. NULL for non-VM targets. Layout-append-only. */
	const char *tap_iface;
};

/* ------------------------------------------------------------------------ */
/* Options                                                                   */
/* ------------------------------------------------------------------------ */

/**
 * struct intp_options — passed to intp_open().
 *
 * Zero-initialised callers get sensible defaults: system target,
 * 1000 ms interval, all backends auto-selected.
 */
struct intp_options {
	struct intp_target target;

	/** Sampling interval in milliseconds. Defaults to 1000. */
	uint32_t interval_ms;

	/** Optional plugin search dirs (NULL-terminated). NULL → use
	 *  the standard search path documented in PLUGINS.md. Ignored,
	 *  with a message, in a program that is setuid or setgid or has
	 *  file capabilities. */
	const char *const *plugin_dirs;

	/** Optional list of explicitly disabled plugins (by name). */
	const char *const *disabled_plugins;

	/** Optional list of explicitly disabled backends (by name). */
	const char *const *disabled_backends;

	/** Verbosity: 0 = only what fails, such as an entry in one of the
	 *  lists above that has no effect; 1 = warnings, 2 = info, 3 = debug.
	 *  All of it goes to standard error. */
	int log_level;

	/** Opt in to experimental features (ADR-0008). Experimental
	 *  surfaces (INTP_TARGET_VM, the system.portable.* metric set)
	 *  are pending their validation campaign; intp_open() returns
	 *  -EPERM when one is requested without this flag. Defaults to
	 *  false. Layout-append-only. */
	bool experimental;
};

/* ------------------------------------------------------------------------ */
/* Lifecycle                                                                 */
/* ------------------------------------------------------------------------ */

struct intp_ctx;

/**
 * intp_open — create a libintp context and resolve backends.
 *
 * Loads plugins from the configured search path, runs the capability
 * probe per backend, and selects the highest-priority backend
 * available for each metric. The result is recorded and visible via
 * intp_print_schema().
 *
 * The cache counters take file descriptors until intp_close(): three for
 * each thread of a process target, or of a cgroup read without root, and
 * up to four for each CPU otherwise. When the process runs out of them,
 * llcmr is unavailable; it can do without the third one. The library does
 * not change RLIMIT_NOFILE. intp(1) raises the soft limit first, and a
 * program that profiles processes with hundreds of threads, or runs on
 * hundreds of CPUs, should too.
 *
 * Returns 0 on success; a negative errno-style code on failure, among
 * them -ESRCH, -ENOENT and -ENODEV when the process, the cgroup or the
 * tap interface of the target does not exist, -EACCES when /proc hides the
 * process from the user, -EREMOTE when /proc is that of another PID namespace
 * than the program is in and there is a target, -ESTALE when the cgroup was
 * created again each time that intp opened its backends, and -EBUSY when the
 * program already has a context open.
 */
int intp_open(const struct intp_options *opts, struct intp_ctx **out);

/**
 * intp_close — tear down a libintp context.
 *
 * Idempotent; safe to call with NULL.
 */
void intp_close(struct intp_ctx *ctx);

/* ------------------------------------------------------------------------ */
/* Synchronous sampling                                                      */
/* ------------------------------------------------------------------------ */

/**
 * intp_sample — collect one sample.
 *
 * Blocks until the next sample is ready (subject to opts.interval_ms).
 * Each value is the mean since the metric was last read: over one
 * interval, or over more after a sample in which it could not be read, or
 * when the call comes late. llcocc is the occupancy of the cache at the
 * time of the call.
 *
 * The returned struct's lifetime is tied to ctx; do not free its
 * fields. Subsequent calls overwrite the buffer.
 *
 * Returns 0 on success, -EINTR on signal, -ENODEV when no metric can be
 * measured, other negative errno on failure.
 */
int intp_sample(struct intp_ctx *ctx, struct intp_sample *out);

/* ------------------------------------------------------------------------ */
/* Streaming                                                                 */
/* ------------------------------------------------------------------------ */

/**
 * intp_sample_callback — callback invoked once per sample.
 *
 * The sample pointer is valid for the duration of the callback only.
 * Returning a non-zero value asks intp_subscribe() to stop and return.
 */
typedef int (*intp_sample_callback)(const struct intp_sample *sample,
				    void *user);

/**
 * intp_subscribe — stream samples to the callback until it asks to stop.
 *
 * Same selection logic as intp_sample(); samples are emitted at
 * opts.interval_ms cadence.
 *
 * Returns 0 if the callback asked to stop cleanly, negative errno on
 * failure.
 */
int intp_subscribe(struct intp_ctx *ctx, intp_sample_callback cb, void *user);

/* ------------------------------------------------------------------------ */
/* Schema introspection                                                      */
/* ------------------------------------------------------------------------ */

/**
 * intp_print_schema — write a JSON description of the metrics to fd.
 *
 * Includes the unit and the selected backend of each core metric and, when
 * they are on, of each portable metric, and the unit and the plugin of each
 * metric of a loaded plugin. It is not a JSON Schema.
 *
 * Returns 0 on success, negative errno on failure.
 */
int intp_print_schema(struct intp_ctx *ctx, int fd);

/* ------------------------------------------------------------------------ */
/* Error handling                                                            */
/* ------------------------------------------------------------------------ */

/**
 * intp_strerror — translate an intp error code into a static string.
 */
const char *intp_strerror(int err);

/* ------------------------------------------------------------------------ */
/* Runtime compatibility probes                                              */
/* ------------------------------------------------------------------------ */

/**
 * enum intp_probe_result — outcome of a runtime capability probe.
 *
 * Exposed so that callers can distinguish "this kernel can't do it" from
 * "this process isn't permitted to do it" — those need different
 * remediation (kernel upgrade vs. CAP_BPF / sysctl tuning).
 */
enum intp_probe_result {
	INTP_PROBE_OK = 0,
	INTP_PROBE_UNSUPPORTED,	   /* feature not built into libintp */
	INTP_PROBE_KERNEL_TOO_OLD, /* kernel lacks the required surface */
	INTP_PROBE_NOT_PERMITTED, /* CAP_BPF / CAP_PERFMON / equivalent missing */
	INTP_PROBE_ERROR,	  /* probe itself failed; check errno */
};

/**
 * intp_probe_ebpf — check whether the eBPF backends will work on this host.
 *
 * Lightweight probe: asks libbpf whether the kernel accepts a kprobe-type
 * BPF program. Does NOT load any persistent program or attach to anything.
 * Safe to call as an unprivileged user; returns INTP_PROBE_NOT_PERMITTED
 * in that case.
 *
 * Returns INTP_PROBE_UNSUPPORTED if libintp was built with
 * -Dwith_ebpf=disabled (i.e. without libbpf at all).
 */
enum intp_probe_result intp_probe_ebpf(void);

/* ------------------------------------------------------------------------ */
/* Output sinks                                                              */
/* ------------------------------------------------------------------------ */

/**
 * intp_serve_prometheus — start the Prometheus exposition HTTP server.
 *
 * Binds 127.0.0.1:port and serves /metrics in the standard Prometheus text
 * format. Blocks until SIGINT/SIGTERM, then returns 0. The --serve option
 * of the CLI can bind another address.
 *
 * A background thread runs the normal sampling loop on a default
 * system-wide context (1 s cadence); each scrape renders the latest
 * sample. Unavailable metrics are omitted — never exported as 0 — and
 * intp_metrics_implemented reports how many of the seven core metrics
 * carry real values on this host. intp_scrape_staleness_seconds ages
 * the rendered sample for alerting. Consumers needing targeting or a
 * different cadence open their own context and drive the CLI's
 * --serve path instead.
 *
 * Returns 0 on clean shutdown, negative errno on bind/start failure,
 * -ENODEV when no metric can be measured, and -ENOSYS if libintp was built
 * with -Dwith_prometheus=false.
 */
int intp_serve_prometheus(uint16_t port);

#ifdef __cplusplus
}
#endif

#endif /* INTP_INTP_H */
