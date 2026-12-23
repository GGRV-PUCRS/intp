/* SPDX-License-Identifier: MIT */
/*
 * cpu_procfs.c — CPU utilization, three backends.
 *
 * Ported from across-intp:
 *   variants/v2.1-c-abi-cgroup/src/cpu.c @ 2e87b30fc762
 * Formulas and backend order preserved verbatim; registration moved
 * from the per-metric accessor singleton to the ADR-0001 linker
 * section.
 *
 *   cgroup		native per-cgroup CPU via cgroup v2 cpu.stat
 *			usage_usec. Selected when the target names a
 *			cgroup v2 path. Counts all current+future tasks
 *			in the cgroup (no PID snapshot). cpuacct.usage
 *			of a cgroup v1 directory is the same.
 *   procfs_pid		per-PID via /proc/<pid>/stat utime+stime,
 *			normalized by /proc/stat total jiffies delta.
 *			Selected when the target is a set of PIDs.
 *   procfs_system	system-wide /proc/stat (1 - idle/total). The
 *			fallback when no target given.
 *
 * In the origin the last two also served a cgroup without the first one. The
 * processes that it had at the start do not follow a restart, and the whole
 * host is not the cgroup: here cpu is unavailable then.
 */

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../../core/core.h"
#include "../common/procutil.h"

static struct {
	int valid;
	unsigned long jiffies[INTP_CORE_MAX_PIDS]; /* utime+stime, by PID */
	unsigned long total_jiffies;
} pid_state;

static struct {
	int valid;
	unsigned long total_jiffies;
	unsigned long idle_jiffies;
} sys_state;

/* ---- cgroup backend: native per-cgroup CPU via cgroup v2 cpu.stat ----
 *
 * v2.1's distinguishing feature: attribute by cgroup, not by a PID
 * snapshot. cpu.stat's usage_usec is the cumulative CPU time of every
 * task currently in the cgroup (and its descendants), so children
 * spawned after startup are counted automatically — no cgroup.procs
 * re-scan, no churn. Selected ahead of the PID/system backends
 * whenever the target names a cgroup v2 path.
 */
static struct {
	int valid;
	unsigned long long usage_usec; /* cumulative cgroup CPU time */
	double ncpus; /* normalization basis, may be fractional */
} cg_state;

static int usage_from(const char *cgpath, const char *file, const char *format,
		      unsigned long long *out)
{
	char path[512], line[128];
	int rc = -1;

	snprintf(path, sizeof(path), "%s/%s", cgpath, file);

	FILE *f = fopen(path, "r");

	if (!f)
		return -1;
	while (rc != 0 && fgets(line, sizeof(line), f))
		if (sscanf(line, format, out) == 1)
			rc = 0;
	fclose(f);
	return rc;
}

static int cpu_cgroup_usage(const char *cgpath, unsigned long long *out)
{
	if (usage_from(cgpath, "cpu.stat", "usage_usec %llu", out) == 0)
		return 0;
	if (usage_from(cgpath, "cpuacct.usage", "%llu", out) != 0)
		return -1;
	*out /= 1000; /* ns */
	return 0;
}

static int cpu_cgroup_probe(void)
{
	const struct intp_core_target *t = intp_core_target_get();

	unsigned long long used;

	return t && t->cgroup_path ? cpu_cgroup_usage(t->cgroup_path, &used)
				   : -1;
}

static int cpu_cgroup_init(void)
{
	const struct intp_core_target *t = intp_core_target_get();
	long online = sysconf(_SC_NPROCESSORS_ONLN);

	if (cpu_cgroup_usage(t->cgroup_path, &cg_state.usage_usec) != 0)
		return -1;
	if (t->cpu_norm_cgroup &&
	    procutil_cgroup_cpu_capacity(t->cgroup_path) <= 0.0) {
		errno = EOPNOTSUPP; /* cgroup v1 */
		return -1;
	}
	cg_state.ncpus = online > 0 ? (double)online : 1.0;
	cg_state.valid = 1;
	return 0;
}

