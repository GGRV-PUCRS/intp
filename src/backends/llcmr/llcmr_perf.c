/* SPDX-License-Identifier: MIT */
/*
 * llcmr_perf.c — LLC miss ratio, three backends.
 *
 * Ported from across-intp:
 *   variants/v2.1-c-abi-cgroup/src/llcmr.c @ 2e87b30fc762
 * Formulas and backend order preserved verbatim; registration moved
 * from the per-metric accessor singleton to the ADR-0001 linker
 * section.
 *
 *   cgroup		perf_event_open cgroup mode (PERF_FLAG_PID_CGROUP),
 *			one LL-cache loads/misses pair per online CPU,
 *			scoped to the target cgroup. Preferred when the
 *			target names a cgroup.
 *   perf_hwcache	PERF_TYPE_HW_CACHE LL access/miss. One pair per
 *			thread when the target has PIDs (the origin
 *			opened one per PID, which counts the main thread
 *			only); otherwise system-wide, one pair per online
 *			CPU (the origin opened CPU 0 only).
 *   perf_raw		raw vendor codes (Skylake/EPYC fallback table),
 *			with the same per-thread or per-CPU slots.
 *
 * The first two serve the eBPF engine too: v3.3's BPF programs took one
 * interrupt per 1000 events and the kernel limits those (ADR-0021).
 */

#include <linux/perf_event.h>

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

#include "../../core/core.h"
#include "../../core/detect.h"
#include "../common/perfev.h"

typedef struct {
	struct perfev_set loads;
	struct perfev_set misses;
	int valid;
	int arch_fallback; /* PERFEV_LLC_ARCH on any counter (guest vPMU) */
	const char *backend_id;
} llcmr_state_t;

static llcmr_state_t st;

static void set_valid(void);

static void free_state(void)
{
	if (st.valid)
		intp_core_set_llcmr_family(NULL);
	perfev_set_free(&st.loads);
	perfev_set_free(&st.misses);
	memset(&st, 0, sizeof(st));
}

/* Take the baseline of the counters that perfev_open_target() or
 * perfev_open_cpus() opened with the result `family`. */
static int start(const char *backend_id, int family)
{
	if (family < 0 || perfev_set_start(&st.loads) != 0 ||
	    perfev_set_start(&st.misses) != 0) {
		free_state();
		return -1;
	}
	st.arch_fallback = family == PERFEV_LLC_ARCH;
	st.backend_id = backend_id;
	set_valid();
	return 0;
}

/* A pair for each thread of the target. The origin opened one on CPU 0 for
 * the whole system, so llcmr, and the llcocc proxy built on it, saw CPU 0
 * alone; now it is one per online CPU. */
static int start_target(const char *backend_id, perfev_open_fn open_pair)
{
	const struct intp_core_target *t = intp_core_target_get();

	return start(backend_id,
		     perfev_open_target(t->pids, t->n_pids, t->cgroup_path,
					open_pair, &st.loads, &st.misses));
}

/* ---- backend 1: PERF_TYPE_HW_CACHE generic ----------------------------- */

static int hwcache_probe(void)
{
	const system_capabilities_t *c = detect_cached();

	if (!c->perf_usable)
		return -1;
	/* Inside a VM without PMU passthrough, perf_event_open succeeds
	 * but counters never increment — reject here so the fallback
	 * chain can run a degraded backend instead. */
	if (c->env == ENV_VM && !c->pmu_passthrough)
		return -1;

	/* per-task counters allowed when paranoid <= 1, system-wide
	 * needs <= 0 */
	const struct intp_core_target *t = intp_core_target_get();
	int needs_sys = t->n_pids == 0 && !t->cgroup_path;

	if (needs_sys && c->perf_paranoid > 0 && geteuid() != 0)
		return -1;
	if (!needs_sys && c->perf_paranoid > 1 && geteuid() != 0)
		return -1;
	return 0;
}

