/* SPDX-License-Identifier: MIT */
/*
 * test_caveats.c — what intp says when it starts of the values that go by a
 * guess, and of those that are not what the metric or the target asks for.
 */

#include <sys/utsname.h>

#include <net/if.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/core/core.h"
#include "../../src/core/detect.h"
#include "../../src/plugins/portable-metrics/portable.h"
#include "fake_files.h"
#include "intp_test.h"

static struct intp_core_backend active[INTP_CORE_METRICS_COUNT];

static const char *kernel = "6.12.0";

int uname(struct utsname *u)
{
	memset(u, 0, sizeof(*u));
	snprintf(u->release, sizeof(u->release), "%s", kernel);
	return 0;
}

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

#define TICK                                                               \
	"by the clock tick of the kernel: short work in step with it can " \
	"read 0 or far too much (eBPF measures it"
#define BY_TICK	       TICK ")\n"
#define BY_TICK_OF_ONE TICK ", but blk only of all disks)\n"
#define BY_TICK_UNSEEN TICK ", but not the I/O of zram, pmem and RAM disks)\n"
#define SEVERAL	       "when several requests start at the same moment after a pause\n"
#define SEVERAL_PARTITIONS                                                  \
	"intp: blk: too low while several partitions of a disk are in use " \
	"at a time, and too high or too low " SEVERAL
#define OF_A_PARTITION "intp: blk: too high " SEVERAL
#define LONG_AND_SHORT                                                     \
	"intp: blk: can be too high for short requests that come several " \
	"at a time, too low for long ones, and too high when these end\n"
#define NO_UPDATES                                                        \
	"intp: blk: can be far too high or far too low on Linux 5.18 to " \
	"6.9 without the stable updates of mid-2024\n"