static int cpu_cgroup_read(struct intp_core_sample *out, double interval_sec)
{
	if (!cg_state.valid)
		return -1;

	const struct intp_core_target *t = intp_core_target_get();
	unsigned long long now = 0, used = 0;
	double ncpus = cg_state.ncpus;

	/* --cpu-norm=cgroup: share of what the cgroup may use (cpuset,
	 * cpu.max), so a pinned container and a guest of the same size read
	 * the same value. The limits can change, and a cgroup that is created
	 * again gets them a moment after its directory. */
	if (t->cpu_norm_cgroup)
		ncpus = procutil_cgroup_cpu_capacity(t->cgroup_path);
	if (ncpus <= 0.0 || cpu_cgroup_usage(t->cgroup_path, &now) != 0)
		return -1;
	if (intp_core_count(&cg_state.usage_usec, now, &used) != 0)
		return INTP_CORE_REBASED;

	/* % of total machine CPU over the window — same normalization
	 * basis as procfs_pid (target CPU time / total available CPU
	 * time across cores). */
	double avail_usec = ncpus * interval_sec * 1e6;
	double v =
		(avail_usec > 0.0) ? ((double)used / avail_usec) * 100.0 : 0.0;

	if (v < 0.0)
		v = 0.0;
	if (v > 100.0)
		v = 100.0;
	out->value = v;
	out->status = INTP_CORE_OK;
	out->backend_id = "cgroup";
	out->note = NULL;
	return 0;
}

static void cpu_cgroup_cleanup(void)
{
	cg_state.valid = 0;
}

static const struct intp_core_backend cpu_cgroup_backend = {
	.metric = "cpu",
	.id = "cgroup",
	.description = "native per-cgroup CPU time via cpu.stat (cgroup v2) or "
		       "cpuacct.usage (v1)",
	.model = "cgroup_cpustat_share",
	.scope = "cgroup",
	.requires = "requires a cgroup target with readable cpu.stat or "
		    "cpuacct.usage",
	.priority = INTP_PRIORITY_MEDIUM,
	.probe = cpu_cgroup_probe,
	.init = cpu_cgroup_init,
	.read = cpu_cgroup_read,
	.cleanup = cpu_cgroup_cleanup,
};

static int cpu_pid_probe(void)
{
	const struct intp_core_target *t = intp_core_target_get();

	return t && !t->cgroup_path && t->n_pids > 0 ? 0 : -1;
}

/* CPU time that the target's processes used since the last call. Taken
 * process by process: over their sum, one that ends hides the others. When
 * one that did not end cannot be read, returns -1 and leaves the time of
 * all of them to the next call. */
static int pid_jiffies_used(unsigned long *used)
{
	static unsigned long now[INTP_CORE_MAX_PIDS];
	const struct intp_core_target *t = intp_core_target_get();

	*used = 0;
	for (int i = 0; i < t->n_pids; i++) {
		unsigned long u = 0, s = 0;

		now[i] = pid_state.jiffies[i];
		errno = 0;
		if (procutil_read_proc_stat(t->pids[i], &u, &s) == 0)
			now[i] = u + s;
		else if (!procutil_gone() || procutil_is_hidden(t->pids[i]))
			return -1;
		if (now[i] > pid_state.jiffies[i])
			*used += now[i] - pid_state.jiffies[i];
	}
	memcpy(pid_state.jiffies, now, (size_t)t->n_pids * sizeof(now[0]));
	return 0;
}

static int cpu_pid_init(void)
{
	unsigned long before;

	memset(&pid_state, 0, sizeof(pid_state));
	if (pid_jiffies_used(&before) != 0 ||
	    procutil_read_stat_total(&pid_state.total_jiffies, NULL) != 0)
		return -1;
	pid_state.valid = 1;
	return 0;
}