static int hwcache_init(void)
{
	return start_target("perf_hwcache", perfev_open_llc_cache);
}

static int generic_read(struct intp_core_sample *out, double interval_sec)
{
	(void)interval_sec;
	if (!st.valid)
		return -1;
	if (perfev_set_left_behind(&st.misses,
				   intp_core_target_get()->cgroup_path))
		return INTP_CORE_REOPEN;

	double loads, misses, v;

	if (perfev_set_read(&st.loads, &loads) != 0 ||
	    perfev_set_read(&st.misses, &misses) != 0)
		return -1;
	perfev_set_advance(&st.loads);
	perfev_set_advance(&st.misses);

	if (loads <= 0.0) {
		v = 0.0;
		out->note = "no_cache_activity";
	} else {
		v = misses / loads * 100.0;
		out->note = NULL;
	}
	if (v < 0.0)
		v = 0.0;
	if (v > 99.0)
		v = 99.0;
	out->value = v;
	out->status = INTP_CORE_OK;
	out->backend_id = st.backend_id;
	/* Guest vPMU fallback: architectural cache-references/misses, a
	 * different event family from the host LL-read events. Directional
	 * only; never compare it with a host llcmr value (ADR-0010). */
	if (st.arch_fallback) {
		out->status = INTP_CORE_DEGRADED;
		if (!out->note)
			out->note = "arch_cache_refs";
	}
	return 0;
}

/* Mark the state valid and publish its event family (for --print-schema
 * and the llcocc proxy, ADR-0019): "arch_cache_refs" under a guest vPMU,
 * "vendor_raw" for the perf_raw codes, "ll_read" otherwise. */
static void set_valid(void)
{
	st.valid = 1;
	if (st.arch_fallback)
		intp_core_set_llcmr_family("arch_cache_refs");
	else if (st.backend_id && strcmp(st.backend_id, "perf_raw") == 0)
		intp_core_set_llcmr_family("vendor_raw");
	else
		intp_core_set_llcmr_family("ll_read");
}

static void hwcache_cleanup(void)
{
	free_state();
}

/* ---- backend 2: raw event codes (vendor table) ------------------------- */

typedef struct {
	cpu_vendor_t vendor;
	uint64_t loads_config;
	uint64_t misses_config;
} raw_codes_t;

/* Conservative defaults known to work on common CPUs; users can override
 * via --force-backend if their SoC needs different codes. */
static const raw_codes_t raw_table[] = {
	/* Intel: LONGEST_LAT_CACHE.REFERENCE 0x4F2E,
	 * LONGEST_LAT_CACHE.MISS 0x412E */
	{VENDOR_INTEL, 0x4F2E, 0x412E},
	/* AMD Zen: L3_LOOKUP_STATE = 0x04, L3_MISS = 0x06 (PMCx0F4 family) */
	{VENDOR_AMD, 0x04, 0x06},
	/* ARMv8 LL_CACHE 0x32, LL_CACHE_MISS_RD 0x37 */
	{VENDOR_ARM, 0x32, 0x37},
};

static int raw_probe(void)
{
	const system_capabilities_t *c = detect_cached();

	if (!c->perf_usable)
		return -1;
	if (c->env == ENV_VM && !c->pmu_passthrough)
		return -1;
	return 0;
}

static const raw_codes_t *raw_codes;

static int raw_open(pid_t pid, int cpu, int *fd_loads, int *fd_misses)
{
	*fd_misses = -1;
	*fd_loads =
		perfev_open(PERF_TYPE_RAW, raw_codes->loads_config, pid, cpu);
	if (*fd_loads < 0)
		return -1;
	*fd_misses =
		perfev_open(PERF_TYPE_RAW, raw_codes->misses_config, pid, cpu);
	if (*fd_misses < 0) {
		int saved = errno;

		perfev_close(*fd_loads);
		*fd_loads = -1;
		errno = saved;
		return -1;
	}
	return PERFEV_LLC_LL;
}

