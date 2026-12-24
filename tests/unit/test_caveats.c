/* SPDX-License-Identifier: MIT */
/*
 * test_caveats.c — what intp says when it starts of the values that go by a
 * guess, and of those that are not what the metric or the target asks for.
 */

#include <net/if.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/core/core.h"
#include "../../src/core/detect.h"
#include "../../src/plugins/portable-metrics/portable.h"
#include "intp_test.h"

static struct intp_ctx ctx;
static struct intp_core_backend active[INTP_CORE_METRICS_COUNT];

/* The selection of a metric, with a backend of that id and scope or none. */
static void use(const char *metric, const char *id, const char *scope)
{
	for (size_t m = 0; m < INTP_CORE_METRICS_COUNT; m++) {
		if (strcmp(intp_core_metric_short_names[m], metric) != 0)
			continue;
		active[m].metric = metric;
		active[m].id = id;
		active[m].scope = scope;
		ctx.sel[m].active = id ? &active[m] : NULL;
	}
}

/* An interface whose speed the kernel knows, or NULL. */
static const char *with_speed(void)
{
	struct if_nameindex *all = if_nameindex();
	static char name[IF_NAMESIZE];

	name[0] = '\0';
	for (struct if_nameindex *i = all; i && i->if_name && !name[0]; i++)
		if (detect_nic_speed_bps(i->if_name) > 0)
			snprintf(name, sizeof(name), "%s", i->if_name);
	if (all)
		if_freenameindex(all);
	return name[0] ? name : NULL;
}

static const char *said(void)
{
	static char text[2048];
	FILE *f = fmemopen(text, sizeof(text), "w");

	text[0] = '\0';
	if (f) {
		intp_core_print_caveats(f, &ctx);
		fclose(f);
	}
	return text;
}

