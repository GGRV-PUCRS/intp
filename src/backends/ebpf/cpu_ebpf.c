/* SPDX-License-Identifier: MIT */
/*
 * cpu_ebpf.c — CPU utilization, eBPF backend shim.
 *
 * Ported from across-intp:
 *   variants/v3.3-ebpf-core-cgroup/src/intp_agg.c @ 2e87b30fc762
 * compute_sample()'s canonical cpu slice, verbatim:
 *
 *   cpu = cpu_on_ns_sum / (interval_ns * num_cores) * 100, clamped
 *
 * cpu_on_ns_sum is the on-CPU time closed at sched_switch, gated on
 * the outgoing task's cgroup identity (ancestor gate). Per-cgroup the
 * sum comes from the target's agg_per_cgroup slot, system-wide from
 * agg_global (where the gate passes everything). num_cores resolves
 * through detect_cached(), v3.3's caps.num_cores.
 */

#include <string.h>

#include "../../core/core.h"
#include "../../core/detect.h"
#include "../common/procutil.h"
#include "ebpf_loader.h"

static struct {
	int valid;
	int cgroup_mode;
	int num_cores;
	double basis; /* cpus in the divisor: num_cores, or the cgroup
		       * capacity under --cpu-norm=cgroup */
} cs;

static struct intp_core_backend cpu_ebpf_backend;

/* AUTO engine: keep a per-PID target's scope, and otherwise prefer the
 * exact accounting of cgroup cpu.stat or /proc/stat. The eBPF reading
 * credits on-CPU time only when a task is switched out, so a CPU-bound
 * task that is rarely switched out is under-counted, and a thread
 * already on a CPU when the program attaches is not counted until its
 * next switch. First seen inside KVM guests (JSA section 6.1.2); on a
 * kernel with lazy preemption it also happens on bare metal: four busy
 * workers on four CPUs read 26 % instead of 100 %. --force-backend
 * cpu:ebpf_sched or --engine=ebpf keep it. */
static const char *cpu_ebpf_defer(void)
{
	if (intp_ebpf_pid_target())
		return "per-PID target: eBPF attributes per cgroup or "
		       "system-wide only, so the per-PID backend is kept";
	return "credits on-CPU time only at sched_switch, so a rarely "
	       "switched-out task is under-counted; cpu.stat or procfs "
	       "preferred";
}

static int cpu_ebpf_probe(void)
{
	if (intp_probe_ebpf() != INTP_PROBE_OK)
		return -1;

	const struct intp_core_target *t = intp_core_target_get();

	cpu_ebpf_backend.scope = (t && t->cgroup_path) ? "cgroup" : "system";
	return 0;
}

static int cpu_ebpf_init(void)
{
	if (intp_ebpf_acquire() != 0)
		return -1;
	if (!intp_ebpf_program_ok(INTP_EBPF_CPU)) {
		intp_ebpf_release();
		return -1;
	}
	cs.cgroup_mode = intp_ebpf_have_cgroup();
	cs.num_cores = detect_cached()->num_cores;
	cs.basis = (double)(cs.num_cores > 0 ? cs.num_cores : 1);

	const struct intp_core_target *t = intp_core_target_get();

	if (cs.cgroup_mode && t && t->cgroup_path && t->cpu_norm_cgroup) {
		double cap = procutil_cgroup_cpu_capacity(t->cgroup_path);

		if (cap > 0.0)
			cs.basis = cap;
	}
	cs.valid = 1;
	return 0;
}

static int cpu_ebpf_read(struct intp_core_sample *out, double interval_sec)
{
	if (!cs.valid || interval_sec <= 0)
		return -1;

	struct intp_counters d_cg, d_g;

	if (intp_ebpf_read(INTP_EBPF_SHIM_CPU, interval_sec, &d_cg, &d_g) != 0)
		return -1;

	const struct intp_counters *d = cs.cgroup_mode ? &d_cg : &d_g;
	double interval_ns = interval_sec * 1e9;
	double cpu_ns_available = interval_ns * cs.basis;

	out->value =
		intp_ebpf_safe_pct((double)d->cpu_on_ns_sum, cpu_ns_available);
	out->status = INTP_CORE_OK;
	out->backend_id = "ebpf_sched";
	out->note = NULL;
	return 0;
}

static void cpu_ebpf_cleanup(void)
{
	if (cs.valid) {
		cs.valid = 0;
		intp_ebpf_release();
	}
	memset(&cs, 0, sizeof(cs));
}

static struct intp_core_backend cpu_ebpf_backend = {
	.metric = "cpu",
	.id = "ebpf_sched",
	.description = "eBPF sched_switch on-CPU time, cgroup-identity gated",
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