/* What the kernel does not measure, or not in time. */
static void test_kernel(void)
{
	static const char blk[] = LONG_AND_SHORT;
	static const char volume[] =
		"intp: blk: " BY_TICK_OF_ONE LONG_AND_SHORT;
	static const char tick[] = "intp: blk: " BY_TICK SEVERAL_PARTITIONS;
	static const char tick_of_one[] =
		"intp: blk: " BY_TICK_OF_ONE SEVERAL_PARTITIONS;
	static const char late[] =
		"intp: cpu: brought up to date only about once a second on the "
		"CPUs with nohz_full\n";

	INTP_EXPECT(mkdtemp(root) != NULL);
	procutil_set_root(root);
	use("nets", "procfs_softirq", "system");
	use("blk", "diskstats", "system");
	INTP_EXPECT_STREQ(said(),
			  "intp: nets, blk: " BY_TICK SEVERAL_PARTITIONS);
	use("nets", "ebpf_softirq", "system");
	use("blk", "sysfs", "system");
	INTP_EXPECT_STREQ(said(), tick);
	kernel = "6.10.0";
	INTP_EXPECT_STREQ(said(), tick);
	kernel = "6.9.12-amd64";
	INTP_EXPECT_STREQ(said(),
			  "intp: blk: " BY_TICK NO_UPDATES SEVERAL_PARTITIONS);
	kernel = "5.18.0";
	INTP_EXPECT_STREQ(said(),
			  "intp: blk: " BY_TICK NO_UPDATES SEVERAL_PARTITIONS);
	kernel = "5.14.0-503.11.1.el9_5.x86_64"; /* it counts like later ones */
	INTP_EXPECT_STREQ(said(), tick);
	kernel = "5.14.0-427.13.1.el9_4.x86_64";
	INTP_EXPECT_STREQ(said(), blk);
	kernel = "5.17.0";
	INTP_EXPECT_STREQ(said(), blk);
	use("blk", "diskstats", "system");
	INTP_EXPECT_STREQ(said(), blk);
	kernel = "4.19.0-27-amd64";
	INTP_EXPECT_STREQ(said(), "intp: blk: " BY_TICK
				  "intp: blk: can be far too high or far too "
				  "low on Linux before 5.0\n");
	kernel = "6.12.0";
	put("/sys/devices/sda/mq/0/cpu_list", "0\n");
	put("/sys/devices/sda/sda1/partition", "1\n");
	put("/sys/class/block/dm-0/dm/name", "vg-root\n");
	INTP_EXPECT(symlink("../../devices/sda",
			    in_root("/sys/class/block/sda")) == 0);
	INTP_EXPECT(symlink("../../devices/sda/sda1",
			    in_root("/sys/class/block/sda1")) == 0);
	ctx.target.disk = "sda1";
	INTP_EXPECT_STREQ(said(), "intp: blk: " BY_TICK_OF_ONE OF_A_PARTITION);
	kernel = "6.8.0-163-generic";
	INTP_EXPECT_STREQ(
		said(), "intp: blk: " BY_TICK_OF_ONE NO_UPDATES OF_A_PARTITION);
	kernel = "6.12.0";
	ctx.target.disk = "sda";
	INTP_EXPECT_STREQ(said(), tick_of_one);
	use("nets", "procfs_softirq", "system");
	INTP_EXPECT_STREQ(
		said(), "intp: nets, blk: " BY_TICK_OF_ONE SEVERAL_PARTITIONS);
	use("nets", NULL, NULL);
	static const char *const without_requests[] = {"zram0", "pmem0s",
						       "ram0"};

	for (int i = 0; i < 3; i++) {
		ctx.target.disk = without_requests[i];
		INTP_EXPECT_STREQ(
			said(),
			"intp: blk: " BY_TICK_UNSEEN SEVERAL_PARTITIONS);
	}
	ctx.target.disk = "dm-0";
	INTP_EXPECT_STREQ(said(), tick_of_one);

	/* This backend reads the first disk that is no volume when none is
	 * given. */
	put("/proc/diskstats", "%s",
	    " 252 0 dm-0 1 0 8 1 0 0 0 0 0 1 1 0 0 0 0 0 0\n"
	    " 8 0 sda 1 0 8 1 0 0 0 0 0 1 1 0 0 0 0 0 0\n"
	    " 8 16 sdb 1 0 8 1 0 0 0 0 0 1 1 0 0 0 0 0 0\n");
	use("blk", "sysfs", "system");
	INTP_EXPECT_STREQ(said(), tick_of_one);
	ctx.target.disk = "";
	INTP_EXPECT_STREQ(said(), "intp: blk: " BY_TICK
				  "intp: blk: only of sda (--disk picks "
				  "another one)\n" SEVERAL_PARTITIONS);
	use("blk", "diskstats", "system");
	INTP_EXPECT_STREQ(said(), tick);
	ctx.target.disk = "sda";
	kernel = "5.17.0";

	/* The time of the requests goes by it, too, for what has no queue of
	 * its own, such as a volume. A partition has that of its disk. */
	INTP_EXPECT_STREQ(said(), blk);
	ctx.target.disk = "sda1";
	INTP_EXPECT_STREQ(said(), blk);
	ctx.target.disk = "dm-0";
	INTP_EXPECT_STREQ(said(), volume);
	ctx.target.disk = "";
	INTP_EXPECT_STREQ(said(), blk);
	ctx.target.disk = NULL;
	use("blk", "ebpf_svctm", "system");
	INTP_EXPECT_STREQ(said(), "");

	/* Only the counters that the kernel has of a disk are of that one. */
	ctx.target.disk = "sda";
	INTP_EXPECT_STREQ(said(), "intp: blk: of all disks, --disk does not "
				  "pick one (it does with --engine=stable)\n");
	/* --force-backend goes before --engine. */
	size_t m = 0;

	while (strcmp(intp_core_metric_short_names[m], "blk") != 0)
		m++;
	ctx.sel[m].forced = ctx.sel[m].active;
	INTP_EXPECT_STREQ(said(), "intp: blk: of all disks, --disk does not "
				  "pick one\n");
	/* That one did not start, and another one took its place. */
	static const struct intp_core_backend other = {.metric = "blk",
						       .id = "sysfs"};

	ctx.sel[m].forced = &other;
	INTP_EXPECT_STREQ(said(), "intp: blk: of all disks, --disk does not "
				  "pick one (it does with --engine=stable)\n");
	ctx.sel[m].forced = NULL;
	ctx.target.disk = "zram0";
	INTP_EXPECT_STREQ(said(), "intp: blk: of all disks but zram and RAM "
				  "disks, --disk does not pick one (it does "
				  "with --engine=stable)\n");
	ctx.target.disk = "ram0";
	INTP_EXPECT_STREQ(said(), "intp: blk: of all disks but zram and RAM "
				  "disks, --disk does not pick one\n");
	ctx.target.disk = "sda";
	use("nets", NULL, NULL);
	ctx.target.n_pids = 1;
	ctx.opts.target.kind = INTP_TARGET_PID;
	INTP_EXPECT_STREQ(said(), "intp: blk: of the whole host, not only of "
				  "the target\n"
				  "intp: blk: of all disks, --disk does not "
				  "pick one (it does with --engine=stable)\n");
	ctx.target.n_pids = 0;
	ctx.opts.target.kind = INTP_TARGET_SYSTEM;
	use("nets", "procfs_softirq", "system");
	INTP_EXPECT_STREQ(said(), "intp: nets: " BY_TICK
				  "intp: blk: of all disks, --disk does not "
				  "pick one (it does with --engine=stable)\n");
	use("nets", NULL, NULL);
	ctx.target.iface = "lo";
	use("blk", "cgroup", "cgroup");
	ctx.target.disk_bw_max_bps_override = 1000;
	INTP_EXPECT_STREQ(said(), "intp: blk: of all disks, --disk does not "
				  "pick one\n");
	ctx.target.disk_bw_max_bps_override = 0;
	ctx.target.iface = NULL;
	use("blk", "of the target", NULL);
	INTP_EXPECT_STREQ(said(), "intp: blk: of all disks, --disk does not "
				  "pick one\n");
	ctx.target.disk = "";
	INTP_EXPECT_STREQ(said(), "");
	ctx.target.disk = NULL;

	/* A pmem disk has no requests for the BPF programs. */
	static const char unseen[] =
		"intp: blk: without the pmem disks, whose I/O the BPF programs "
		"do not see\n";

	put("/sys/block/sda/dev", "8:0\n");
	put("/sys/block/zram0/dev", "251:0\n");
	use("blk", "ebpf_svctm", "system");
	INTP_EXPECT_STREQ(said(), "");
	put("/sys/block/pmem1s/dev", "259:0\n");
	INTP_EXPECT_STREQ(said(), unseen);
	use("blk", "ebpf_svctm", "cgroup");
	INTP_EXPECT_STREQ(said(), unseen);
	use("blk", "diskstats", "system");
	INTP_EXPECT_STREQ(said(), blk);
	use("blk", NULL, NULL);
	use("nets", "procfs_softirq", "system");
	INTP_EXPECT_STREQ(said(), "intp: nets: " BY_TICK);
	use("nets", NULL, NULL);

	use("cpu", "ebpf_sched", "system");
	kernel = "5.15.0-173-generic";
	INTP_EXPECT_STREQ(said(), "intp: cpu: without real-time tasks, which "
				  "Linux reports from 5.16 on\n");
	use("cpu", "procfs_pid", "pid");
	INTP_EXPECT_STREQ(said(), "");
	use("cpu", "ebpf_sched", "system");
	kernel = "5.16.0";
	INTP_EXPECT_STREQ(said(), "");

	put("/sys/devices/system/cpu/nohz_full", "1-3\n");
	INTP_EXPECT_STREQ(said(), late);
	use("cpu", "cgroup", "cgroup");
	INTP_EXPECT_STREQ(said(), late);
	use("cpu", "procfs_system", "system");
	INTP_EXPECT_STREQ(said(), "");
	use("cpu", "procfs_pid", "pid");
	INTP_EXPECT_STREQ(said(), late);
	put("/sys/devices/system/cpu/nohz_full", "\n");
	INTP_EXPECT_STREQ(said(), "");
	put("/sys/devices/system/cpu/nohz_full", "  (null)\n");
	INTP_EXPECT_STREQ(said(), "");

	/* An idle CPU has a tick as well, by which its time goes. A value that
	 * the kernel does not know changes nothing. */
	static const char idle[] = "intp: cpu: " BY_TICK;
	static const struct {
		const char *kernel;
		const char *line;
		bool off;
	} v[] = {
		{"5.15.0", "quiet nohz=off", true},
		{"5.15.0", "nohz=0 quiet\n", true},
		{"5.15.0", "nohz=off nohz=2", true},
		{"5.15.0", "nohz=on nohz=n\n", true},
		{"5.15.0", "nohz=OFF", true},
		{"5.15.0", "nohz=N x", true},
		{"5.15.0", "nohz=\"off\"", true},
		{"5.15.0", "\"nohz=off\"", true},
		{"5.15.0", "nohz=off nohz=x nohz=", true},
		{"5.15.0", "nohz=0 -- nohz=on", true},
		{"5.15.0", "--x nohz=off", true},
		{"5.15.0", "x \t nohz=off\ty", true},
		{"5.15.0", "x\tnohz=off", true},
		{"5.15.0", "x\xc2\xa0nohz=off", true}, /* no-break space */
		{"5.15.0", "\"nohz=off x\" y", true},
		{"5.15.0", "nohz=off x=\"y nohz=on z\"", true},
		{"5.18.0", "nohz=off nohz=true", true},
		{"5.19.0", "nohz=False", true},
		{"5.14.0-362.8.1.el9_3.x86_64", "nohz=false", true},
		{"6.15.0", "nohz=off nohz=Enabled", true},
		{"6.16.0", "nohz=disabled", true},
		{"6.16.0", "nohz=Disabled", true},
		{"5.15.0", "nohz=off nohz=on\n", false},
		{"5.15.0", "nohz=1", false},
		{"5.15.0", "nohz=", false},
		{"5.15.0", "nohz=o", false},
		{"5.15.0", "nohz xnohz=off nohz_full=off", false},
		{"5.15.0", "", false},
		{"5.15.0", " \t\n", false},
		{"5.15.0", "nohz=off nohz=Yes", false},
		{"5.15.0", "nohz=0 nohz=\"on\"", false},
		{"5.15.0", "quiet -- nohz=off", false},
		{"5.15.0", "\"--\" nohz=off", false},
		{"5.15.0", "\"", false},
		{"5.15.0", "x=\"y nohz=off z\"", false},
		{"5.15.0", "\"x nohz=off", false},
		{"5.18.0", "nohz=false", false},
		{"5.14.0-284.11.1.el9_2.x86_64", "nohz=false", false},
		{"5.14.0-362.8.1.el9_3.x86_64", "nohz=n nohz=t", false},
		{"5.19.0", "nohz=off nohz=True", false},
		{"6.15.0", "nohz=disabled", false},
		{"6.16.0", "nohz=off nohz=enabled", false},
		{"6.16.0", "nohz=off nohz=Enabled", false},
	};

	put("/proc/cmdline", "nohz=off\n");
	use("cpu", "procfs_pid", "pid");
	INTP_EXPECT_STREQ(said(), "");
	use("cpu", "procfs_system", "system");
	for (size_t i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
		kernel = v[i].kernel;
		put("/proc/cmdline", "%s", v[i].line);
		INTP_EXPECT_STREQ(said(), v[i].off ? idle : "");
	}
	put("/proc/cmdline", "nohz=off\n");
	use("blk", "diskstats", "system");
	ctx.target.disk = "sda";
	INTP_EXPECT_STREQ(said(),
			  "intp: blk, cpu: " BY_TICK_OF_ONE SEVERAL_PARTITIONS);
	ctx.target.disk = NULL;
	use("blk", NULL, NULL);
	put("/proc/cmdline", "\n");

	/* All processes are in the root cgroup. */
	put("/sys/fs/cgroup/cgroup.controllers", "cpu io\n");
	put("/sys/fs/cgroup/x/cgroup.type", "domain\n");
	ctx.opts.target.kind = INTP_TARGET_CGROUP;
	ctx.target.cgroup_path = "/sys/fs/cgroup";
	INTP_EXPECT_STREQ(said(), "");
	ctx.target.cgroup_path = "/sys/fs/cgroup/x";
	INTP_EXPECT_STREQ(said(), "intp: cpu: of the whole host, not only of "
				  "the target\n");
	ctx.target.cgroup_path = NULL;
	ctx.opts.target.kind = INTP_TARGET_SYSTEM;
	use("cpu", NULL, NULL);
	procutil_set_root("");
	remove_tree(root);
	kernel = "6.12.0";
}