int main(void)
{
	INTP_TEST_BEGIN("core/caveats");

	INTP_EXPECT_STREQ(said(), "");

	/* Of the whole host, although there is a target. */
	use("nets", "procfs_softirq", "system");
	use("cpu", "cgroup", "cgroup");
	use("llcocc", "resctrl", NULL);
	INTP_EXPECT_STREQ(said(), "");
	/* A virtual machine whose cgroup is not given. */
	ctx.opts.target.kind = INTP_TARGET_VM;
	INTP_EXPECT_STREQ(said(), "intp: nets, llcocc: of the whole host, not "
				  "only of the target\n");
	ctx.target.cgroup_path = "/sys/fs/cgroup/x";
	INTP_EXPECT_STREQ(said(), "intp: nets: of the whole host, not only of "
				  "the target\n");
	ctx.target.cgroup_path = NULL;
	ctx.target.n_pids = 1;
	ctx.opts.target.kind = INTP_TARGET_PID;
	INTP_EXPECT_STREQ(said(), "intp: nets: of the whole host, not only of "
				  "the target\n");
	use("cpu", "ebpf_sched", "system");
	INTP_EXPECT_STREQ(said(), "intp: nets, cpu: of the whole host, not "
				  "only of the target\n");
	ctx.opts.target.kind = INTP_TARGET_SYSTEM;

	/* The kernel has no speed for the loopback interface. */
	use("netp", "procfs", "system");
	ctx.target.iface = "lo";
	INTP_EXPECT_STREQ(said(),
			  "intp: netp: 100 % is a guess, 1 Gbit/s: the speed "
			  "of lo is not known (--nic-speed-bps sets it)\n");
	ctx.target.nic_speed_bps_override = 1000;
	INTP_EXPECT_STREQ(said(), "");
	ctx.target.nic_speed_bps_override = 0;
	ctx.target.iface = with_speed();
	if (ctx.target.iface)
		INTP_EXPECT_STREQ(said(), "");
	use("netp", NULL, NULL);

	/* The bytes of a cgroup, as a share of what such a disk does. */
	use("blk", "cgroup", "cgroup");
	ctx.target.disk = "nvme0n1";
	INTP_EXPECT_STREQ(said(),
			  "intp: blk: 100 % is a guess, 3500 MB/s for this "
			  "kind of disk (--disk-bw-max-bps sets it)\n");
	ctx.target.disk = "none";
	INTP_EXPECT_STREQ(said(), "intp: blk: 100 % is a guess, 500 MB/s "
				  "(--disk-bw-max-bps sets it)\n");
	ctx.target.disk_bw_max_bps_override = 1000;
	INTP_EXPECT_STREQ(said(), "");
	ctx.target.disk_bw_max_bps_override = 0;
	use("blk", "diskstats", "system");
	INTP_EXPECT_STREQ(said(), "");

	/* The peak of the memory of a host with EDAC, with and without the
	 * speed of the DIMMs. */
	struct detect_mbw_found found = {.edac = 8, .speed_mt = 4400};

	use("mbw", "resctrl_mbm", NULL);
	(void)detect_mbw_ceiling(&found, "");
	INTP_EXPECT_STREQ(said(), "");
	found.speed_mt = 0;
	(void)detect_mbw_ceiling(&found, "");
	INTP_EXPECT(strstr(said(),
			   "intp: mbw: 100 % is a guess, 8 memory "
			   "channels (EDAC) x 2400 MT/s (DDR4") == said());
	ctx.target.mem_bw_max_bps_override = 1000;
	INTP_EXPECT_STREQ(said(), "");

	/* Cache events that are not those that Linux has for the last level. */
	const system_capabilities_t *cached = detect_cached();
	system_capabilities_t *caps;

	memcpy(&caps, &cached, sizeof(caps));
	use("llcmr", "perf_hwcache", NULL);
	intp_core_set_llcmr_family("ll_read");
	INTP_EXPECT_STREQ(said(), "");
	intp_core_set_llcmr_family("arch_cache_refs");
	caps->vendor = VENDOR_INTEL;
	INTP_EXPECT_STREQ(said(),
			  "intp: llcmr: from the generic cache events, not "
			  "comparable with other hosts\n");
	caps->vendor = VENDOR_AMD;
	INTP_EXPECT_STREQ(said(),
			  "intp: llcmr: not of the last-level cache, which the "
			  "cores of this CPU do not count\n");
	use("llcmr", "perf_raw", NULL);
	intp_core_set_llcmr_family("vendor_raw");
	caps->vendor = VENDOR_INTEL;
	INTP_EXPECT_STREQ(said(),
			  "intp: llcmr: from the generic cache events, not "
			  "comparable with other hosts\n");
	intp_core_set_llcmr_family("ll_read");
	/* The counters of a cgroup change some loads. */
	use("llcmr", "cgroup", "cgroup");
	INTP_EXPECT_STREQ(said(), "intp: llcmr: the counters can change a "
				  "network load, and then read too low\n");
	use("llcmr", "perf_hwcache", NULL);
	INTP_EXPECT_STREQ(said(), "");
	use("llcocc", "proxy_from_miss_ratio", NULL);
	INTP_EXPECT_STREQ(said(), "intp: llcocc: repeats llcmr, it is not the "
				  "occupancy of the cache\n");
	use("llcocc", NULL, NULL);
	use("nets", "procfs_throughput", "system");
	INTP_EXPECT_STREQ(said(), "intp: nets: a guess by the number of "
				  "packets, 1 us for each\n");

	/* What is not of the target alone, or not measured. */
	size_t nets = 0;

	while (strcmp(intp_core_metric_short_names[nets], "nets") != 0)
		nets++;
	use("nets", "ebpf_softirq", "cgroup");
	INTP_EXPECT_STREQ(said(), "");
	active[nets].model = "softirq_byteshare_proxy";
	INTP_EXPECT_STREQ(said(), "intp: nets: a guess by the bytes of the "
				  "sockets that were made in the cgroup\n");
	use("nets", NULL, NULL);
	use("netp", "cgroup", NULL);
	ctx.target.nic_speed_bps_override = 1000;
	INTP_EXPECT_STREQ(said(), "intp: netp: of all processes in the "
				  "network namespace of the target\n");
	use("netp", "ebpf_bytes", "system");
	INTP_EXPECT_STREQ(said(), "");
	use("netp", "ebpf_bytes", "cgroup");
	INTP_EXPECT_STREQ(said(), "intp: netp: only of the sockets that were "
				  "made in the cgroup\n");
	use("netp", NULL, NULL);

	/* Without its own io controller a cgroup has nothing by which the
	 * kernel tells whose data it writes back. */
	use("blk", "ebpf_svctm", "cgroup");
	INTP_EXPECT_STREQ(said(), "");
	ctx.target.cgroup_path = "/nonexistent";
	INTP_EXPECT_STREQ(said(), "intp: blk: without what the kernel writes "
				  "back later, since the cgroup has no io "
				  "controller\n");
	use("blk", "ebpf_svctm", "system");
	INTP_EXPECT_STREQ(said(), "");
	ctx.target.cgroup_path = NULL;
	use("blk", NULL, NULL);

	/* The portable ones, where the kernel has the file. */
	size_t i = 0;

	while (!strstr(intp_portable_name(i), "schedlat"))
		i++;
	INTP_EXPECT_EQ(intp_portable_force("schedlat", "psi_cpu_system"), 0);
	INTP_EXPECT_EQ(intp_portable_select_and_init(), 0);
	if (intp_portable_backend(i)) {
		INTP_EXPECT(!strstr(said(), "schedlat"));
		ctx.portable_enabled = true;
		INTP_EXPECT(strstr(said(), "intp: schedlat: the share of the "
					   "time in which a task waited, not "
					   "comparable with the other "
					   "backends\n"));
	}
	intp_portable_cleanup();
	return INTP_TEST_END();
}
