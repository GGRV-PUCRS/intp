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
 */

#include <linux/perf_event.h>

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../core/core.h"
#include "../../core/detect.h"
#include "../common/perfev.h"
#include "../common/procutil.h"

typedef struct {
	int *fd_loads;
	int *fd_misses;
	int n;
	uint64_t *prev_loads;
	uint64_t *prev_misses;
	int valid;
	int arch_fallback; /* PERFEV_LLC_ARCH on any counter (guest vPMU) */
	const char *backend_id;
} llcmr_state_t;

static llcmr_state_t st;

static void set_valid(void);

static int alloc_state(int n)
{
	st.fd_loads = calloc((size_t)n, sizeof(int));
	st.fd_misses = calloc((size_t)n, sizeof(int));
	st.prev_loads = calloc((size_t)n, sizeof(uint64_t));
	st.prev_misses = calloc((size_t)n, sizeof(uint64_t));
	if (!st.fd_loads || !st.fd_misses || !st.prev_loads || !st.prev_misses)
		return -1;
	for (int i = 0; i < n; i++) {
		st.fd_loads[i] = -1;
		st.fd_misses[i] = -1;
	}
	st.n = n;
	return 0;
}

static void free_state(void)
{
	if (st.valid)
		intp_core_set_llcmr_family(NULL);
	if (st.fd_loads)
		for (int i = 0; i < st.n; i++)
			perfev_close(st.fd_loads[i]);
	if (st.fd_misses)
		for (int i = 0; i < st.n; i++)
			perfev_close(st.fd_misses[i]);
	free(st.fd_loads);
	free(st.fd_misses);
	free(st.prev_loads);
	free(st.prev_misses);
	memset(&st, 0, sizeof(st));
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

/* The perf slots that cover the target: one per thread of its processes,
 * on any CPU (*tids set), or, system-wide, one per online CPU (*cpus set,
 * pid -1 in every slot). A system-wide perf event counts a single CPU: the
 * origin opened one on CPU 0, so llcmr, and the llcocc proxy built on it,
 * saw CPU 0 alone. Returns the slot count, or -1. */
static int target_slots(const struct intp_core_target *t, int **cpus,
			pid_t **tids)
{
	*cpus = NULL;
	*tids = NULL;
	if (t->cgroup_path)
		return procutil_read_all_cgroup_threads(t->cgroup_path, tids);
	if (t->n_pids > 0)
		return perfev_target_threads(t->pids, t->n_pids, tids);
	return perfev_online_cpus(cpus);
}

/* A slot whose CPU went offline, or whose thread ended, after the list was
 * read is left empty (-1 fds, read as 0); any other open failure rejects
 * the backend rather than report a subset of the target. */
static int slot_skippable(const int *cpus)
{
	return errno == (cpus ? ENODEV : ESRCH);
}

static int hwcache_init(void)
{
	const struct intp_core_target *t = intp_core_target_get();
	int *cpus, opened = 0;
	pid_t *tids;
	int n = target_slots(t, &cpus, &tids);

	if (n <= 0 || alloc_state(n) != 0)
		goto fail;
	st.backend_id = "perf_hwcache";

	for (int i = 0; i < n; i++) {
		pid_t pid = cpus ? -1 : tids[i];
		int cpu = cpus ? cpus[i] : -1;

		int rc = perfev_open_llc_cache(pid, cpu, &st.fd_loads[i],
					       &st.fd_misses[i]);

		if (rc < 0) {
			if (slot_skippable(cpus))
				continue;
			goto fail;
		}
		if (rc == PERFEV_LLC_ARCH)
			st.arch_fallback = 1;
		perfev_read(st.fd_loads[i], &st.prev_loads[i]);
		perfev_read(st.fd_misses[i], &st.prev_misses[i]);
		opened++;
	}
	if (opened == 0)
		goto fail;
	free(cpus);
	free(tids);
	set_valid();
	return 0;

fail:
	free(cpus);
	free(tids);
	free_state();
	return -1;
}

static int generic_read(struct intp_core_sample *out, double interval_sec)
{
	(void)interval_sec;
	if (!st.valid)
		return -1;

	uint64_t loads_d = 0, miss_d = 0;

	for (int i = 0; i < st.n; i++) {
		uint64_t l = 0, m = 0;

		/* Skip an empty slot, and a failed read: subtracting its 0
		 * would wrap. */
		if (perfev_read(st.fd_loads[i], &l) != 0 ||
		    perfev_read(st.fd_misses[i], &m) != 0)
			continue;
		loads_d += (l - st.prev_loads[i]);
		miss_d += (m - st.prev_misses[i]);
		st.prev_loads[i] = l;
		st.prev_misses[i] = m;
	}

	double v;

	if (loads_d == 0) {
		v = 0.0;
		out->note = "no_cache_activity";
	} else {
		v = ((double)miss_d / (double)loads_d) * 100.0;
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

static int raw_init(void)
{
	const system_capabilities_t *c = detect_cached();
	const raw_codes_t *codes = NULL;

	for (size_t i = 0; i < sizeof(raw_table) / sizeof(raw_table[0]); i++) {
		if (raw_table[i].vendor == c->vendor) {
			codes = &raw_table[i];
			break;
		}
	}
	if (!codes)
		return -1;

	const struct intp_core_target *t = intp_core_target_get();
	int *cpus, opened = 0;
	pid_t *tids;
	int n = target_slots(t, &cpus, &tids);

	if (n <= 0 || alloc_state(n) != 0)
		goto fail;
	st.backend_id = "perf_raw";

	for (int i = 0; i < n; i++) {
		pid_t pid = cpus ? -1 : tids[i];
		int cpu = cpus ? cpus[i] : -1;

		st.fd_loads[i] = perfev_open(PERF_TYPE_RAW, codes->loads_config,
					     pid, cpu);
		if (st.fd_loads[i] >= 0)
			st.fd_misses[i] =
				perfev_open(PERF_TYPE_RAW, codes->misses_config,
					    pid, cpu);
		if (st.fd_loads[i] < 0 || st.fd_misses[i] < 0) {
			if (slot_skippable(cpus)) {
				perfev_close(st.fd_loads[i]);
				st.fd_loads[i] = -1;
				continue;
			}
			goto fail;
		}
		perfev_read(st.fd_loads[i], &st.prev_loads[i]);
		perfev_read(st.fd_misses[i], &st.prev_misses[i]);
		opened++;
	}
	if (opened == 0)
		goto fail;
	free(cpus);
	free(tids);
	set_valid();
	return 0;

fail:
	free(cpus);
	free(tids);
	free_state();
	return -1;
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

	/* The origin opened CPUs 0 to n-1, which misses the last ones when a
	 * CPU in the middle is offline, and skipped any that failed. */
	int *cpus, opened = 0;
	int n = perfev_online_cpus(&cpus);

	if (n <= 0 || alloc_state(n) != 0)
		goto fail;
	st.backend_id = "cgroup";

	for (int i = 0; i < n; i++) {
		int rc = perfev_open_llc_cache_cgroup(cgfd, cpus[i],
						      &st.fd_loads[i],
						      &st.fd_misses[i]);

		if (rc < 0) {
			if (slot_skippable(cpus))
				continue;
			goto fail;
		}
		if (rc == PERFEV_LLC_ARCH)
			st.arch_fallback = 1;
		perfev_read(st.fd_loads[i], &st.prev_loads[i]);
		perfev_read(st.fd_misses[i], &st.prev_misses[i]);
		opened++;
	}
	if (opened == 0)
		goto fail;
	free(cpus);
	close(cgfd);
	set_valid();
	return 0;

fail:
	free(cpus);
	close(cgfd);
	free_state();
	return -1;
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
	.scope = "pid",
	.requires = "requires PMU-backed perf within perf_event_paranoid "
		    "limits (or root)",
	.priority = INTP_PRIORITY_LOW,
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
	.scope = "system",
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
