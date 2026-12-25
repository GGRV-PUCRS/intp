/* SPDX-License-Identifier: MIT */
/*
 * test_caveats.c — what intp says when it starts of the values that go by a
 * guess, and of those that are not what the metric or the target asks for.
 */

#include <sys/utsname.h>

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
#define ALL_DISKS(but) \
	"intp: blk: of all disks" but ", --disk does not pick one"
#define PICKS_DISK " (it does with --force-backend blk:diskstats)\n"
#define NO_UPDATES                                                        \
	"intp: blk: can be far too high or far too low on Linux 5.18 to " \
	"6.9 without the stable updates of mid-2024\n"

/* ---- the network -------------------------------------------------------- */

static void iface(const char *name, const char *state, const char *speed)
{
	char path[128];

	snprintf(path, sizeof(path), "/sys/class/net/%s/operstate", name);
	put(path, "%s\n", state);
	snprintf(path, sizeof(path), "/sys/class/net/%s/speed", name);
	put(path, "%s\n", speed);
	/* That of a tunnel is not Ethernet. */
	snprintf(path, sizeof(path), "/sys/class/net/%s/type", name);
	put(path, "%d\n", strncmp(name, "tun", 3) == 0 ? 65534 : 1);
}

/* One that stands for others, as the kernel links them. */
static void above(const char *name, const char *lower)
{
	char path[128];

	snprintf(path, sizeof(path), "/sys/class/net/%s/lower_%s/x", name,
		 lower);
	put(path, "\n");
}

static void card(const char *name, const char *state)
{
	char path[128];

	iface(name, state, "1000");
	snprintf(path, sizeof(path), "/sys/class/net/%s/device/vendor", name);
	put(path, "0x8086\n");
}

static void bridge(const char *name, const char *state, const char *speed)
{
	char path[128];

	iface(name, state, speed);
	snprintf(path, sizeof(path), "/sys/class/net/%s/brif/x", name);
	put(path, "\n");
}

/* What the kernel shows in each network namespace, and what only in that of the
 * host. */
static void netns(bool first)
{
	empty_dir(root);
	put("/proc/sys/net/core/somaxconn", "4096\n");
	if (first)
		put("/proc/sys/net/core/netdev_budget", "300\n");
}

/* The default route, and at most a second one that is used less. */
static void route(const char *name, const char *next)
{
	char more[128] = "";

	if (next)
		snprintf(more, sizeof(more),
			 "%s\t00000000\t0101A8C0\t0003\t0\t0\t600\t00000000\t"
			 "0\t0\t0\n",
			 next);
	put("/proc/net/route",
	    "Iface\tDestination\tGateway\tFlags\tRefCnt\tUse\tMetric\tMask\n%s"
	    "%s\t00000000\t0101A8C0\t0003\t0\t0\t100\t00000000\t0\t0\t0\n",
	    more, name);
}

#define ZEROS " 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n"

/* What the reader's own network namespace has: lo, one with traffic, and at
 * most another one. */
static void netdev(const char *name, const char *name2, int bytes2)
{
	char more[128] = "";

	if (name2)
		snprintf(more, sizeof(more), "%6s: %d" ZEROS, name2, bytes2);
	put("/proc/net/dev",
	    "Inter-|   Receive    |  Transmit\n face |bytes    packets\n"
	    "    lo: 5" ZEROS "%6s: 5" ZEROS "%s",
	    name, more);
}

#define NETP		  "intp: netp: "
#define SEVERAL_IFACES	  NETP "what passes through several interfaces"
#define TRAFFIC_OF(iface) SEVERAL_IFACES ", as the traffic of " iface " does,"
#define SEEN_BY(iface)	  TRAFFIC_OF(iface) " counts for each of them"
#define BPF_SEES(iface)	  TRAFFIC_OF(iface) " can count for each of them"
#define PROCFS		  "--force-backend netp:procfs "
#define ONLY(options)	  " (" options " counts only that one)\n"
#define ANY_ONE(option)	  " (" option "--iface picks one)\n"
#define GUESS(what) \
	NETP "100 % is a guess, " what " (--nic-speed-bps sets it)\n"
