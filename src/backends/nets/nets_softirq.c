/* SPDX-License-Identifier: MIT */
/*
 * nets_softirq.c — network stack utilization, two backends (always
 * DEGRADED).
 *
 * Ported from across-intp:
 *   variants/v2.1-c-abi-cgroup/src/nets.c @ 2e87b30fc762
 * Formulas and backend order preserved verbatim; registration moved
 * from the per-metric accessor singleton to the ADR-0001 linker
 * section.
 *
 *   procfs_softirq	/proc/softirqs NET_TX+NET_RX delta combined with
 *			/proc/stat softirq jiffies. Estimates the
 *			fraction of CPU time spent processing network
 *			softirqs.
 *   procfs_throughput	/proc/net/dev throughput * fixed per-packet
 *			service time (1us/packet typical). Coarser
 *			approximation.
 *
 * IntP V0 measures this via kprobes on dev_queue_xmit and napi paths to
 * get true per-packet service time. V2 cannot replicate that without
 * kernel instrumentation; both backends are documented approximations
 * and report status=DEGRADED. Both backends are system-wide: nets has
 * no per-cgroup source without eBPF.
 */

#include <math.h>
#include <net/if.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../core/core.h"
#include "../../core/detect.h"
#include "../common/procutil.h"
#include "../netp/netp.h"

/* ---- backend 1: softirq-time fraction ---------------------------------- */

/* /proc/stat does not split softirq time per-vector, so we approximate by
 * scaling system softirq jiffies by the (NET_TX+NET_RX)/all ratio derived
 * from /proc/softirqs counts. */
enum { NET, ALL, SOFTIRQ_JIFFIES, JIFFIES, N_COUNTERS };

static struct {
	int valid;
	unsigned long long prev[N_COUNTERS];
} sf;

static int read_softirq_jiffies(unsigned long *out, unsigned long *total)
{
	/* /proc/stat fields after "cpu  ":
	 *  user nice system idle iowait irq softirq steal guest guest_nice
	 *  index  0    1    2    3     4    5     6     7     8     9 */
	FILE *f = procutil_open("/proc/stat");

	if (!f)
		return -1;

	char line[512];

	if (!fgets(line, sizeof(line), f)) {
		fclose(f);
		return -1;
	}
	fclose(f);

	unsigned long u, ni, sy, id, io, ir, sf2, st, gu, gn;
	int n = sscanf(line, "cpu  %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu", &u,
		       &ni, &sy, &id, &io, &ir, &sf2, &st, &gu, &gn);

	if (n < 7)
		return -1;
	if (n < 8)
		st = 0;
	if (n < 9)
		gu = 0;
	if (n < 10)
		gn = 0;
	*out = sf2;
	*total = u + ni + sy + id + io + ir + sf2 + st + gu + gn;
	return 0;
}

/* Read total softirq count from the "TOTAL" row when present (recent kernels)
 * or by approximation: sum of NET_TX+NET_RX is enough to know the *fraction*. */
static int sum_all_softirqs(unsigned long *total_count)
{
	FILE *f = procutil_open("/proc/softirqs");

	if (!f)
		return -1;

	char line[8192];
	unsigned long total = 0;

	/* skip header */
	if (!fgets(line, sizeof(line), f)) {
		fclose(f);
		return -1;
	}
	while (fgets(line, sizeof(line), f)) {
		const char *p = strchr(line, ':');

		if (!p)
			continue;
		p++;
		while (*p) {
			while (*p == ' ' || *p == '\t')
				p++;
			if (!*p || *p == '\n')
				break;

			char *end;
			unsigned long v = strtoul(p, &end, 10);

			if (end == p)
				break;
			total += v;
			p = end;
		}
	}
	fclose(f);
	*total_count = total;
	return 0;
}

static int read_counters(unsigned long long *now)
{
	unsigned long net_tx, net_rx, all, sj, tj;

	if (procutil_read_net_softirqs(&net_tx, &net_rx) != 0 ||
	    sum_all_softirqs(&all) != 0 || read_softirq_jiffies(&sj, &tj) != 0)
		return -1;
	now[NET] = net_tx + net_rx;
	now[ALL] = all;
	now[SOFTIRQ_JIFFIES] = sj;
	now[JIFFIES] = tj;
	return 0;
}

static int softirq_probe(void)
{
	return procutil_access("/proc/softirqs", R_OK) == 0 &&
			       procutil_access("/proc/stat", R_OK) == 0
		       ? 0
		       : -1;
}

static int softirq_init(void)
{
	if (read_counters(sf.prev) != 0)
		return -1;
	sf.valid = 1;
	return 0;
}

static int softirq_read(struct intp_core_sample *out, double interval_sec)
{
	(void)interval_sec;
	if (!sf.valid)
		return -1;

	unsigned long long now[N_COUNTERS], d[N_COUNTERS];
	int rc = 0;

	/* While the clock of /proc/stat stands still there is no time to
	 * divide by. */
	if (read_counters(now) != 0 || now[JIFFIES] == sf.prev[JIFFIES])
		return -1;

	/* A CPU counts softirqs in 32 bits and then starts over. */
	for (int i = 0; i < N_COUNTERS; i++)
		rc |= intp_core_count(&sf.prev[i], now[i], &d[i]);
	if (rc != 0)
		return INTP_CORE_REBASED;

	double net_fraction =
		(d[ALL] > 0) ? (double)d[NET] / (double)d[ALL] : 0.0;

	/* /proc/stat aggregates jiffies across all CPUs (line "cpu " is
	 * the sum), so their ratio is already system-wide-normalized to
	 * [0..1] regardless of core count. To align the metric with V0
	 * (which sums per-event service time across all CPUs without
	 * dividing by num_cores), multiply by the core count —
	 * recovering total CPU-seconds-in-softirq comparable to V0's
	 * cumulative latency model. */
	int num_cores = detect_cached()->num_cores;

	if (num_cores <= 0)
		num_cores = 1;

	double softirq_pct = (double)d[SOFTIRQ_JIFFIES] / (double)d[JIFFIES] *
			     100.0 * (double)num_cores;
	double v = net_fraction * softirq_pct;

	if (v < 0.0)
		v = 0.0;
	if (v > 99.0)
		v = 99.0;
	out->value = v;
	out->status = INTP_CORE_DEGRADED;
	out->backend_id = "procfs_softirq";
	out->note = "approximation_no_kprobes";
	return 0;
}