int main(void)
{
	INTP_TEST_BEGIN("core/caveats");

	INTP_EXPECT_STREQ(said(), "");
	test_kernel();
	/* The directory is gone by now, so nothing here is of this host. */
	procutil_set_root(root);
	INTP_EXPECT_STREQ(said(), "");

	/* Of the whole host, although there is a target. */
	use("nets", "of the host", "system");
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
	ctx.target.n_pids = 0;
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
	ctx.target.iface = "lo";
	ctx.target.nic_speed_bps_override = 1000;
	use("netp", "ebpf_bytes", "system");
	INTP_EXPECT_STREQ(said(), "intp: netp: of all interfaces, --iface does "
				  "not pick one (it does with "
				  "--engine=stable)\n");
	size_t n = 0;

	while (strcmp(intp_core_metric_short_names[n], "netp") != 0)
		n++;
	ctx.sel[n].forced = ctx.sel[n].active;
	INTP_EXPECT_STREQ(said(), "intp: netp: of all interfaces, --iface does "
				  "not pick one\n");
	ctx.sel[n].forced = NULL;
	ctx.target.n_pids = 1;
	ctx.opts.target.kind = INTP_TARGET_PID;
	INTP_EXPECT_STREQ(said(), "intp: netp, nets, cpu: of the whole host, "
				  "not only of the target\n"
				  "intp: netp: of all interfaces, --iface does "
				  "not pick one\n");
	ctx.target.n_pids = 0;
	ctx.opts.target.kind = INTP_TARGET_SYSTEM;
	use("netp", "ebpf_bytes", "cgroup");
	INTP_EXPECT_STREQ(said(), "intp: netp: of all interfaces, --iface does "
				  "not pick one\n"
				  "intp: netp: only of the sockets that were "
				  "made in the cgroup\n");
	use("netp", "cgroup", NULL);
	INTP_EXPECT_STREQ(said(), "intp: netp: of all interfaces, --iface does "
				  "not pick one\n"
				  "intp: netp: of all processes in the network "
				  "namespace of the target\n");
	use("netp", "ebpf_bytes", "vm");
	INTP_EXPECT_STREQ(said(), "");
	use("netp", "sysfs", "system");
	INTP_EXPECT_STREQ(said(), "");
	ctx.target.nic_speed_bps_override = 0;
	ctx.target.iface = NULL;
	use("netp", NULL, NULL);

	/* The bytes of a cgroup, as a share of what such a disk does. */
	use("blk", "cgroup", "cgroup");
	ctx.target.disk = "nvme0n1";
	INTP_EXPECT_STREQ(said(),
			  "intp: blk: 100 % is a guess, 3500 MB/s for this "
			  "kind of disk (--disk-bw-max-bps sets it)\n"
			  "intp: blk: of all disks, --disk does not pick "
			  "one\n");
	ctx.target.disk = "none";
	INTP_EXPECT_STREQ(said(), "intp: blk: 100 % is a guess, 500 MB/s "
				  "(--disk-bw-max-bps sets it)\n"
				  "intp: blk: of all disks, --disk does not "
				  "pick one\n");
	ctx.target.disk = NULL;
	ctx.target.disk_bw_max_bps_override = 1000;
	INTP_EXPECT_STREQ(said(), "");
	ctx.target.disk_bw_max_bps_override = 0;
	use("blk", NULL, NULL);

	const system_capabilities_t *cached = detect_cached();
	system_capabilities_t *caps;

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
	/* The counters of a cgroup or of a process change some loads. */
	use("llcmr", "perf_hwcache", NULL);
	INTP_EXPECT_STREQ(said(), "");
	ctx.target.n_pids = 1;
	INTP_EXPECT_STREQ(said(), "intp: llcmr: the counters can change a "
				  "network load, and then read too low\n");
	ctx.target.n_pids = 0;
	ctx.target.cgroup_path = "/sys/fs/cgroup/x";
	INTP_EXPECT_STREQ(said(), "intp: llcmr: the counters can change a "
				  "network load, and then read too low\n");
	use("llcmr", "cgroup", "cgroup");
	INTP_EXPECT_STREQ(said(), "intp: llcmr: the counters can change a "
				  "network load, and then read too low\n");
	ctx.target.cgroup_path = NULL;
	use("llcmr", NULL, NULL);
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
	procutil_set_root("");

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