static int cpu_pid_read(struct intp_core_sample *out, double interval_sec)
{
	(void)interval_sec;
	if (!pid_state.valid)
		return -1;

	unsigned long tj = 0, dpj = 0;

	/* While the clock of /proc/stat stands still there is no time to
	 * divide by. */
	if (procutil_read_stat_total(&tj, NULL) != 0 ||
	    tj == pid_state.total_jiffies || pid_jiffies_used(&dpj) != 0)
		return -1;

	long dtj = (long)(tj - pid_state.total_jiffies);

	pid_state.total_jiffies = tj;
	if (dtj < 0)
		return INTP_CORE_REBASED;

	/* Target CPU time as a fraction of total CPU time across all
	 * cores (system-relative; see v2.1 DESIGN.md). */
	double v = ((double)dpj / (double)dtj) * 100.0;

	if (v > 100.0)
		v = 100.0;
	out->value = v;
	out->status = INTP_CORE_OK;
	out->backend_id = "procfs_pid";
	out->note = NULL;
	return 0;
}

static void cpu_pid_cleanup(void)
{
	pid_state.valid = 0;
}

static int cpu_sys_probe(void)
{
	const struct intp_core_target *target = intp_core_target_get();
	unsigned long t = 0, i = 0;

	if (target && target->cgroup_path)
		return -1;
	return procutil_read_stat_total(&t, &i) == 0 ? 0 : -1;
}

static int cpu_sys_init(void)
{
	if (procutil_read_stat_total(&sys_state.total_jiffies,
				     &sys_state.idle_jiffies) != 0)
		return -1;
	sys_state.valid = 1;
	return 0;
}

static int cpu_sys_read(struct intp_core_sample *out, double interval_sec)
{
	(void)interval_sec;
	if (!sys_state.valid)
		return -1;

	unsigned long total = 0, idle = 0;

	/* As in cpu_pid_read(). */
	if (procutil_read_stat_total(&total, &idle) != 0 ||
	    total == sys_state.total_jiffies)
		return -1;

	long dt = (long)(total - sys_state.total_jiffies);
	long di = (long)(idle - sys_state.idle_jiffies);

	sys_state.total_jiffies = total;
	sys_state.idle_jiffies = idle;
	if (dt < 0)
		return INTP_CORE_REBASED;

	double v = (1.0 - (double)di / (double)dt) * 100.0;

	if (v < 0.0)
		v = 0.0;
	if (v > 100.0)
		v = 100.0;
	out->value = v;
	out->status = INTP_CORE_OK;
	out->backend_id = "procfs_system";
	out->note = NULL;
	return 0;
}

static void cpu_sys_cleanup(void)
{
	sys_state.valid = 0;
}

static const struct intp_core_backend cpu_pid_backend = {
	.metric = "cpu",
	.id = "procfs_pid",
	.description = "per-PID utime+stime via /proc/<pid>/stat",
	.model = "proc_pid_stat_share",
	.scope = "pid",
	.requires = "requires a PID target",
	.priority = INTP_PRIORITY_LOW,
	.probe = cpu_pid_probe,
	.init = cpu_pid_init,
	.read = cpu_pid_read,
	.cleanup = cpu_pid_cleanup,
};

static const struct intp_core_backend cpu_sys_backend = {
	.metric = "cpu",
	.id = "procfs_system",
	.description = "system-wide /proc/stat (1 - idle/total)",
	.model = "proc_stat_busy_fraction",
	.scope = "system",
	.requires = "requires readable /proc/stat, and no cgroup target",
	.priority = INTP_PRIORITY_LOWEST,
	.probe = cpu_sys_probe,
	.init = cpu_sys_init,
	.read = cpu_sys_read,
	.cleanup = cpu_sys_cleanup,
};

INTP_BACKEND_REGISTER(cpu_cgroup_backend);
INTP_BACKEND_REGISTER(cpu_pid_backend);
INTP_BACKEND_REGISTER(cpu_sys_backend);