static void softirq_cleanup(void)
{
	sf.valid = 0;
}

/* ---- backend 2: throughput * fixed per-packet service time ------------- */

static struct {
	int valid;
	struct netp_ifaces prev; /* with their packets */
} tp;

/* True if the interface should be excluded from the aggregate.
 *
 * For *stack* utilization we WANT loopback (HDFS pseudo-distributed,
 * single-host IPC, container --network=host) — those packets do go
 * through the network stack and consume softirq/NAPI time. Bridges and
 * veths still get filtered because their packets are already counted on
 * the underlying physical NIC. */
static int iface_is_virtual(const char *name)
{
	if (!name || !name[0])
		return 1;
	if (strncmp(name, "docker", 6) == 0)
		return 1;
	if (strncmp(name, "br-", 3) == 0)
		return 1;
	if (strncmp(name, "virbr", 5) == 0)
		return 1;
	if (strncmp(name, "veth", 4) == 0)
		return 1;
	return 0;
}

static int phys_packets(struct netp_ifaces *l)
{
	struct netdev_entry *es;
	int n = procutil_read_all_netdev("/proc/net/dev", &es);
	int rc = n < 0 ? -1 : 0;

	for (int i = 0; i < n && rc == 0; i++)
		if (!iface_is_virtual(es[i].iface))
			rc = netp_ifaces_add(l, 0, if_nametoindex(es[i].iface),
					     es[i].iface,
					     es[i].rx_packets +
						     es[i].tx_packets);
	if (n >= 0)
		free(es);
	if (rc != 0)
		netp_ifaces_free(l);
	return rc;
}

static int throughput_probe(void)
{
	/* Usable whenever /proc/net/dev is readable (any Linux). */
	struct netdev_entry e[1];

	return procutil_read_netdev(e, 1) >= 0 ? 0 : -1;
}

static int throughput_init(void)
{
	netp_ifaces_free(&tp.prev);
	if (phys_packets(&tp.prev) != 0)
		return -1;
	tp.valid = 1;
	return 0;
}

static int throughput_read(struct intp_core_sample *out, double interval_sec)
{
	if (!tp.valid || interval_sec <= 0)
		return -1;

	struct netp_ifaces cur = {0};

	if (phys_packets(&cur) != 0)
		return -1;

	/* Interface by interface: in the difference of the sums, one that
	 * goes away hides the packets of the others. */
	long long delta = netp_ifaces_advance(&tp.prev, &cur);

	if (delta < 0)
		return INTP_CORE_REBASED;

	/* Assume 1 microsecond of CPU service time per packet. Total
	 * CPU-seconds spent processing packets in 1s = pps * 1e-6.
	 * Express as percent of one second-of-CPU-time = pps * 1e-6 *
	 * 100. Aligned with V0: do NOT divide by num_cores — the metric
	 * represents cumulative wall-clock spent in the network stack
	 * summed across all CPUs (matches V0 net stack util). */
	double pps = (double)delta / interval_sec;
	double v = pps * 1.0e-6 * 100.0;

	if (v < 0.0)
		v = 0.0;
	if (v > 99.0)
		v = 99.0;
	out->value = v;
	out->status = INTP_CORE_DEGRADED;
	out->backend_id = "procfs_throughput";
	out->note = "throughput_estimate";
	return 0;
}

static void throughput_cleanup(void)
{
	netp_ifaces_free(&tp.prev);
	tp.valid = 0;
}

static const struct intp_core_backend nets_softirq_backend = {
	.metric = "nets",
	.id = "procfs_softirq",
	.description = "/proc/softirqs NET_TX+NET_RX fraction of /proc/stat "
		       "softirq time",
	.model = "softirq_count_time_estimate",
	.scope = "system",
	.requires = "requires readable /proc/softirqs and /proc/stat",
	.priority = INTP_PRIORITY_MEDIUM,
	.probe = softirq_probe,
	.init = softirq_init,
	.read = softirq_read,
	.cleanup = softirq_cleanup,
};

static const struct intp_core_backend nets_throughput_backend = {
	.metric = "nets",
	.id = "procfs_throughput",
	.description =
		"/proc/net/dev packets/sec aggregated * 1us/packet estimate",
	.model = "packet_cost_estimate",
	.scope = "system",
	.requires = "requires readable /proc/net/dev",
	.priority = INTP_PRIORITY_LOWEST,
	.probe = throughput_probe,
	.init = throughput_init,
	.read = throughput_read,
	.cleanup = throughput_cleanup,
};

INTP_BACKEND_REGISTER(nets_softirq_backend);
INTP_BACKEND_REGISTER(nets_throughput_backend);
