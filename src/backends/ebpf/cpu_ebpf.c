/* SPDX-License-Identifier: MIT */
/*
 * cpu_ebpf.c — CPU utilization, eBPF backend shim.
 *
 * Ported from across-intp:
 *   variants/v3.3-ebpf-core-cgroup/src/intp_agg.c @ 2e87b30fc762
 * compute_sample()'s canonical cpu slice:
 *
 *   cpu = cpu_on_ns_sum / (interval_ns * CPUs) * 100
 *
 * cpu_on_ns_sum is the runtime the kernel accounts in update_curr(),
 * summed from sched_stat_runtime and gated on the task's cgroup
 * identity (ancestor gate; ADR-0017). Per-cgroup the
 * sum comes from the target's agg_per_cgroup slot, system-wide from
 * agg_global (where the gate passes everything). v3.3 counted the CPUs at
 * the start only, and dropped what is above 100 % instead of keeping it for
 * the next sample.
 */

#include <errno.h>
#include <string.h>

#include "../../core/core.h"
#include "ebpf_loader.h"

static struct {
	int valid;
	int cgroup_mode;
	double basis; /* CPUs in the divisor, see intp_core_cpus() */
	double left;  /* see intp_core_share() */
} cs;

static struct intp_core_backend cpu_ebpf_backend;

/* AUTO engine: keep a per-PID target's scope, and otherwise prefer
 * cgroup cpu.stat, the same time without a BPF program, or the idle time
 * in /proc/stat. Through the v3.3 port of across-intp v0.2.3
 * the eBPF reading credited on-CPU time only when a task was switched
 * out, so a CPU-bound task that was rarely switched out was
 * under-counted (inside KVM guests, JSA section 6.1.2, and on bare
 * metal under lazy preemption: four busy workers on four CPUs read
 * 26 % instead of 100 %). It now sums sched_stat_runtime (ADR-0017);
 * AUTO keeps the cheaper reading. --force-backend cpu:ebpf_sched or
 * --engine=ebpf select it. */
static const char *cpu_ebpf_defer(void)
{
	if (intp_ebpf_pid_target())
		return "per-PID target: eBPF attributes per cgroup or "
		       "system-wide only, so the per-PID backend is kept";
	return "the kernel measures it without a BPF program (cpu.stat, or "
	       "the idle time in /proc/stat), so that is preferred";
}

static int cpu_ebpf_probe(void)
{
	if (intp_probe_ebpf() != INTP_PROBE_OK)
		return -1;

	const struct intp_core_target *t = intp_core_target_get();

	cpu_ebpf_backend.scope = (t && t->cgroup_path) ? "cgroup" : "system";
	return 0;
}

static int take_basis(void)
{
	return intp_core_cpus(&cs.basis,
			      cs.cgroup_mode &&
				      intp_core_target_get()->cpu_norm_cgroup);
}

static int cpu_ebpf_init(void)
{
	if (intp_ebpf_acquire() != 0)
		return -1;
	cs.valid = 1;
	cs.left = 0;
	cs.cgroup_mode = intp_ebpf_have_cgroup();
	if (take_basis() < 0) {
		errno = EOPNOTSUPP; /* the limits are in cgroup v1 */
		return -1;
	}
	return intp_ebpf_program_ok(INTP_EBPF_CPU) ? 0 : -1;
}

static int cpu_ebpf_read(struct intp_core_sample *out, double interval_sec)
{
	(void)interval_sec;
	if (!cs.valid)
		return -1;

	struct intp_counters d_cg, d_g;
	double sec;

	if (intp_ebpf_read(&sec, &d_cg, &d_g) != 0)
		return -1;

	int rc = take_basis();

	if (rc != 0) {
		cs.left = 0;
		return rc;
	}

	const struct intp_counters *d = cs.cgroup_mode ? &d_cg : &d_g;
	double cpus_ns = cs.basis * 1e9;

	out->value = intp_core_share((double)d->cpu_on_ns_sum, cpus_ns * sec,
				     cpus_ns * INTP_CORE_CLOCK_TICK, &cs.left);
	out->status = INTP_CORE_OK;
	out->backend_id = "ebpf_sched";
	out->note = NULL;
	return 0;
}

static void cpu_ebpf_cleanup(void)
{
	intp_ebpf_release(cs.valid);
	memset(&cs, 0, sizeof(cs));
}

static struct intp_core_backend cpu_ebpf_backend = {
	.metric = "cpu",
	.id = "ebpf_sched",
	.description = "eBPF sched_stat_runtime CPU time, cgroup gated",
	.model = "sched_oncpu_share",
	.scope = "system",
	.requires = "requires eBPF (kernel 5.8+, BTF, CAP_BPF or root)",
	.priority = INTP_PRIORITY_HIGH,
	.lineage = INTP_LINEAGE_EBPF,
	.defer = cpu_ebpf_defer,
	.probe = cpu_ebpf_probe,
	.init = cpu_ebpf_init,
	.read = cpu_ebpf_read,
	.cleanup = cpu_ebpf_cleanup,
};

INTP_BACKEND_REGISTER(cpu_ebpf_backend);