static int raw_init(void)
{
	const system_capabilities_t *c = detect_cached();

	raw_codes = NULL;
	for (size_t i = 0; i < sizeof(raw_table) / sizeof(raw_table[0]); i++)
		if (raw_table[i].vendor == c->vendor)
			raw_codes = &raw_table[i];
	if (!raw_codes) {
		errno = EOPNOTSUPP;
		return -1;
	}
	return start_target("perf_raw", raw_open);
}

static void raw_cleanup(void)
{
	free_state();
}

/* ---- backend 0 (preferred): cgroup mode via PERF_FLAG_PID_CGROUP --------
 *
 * One LL-cache loads/misses pair per online CPU, scoped to the target
 * cgroup. Continuous: the kernel counts any task in the cgroup while it
 * runs on that CPU, so children spawned after init are included with no
 * PID re-scan. Reuses generic_read for delta aggregation across the
 * per-CPU fds. */
static int cgroup_probe(void)
{
	const struct intp_core_target *t = intp_core_target_get();

	if (!t || !t->cgroup_path)
		return -1;

	const system_capabilities_t *c = detect_cached();

	if (!c->perf_usable)
		return -1;
	if (c->env == ENV_VM && !c->pmu_passthrough)
		return -1;
	/* cgroup-scope monitoring observes other tasks -> system-wide
	 * privilege. */
	if (c->perf_paranoid > 0 && geteuid() != 0)
		return -1;

	int fd = open(t->cgroup_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);

	if (fd < 0)
		return -1;
	close(fd);
	return 0;
}

static int cgroup_init(void)
{
	const struct intp_core_target *t = intp_core_target_get();
	int cgfd = open(t->cgroup_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);

	if (cgfd < 0)
		return -1;

	int family = perfev_open_cpus(cgfd, perfev_open_llc_cache_cgroup,
				      &st.loads, &st.misses);

	close(cgfd);
	return start("cgroup", family);
}

static void cgroup_cleanup(void)
{
	free_state();
}

static const struct intp_core_backend b_cgroup = {
	.metric = "llcmr",
	.id = "cgroup",
	.description = "perf_event_open cgroup mode (PERF_FLAG_PID_CGROUP), "
		       "per-CPU LL$",
	.model = "miss_per_reference",
	.scope = "cgroup",
	.requires = "requires a cgroup target, PMU-backed perf, and "
		    "perf_event_paranoid <= 0 (or root)",
	.priority = INTP_PRIORITY_MEDIUM,
	.lineage = INTP_LINEAGE_STABLE | INTP_LINEAGE_EBPF,
	.probe = cgroup_probe,
	.init = cgroup_init,
	.read = generic_read,
	.cleanup = cgroup_cleanup,
};

static const struct intp_core_backend b_hwcache = {
	.metric = "llcmr",
	.id = "perf_hwcache",
	.description = "perf_event_open PERF_TYPE_HW_CACHE LL access/miss",
	.model = "miss_per_reference",
	.requires = "requires PMU-backed perf within perf_event_paranoid "
		    "limits (or root)",
	.priority = INTP_PRIORITY_LOW,
	.lineage = INTP_LINEAGE_STABLE | INTP_LINEAGE_EBPF,
	.probe = hwcache_probe,
	.init = hwcache_init,
	.read = generic_read,
	.cleanup = hwcache_cleanup,
};

static const struct intp_core_backend b_raw = {
	.metric = "llcmr",
	.id = "perf_raw",
	.description = "perf_event_open vendor raw codes (fallback)",
	.model = "miss_per_reference",
	.requires = "requires PMU-backed perf (in a VM, PMU passthrough)",
	.priority = INTP_PRIORITY_LOWEST,
	.probe = raw_probe,
	.init = raw_init,
	.read = generic_read,
	.cleanup = raw_cleanup,
};

INTP_BACKEND_REGISTER(b_cgroup);
INTP_BACKEND_REGISTER(b_hwcache);
INTP_BACKEND_REGISTER(b_raw);