#define NO_CARD(iface) GUESS("the speed of " iface ", which is no network card")
#define ELSEWHERE(iface) \
	GUESS("the speed of " iface " in another network namespace")
#define OF_NETNS NETP "only of the network namespace of intp, not of the host\n"

/* What netp is of goes by the interfaces that intp sees. */
static void test_network(void)
{
	netns(true);
	ctx.target.nic_speed_bps_override = 1000;
	use("netp", "procfs", "system");
	iface("lo", "unknown", "");
	put("/sys/class/net/bonding_masters", "\n");
	INTP_EXPECT_STREQ(said(), "");
	card("eth0", "up");
	card("eth1", "up");
	iface("veth1", "down", "-1");
	INTP_EXPECT_STREQ(said(), "");
	/* What goes there goes nowhere else. */
	iface("dummy0", "unknown", "");
	INTP_EXPECT_STREQ(said(), "");
	iface("veth1", "up", "10000");
	INTP_EXPECT_STREQ(said(), SEEN_BY("veth1") ANY_ONE(""));
	iface("veth1", "down", "-1");

	/* A packet of a container is seen there and at the network card. The
	 * first container can start after intp. */
	bridge("docker0", "down", "-1");
	INTP_EXPECT_STREQ(said(), SEEN_BY("docker0") ANY_ONE(""));
	route("eth1", NULL);
	INTP_EXPECT_STREQ(said(), SEEN_BY("docker0") ONLY("--iface eth1"));
	card("eth1", "down");
	put("/proc/net/route", "\n");
	INTP_EXPECT_STREQ(said(), SEEN_BY("docker0") ONLY("--iface eth0"));
	use("netp", "sysfs", "system");
	INTP_EXPECT_STREQ(said(), SEEN_BY("docker0") ONLY("--iface eth0"));
	ctx.target.iface = "eth0";
	INTP_EXPECT_STREQ(said(), "");
	ctx.target.iface = NULL;
	use("netp", "ebpf_bytes", "system");
	INTP_EXPECT_STREQ(said(),
			  BPF_SEES("docker0") ONLY(PROCFS "--iface eth0"));
	card("eth1", "up");
	INTP_EXPECT_STREQ(said(), BPF_SEES("docker0") ANY_ONE(PROCFS));

	/* A modem can be all there is. */
	netns(true);
	card("eth0", "down");
	iface("tun0", "unknown", "10000");
	use("netp", "procfs", "system");
	route("tun0", NULL);
	INTP_EXPECT_STREQ(said(), "");

	/* The packets of a VPN take the next default route. */
	netns(true);
	card("eth0", "up");
	card("eth1", "up");
	iface("tun0", "unknown", "10000");
	use("netp", "procfs", "system");
	route("tun0", NULL);
	INTP_EXPECT_STREQ(said(), SEEN_BY("tun0") ANY_ONE(""));
	route("tun0", "eth1");
	INTP_EXPECT_STREQ(said(), SEEN_BY("tun0") ONLY("--iface eth1"));

	/* A bridge does not count what it passes on between its ports, and it
	 * has the speed of the fastest one. */
	card("eth0", "down");
	bridge("br0", "up", "1000");
	above("br0", "eth0");
	above("br0", "eth1");
	route("br0", NULL);
	INTP_EXPECT_STREQ(said(), SEEN_BY("br0") ONLY("--iface eth1"));
	iface("eth0", "down", "-1");
	ctx.target.nic_speed_bps_override = 0;
	ctx.target.iface = "br0";
	INTP_EXPECT_STREQ(said(), "");
	above("br0", "veth1");
	iface("br0", "up", "10000");
	INTP_EXPECT_STREQ(said(), NO_CARD("br0"));
	ctx.target.iface = "eth1";
	INTP_EXPECT_STREQ(said(), "");
	ctx.target.iface = "tun0";
	INTP_EXPECT_STREQ(said(), NO_CARD("tun0"));
	iface("lo", "unknown", "");
	ctx.target.iface = "lo";
	INTP_EXPECT_STREQ(said(),
			  GUESS("1 Gbit/s: the speed of lo is not known"));

	/* Several cards make one link. Another one has nothing to do with it. */
	netns(true);
	card("eno1", "up");
	card("eth0", "up");
	card("eth1", "up");
	above("bond0", "eth0");
	above("bond0", "eth1");
	iface("bond0", "up", "2000");
	ctx.target.iface = NULL;
	ctx.target.nic_speed_bps_override = 1000;
	route("bond0", NULL);
	INTP_EXPECT_STREQ(said(), SEEN_BY("bond0") ONLY("--iface bond0"));
	above("bond0.5", "bond0");
	iface("bond0.5", "up", "2000");
	route("bond0.5", NULL);
	INTP_EXPECT_STREQ(said(), SEEN_BY("bond0.5") ONLY("--iface bond0"));
	ctx.target.nic_speed_bps_override = 0;
	ctx.target.iface = "bond0.5";
	INTP_EXPECT_STREQ(said(), "");
	ctx.target.iface = NULL;
	ctx.target.nic_speed_bps_override = 1000;

	/* By the sockets of the cgroup it counts once. */
	ctx.opts.target.kind = INTP_TARGET_CGROUP;
	ctx.target.cgroup_path = "/sys/fs/cgroup/x";
	put("/sys/fs/cgroup/cgroup.controllers", "cpu io\n");
	put("/sys/fs/cgroup/x/cgroup.type", "domain\n");
	use("netp", "ebpf_bytes", "cgroup");
	INTP_EXPECT_STREQ(said(), NETP "only of the sockets that were made in "
				       "the cgroup\n");
	use("netp", "procfs", "system");
	INTP_EXPECT_STREQ(said(), NETP
			  "of the whole host, not only of the target\n" SEEN_BY(
				  "bond0.5") ONLY("--iface bond0"));
	ctx.target.cgroup_path = "/sys/fs/cgroup";
	INTP_EXPECT_STREQ(said(),
			  "intp: the target is the root of all "
			  "cgroups, so the whole host\n" SEEN_BY("bond0.5")
				  ONLY("--iface bond0"));
	use("netp", NULL, NULL);
	ctx.target.exact = 1;
	INTP_EXPECT_STREQ(said(), "intp: the target is the root of all "
				  "cgroups, so the whole host, but for what "
				  "--exact leaves out\n");
	ctx.target.exact = 0;
	ctx.opts.target.kind = INTP_TARGET_VM;
	use("netp", "tap", "vm");
	INTP_EXPECT_STREQ(said(), "intp: the target is the root of all "
				  "cgroups, so the whole host, but for netp\n");
	ctx.target.cgroup_path = NULL;
	ctx.opts.target.kind = INTP_TARGET_SYSTEM;

	/* What stands for a card and its spare has a device, too. */
	netns(true);
	card("eth0", "up");
	card("eth1", "up");
	above("eth0", "eth1");
	route("eth0", NULL);
	use("netp", "procfs", "system");
	INTP_EXPECT_STREQ(said(), SEEN_BY("eth0") ONLY("--iface eth0"));

	/* Offline, with containers that talk to each other. */
	netns(true);
	card("eth0", "down");
	bridge("docker0", "up", "10000");
	INTP_EXPECT_STREQ(said(), SEEN_BY("docker0") ANY_ONE(""));

	/* A container can have a macvlan of the card, which leaves nothing in
	 * the network namespace of intp. BPF programs see it all the same. */
	netns(true);
	card("eth0", "up");
	INTP_EXPECT_STREQ(said(), "");
	use("netp", "ebpf_bytes", "system");
	INTP_EXPECT_STREQ(said(),
			  BPF_SEES("a container") ONLY(PROCFS "--iface eth0"));

	/* A container with a network of its own has only one end of a veth
	 * pair, whose speed says nothing. */
	netns(false);
	iface("eth0", "up", "10000");
	iface("lo", "unknown", "");
	use("netp", "procfs", "system");
	INTP_EXPECT_STREQ(said(), OF_NETNS);
	route("eth0", NULL);
	INTP_EXPECT_STREQ(said(), OF_NETNS);
	ctx.opts.target.kind = INTP_TARGET_CGROUP;
	ctx.target.cgroup_path = "/sys/fs/cgroup/x";
	INTP_EXPECT_STREQ(said(), NETP "of the whole network namespace of "
				       "intp, not only of the target\n");
	ctx.target.cgroup_path = NULL;
	ctx.opts.target.kind = INTP_TARGET_SYSTEM;
	use("netp", NULL, NULL);
	use("nets", "procfs_throughput", "system");
	INTP_EXPECT_STREQ(said(), "intp: nets: only of the network namespace "
				  "of intp, not of the host\n"
				  "intp: nets: a guess by the number of "
				  "packets, 1 us for each\n");
	use("nets", NULL, NULL);
	/* From there, --iface cannot pick the card. */
	use("netp", "ebpf_bytes", "system");
	INTP_EXPECT_STREQ(said(), BPF_SEES("a container") "\n");
	ctx.target.nic_speed_bps_override = 0;
	ctx.target.iface = "eth0";
	use("netp", "sysfs", "system");
	INTP_EXPECT_STREQ(said(), NO_CARD("eth0") OF_NETNS);
	ctx.target.iface = NULL;
	ctx.target.nic_speed_bps_override = 1000;
	/* For the root cgroup it is that of less than the target. */
	ctx.opts.target.kind = INTP_TARGET_CGROUP;
	ctx.target.cgroup_path = "/sys/fs/cgroup";
	put("/sys/fs/cgroup/cgroup.controllers", "cpu io\n");
	use("netp", "procfs", "system");
	INTP_EXPECT_STREQ(said(), "intp: the target is the root of all "
				  "cgroups, so the whole host\n" OF_NETNS);
	ctx.target.cgroup_path = NULL;
	ctx.opts.target.kind = INTP_TARGET_SYSTEM;
	/* Each of its networks has traffic of its own, also when that comes by
	 * a network card. */
	iface("eth1", "up", "10000");
	card("net1", "up");
	INTP_EXPECT_STREQ(said(), OF_NETNS);
	/* It can have containers itself, */
	netns(false);
	iface("eth0", "up", "10000");
	bridge("docker0", "up", "10000");
	above("docker0", "veth1");
	iface("veth1", "up", "10000");
	put("/sys/class/net/veth1/brport/bridge/x", "\n");
	INTP_EXPECT_STREQ(said(),
			  OF_NETNS SEEN_BY("docker0") ONLY("--iface eth0"));
	/* a VLAN, */
	iface("eth1", "up", "10000");
	above("eth1.5", "eth1");
	iface("eth1.5", "up", "10000");
	INTP_EXPECT_STREQ(said(), OF_NETNS SEEN_BY("docker0") ANY_ONE(""));
	route("eth1.5", NULL);
	INTP_EXPECT_STREQ(said(),
			  OF_NETNS SEEN_BY("docker0") ONLY("--iface eth1"));
	/* or a VPN. */
	netns(false);
	iface("eth0", "up", "10000");
	iface("tun0", "unknown", "10000");
	route("tun0", "eth0");
	INTP_EXPECT_STREQ(said(),
			  OF_NETNS SEEN_BY("tun0") ONLY("--iface eth0"));

	/* After nsenter -n, /sys has the interfaces of another namespace. */
	netns(false);
	ctx.target.nic_speed_bps_override = 0;
	ctx.target.iface = "eth0";
	card("eth0", "up");
	iface("lo", "unknown", "");
	netdev("eth0", NULL, 0);
	INTP_EXPECT_STREQ(said(), OF_NETNS);
	/* They can have the same names: that of lo is 1, and it has no
	 * address, in each of them. */
	put("/sys/class/net/lo/ifindex", "1\n");
	put("/sys/class/net/lo/address", "00:00:00:00:00:00\n");
	INTP_EXPECT_STREQ(said(), OF_NETNS);
	put("/sys/class/net/lo/address", "00:00:00:00:00:01\n");
	INTP_EXPECT_STREQ(said(), ELSEWHERE("eth0") OF_NETNS);
	put("/sys/class/net/lo/address", "00:00:00:00:00:00\n");
	put("/sys/class/net/lo/ifindex", "2\n");
	INTP_EXPECT_STREQ(said(), ELSEWHERE("eth0") OF_NETNS);
	put("/sys/class/net/lo/ifindex", "1\n");
	iface("docker0", "up", "10000");
	INTP_EXPECT_STREQ(said(), ELSEWHERE("eth0") OF_NETNS);
	netdev("eth0", "tap0", 0);
	ctx.target.iface = "tap0";
	INTP_EXPECT_STREQ(said(),
			  GUESS("1 Gbit/s: the speed of tap0 is not known")
				  OF_NETNS);
	ctx.target.iface = NULL;
	ctx.target.nic_speed_bps_override = 1000;
	INTP_EXPECT_STREQ(said(), OF_NETNS);
	netdev("eth0", "br0", 7);
	INTP_EXPECT_STREQ(said(), OF_NETNS SEVERAL_IFACES
			  " counts for each of them" ANY_ONE(""));
	ctx.target.nic_speed_bps_override = 0;
	use("netp", NULL, NULL);
	empty_dir(root);
}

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
	INTP_EXPECT_STREQ(said(), ALL_DISKS("") PICKS_DISK);
	ctx.target.disk = "zram0";
	INTP_EXPECT_STREQ(said(),
			  ALL_DISKS(" but zram and RAM disks") PICKS_DISK);
	ctx.target.disk = "ram0";
	INTP_EXPECT_STREQ(said(), ALL_DISKS(" but zram and RAM disks") "\n");
	ctx.target.disk = "sda";
	use("nets", NULL, NULL);
	ctx.target.n_pids = 1;
	ctx.opts.target.kind = INTP_TARGET_PID;
	INTP_EXPECT_STREQ(said(), "intp: blk: of the whole host, not only of "
				  "the target\n" ALL_DISKS("") PICKS_DISK);
	ctx.target.n_pids = 0;
	ctx.opts.target.kind = INTP_TARGET_SYSTEM;
	use("nets", "procfs_softirq", "system");
	INTP_EXPECT_STREQ(said(),
			  "intp: nets: " BY_TICK ALL_DISKS("") PICKS_DISK);
	use("nets", NULL, NULL);
	ctx.target.iface = "lo";
	use("blk", "cgroup", "cgroup");
	ctx.target.disk_bw_max_bps_override = 1000;
	INTP_EXPECT_STREQ(said(), ALL_DISKS("") "\n");
	ctx.target.disk_bw_max_bps_override = 0;
	ctx.target.iface = NULL;
	use("blk", "of the target", NULL);
	INTP_EXPECT_STREQ(said(), ALL_DISKS("") "\n");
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
	INTP_EXPECT_STREQ(said(), "intp: the target is the root of all "
				  "cgroups, so the whole host\n");
	ctx.target.cgroup_path = "/sys/fs/cgroup/x";
	INTP_EXPECT_STREQ(said(), "intp: cpu: of the whole host, not only of "
				  "the target\n");
	ctx.target.cgroup_path = NULL;
	ctx.opts.target.kind = INTP_TARGET_SYSTEM;
	use("cpu", NULL, NULL);
	kernel = "6.12.0";
}

int main(void)
{
	INTP_TEST_BEGIN("core/caveats");

	INTP_EXPECT_STREQ(said(), "");
	INTP_EXPECT(mkdtemp(root) != NULL);
	procutil_set_root(root);
	test_network();
	test_kernel();
	/* The directory is gone from now on, so nothing here is of this
	 * host. */
	remove_tree(root);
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
	use("netp", "ebpf_bytes", "system");
	INTP_EXPECT_STREQ(said(), "intp: netp: of all interfaces, --iface does "
				  "not pick one (it does with --force-backend "
				  "netp:procfs)\n");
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
	INTP_EXPECT_STREQ(said(), BPF_SEES("a container") ANY_ONE(PROCFS));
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
