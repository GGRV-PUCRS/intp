/* SPDX-License-Identifier: MIT */
/*
 * test_proc_counters.c — the backends that take the difference of a counter
 * of /proc or /sys: what they do when it cannot be read, when it did not
 * move, and when it started over. A sample without a value is right then,
 * and a 0 is not.
 */

#include <sys/syscall.h>

#include <errno.h>
#include <math.h>
#include <net/if.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../../src/core/core.h"
#include "../../src/core/detect.h"
#include "../../src/plugins/portable-metrics/portable.h"
#include "fake_files.h"
#include "intp_test.h"

/* The clocks of the processes of the test. All of them stand at 0 but one,
 * which has the second of these two. */
#define FAKE_CLOCK 1000000
static struct {
	pid_t pid;
	long ns;   /* what its clock shows, ... */
	long step; /* ... and how far it goes on whenever it is read */
	pid_t ended;
} process;

/* When this is not 0, it is the time of CLOCK_MONOTONIC, in seconds. */
static int fake_now;

int clock_getcpuclockid(pid_t pid, clockid_t *clock)
{
	*clock = FAKE_CLOCK + (pid == process.pid);
	return pid == process.ended ? ESRCH : 0;
}

int clock_gettime(clockid_t clock, struct timespec *now)
{
	now->tv_sec = 0;
	now->tv_nsec = 0;
	if (clock == CLOCK_MONOTONIC && fake_now)
		now->tv_sec = fake_now;
	else if (clock < FAKE_CLOCK)
		return (int)syscall(SYS_clock_gettime, clock, now);
	if (clock > FAKE_CLOCK) {
		now->tv_nsec = process.ns;
		process.ns += process.step;
	}
	return 0;
}

static void put_cpus(const char *online)
{
	put("/sys/devices/system/cpu/online", "%s\n", online);
}

/* ---- cpu ---------------------------------------------------------------- */

/* user nice system idle iowait irq softirq steal guest guest_nice */
static void put_stat(int idle, int iowait)
{
	put("/proc/stat", "cpu  7 7 7 %d %d 7 7 7 0 0\ncpu0 0 0 0 0\n", idle,
	    iowait);
}

static void put_pid(int pid, int utime, int stime)
{
	char p[64];

	snprintf(p, sizeof(p), "/proc/%d/stat", pid);
	put(p, "%d (a b) S 1 1 1 0 -1 0 1 2 3 4 %d %d 0 0\n", pid, utime,
	    stime);
}

/* What was not idle of the time that has passed: the kernel measures the idle
 * time, and the other fields do not add up to the rest. */
static void test_cpu_system(void)
{
	const struct intp_core_backend *b = backend("cpu", "procfs_system");

	put_cpus("0-3"); /* they have 400 ticks in a second */
	put_stat(5000, 0);
	INTP_EXPECT_EQ(b->init(), 0);
	put_stat(5300, 0);
	EXPECT_SAMPLE(b, 1, 25);
	put_stat(5400, 100);
	EXPECT_SAMPLE(b, 1, 50);
	EXPECT_SAMPLE(b, 1, 100);

	/* The file cannot be read: the next value covers that time too. */
	take("/proc/stat");
	EXPECT_SAMPLE(b, 1, UNREAD);
	put_stat(5800, 300);
	EXPECT_SAMPLE(b, 2, 25);

	/* It started over. */
	put_stat(10, 0);
	EXPECT_SAMPLE(b, 1, REBASED);
	put_stat(110, 0);
	EXPECT_SAMPLE(b, 1, 75);

	/* Two CPUs went away, at an unknown time. */
	put_cpus("0-1");
	put_stat(210, 0);
	EXPECT_SAMPLE(b, 1, REBASED);
	put_stat(310, 0);
	EXPECT_SAMPLE(b, 1, 50);

	/* A steady load shows in every sample, also a small one: 1 of 20
	 * ticks. */
	for (int i = 1; i <= 4; i++) {
		put_stat(310 + 19 * i, 0);
		EXPECT_SAMPLE(b, 0.1, 5);
	}

	/* Both fields are cut to whole ticks, of which there are two in 10 ms.
	 * What an idle host lacks shows once, and not again when it comes and
	 * goes. */
	put_stat(387, 0);
	EXPECT_SAMPLE(b, 0.01, 50);
	put_stat(390, 0);
	EXPECT_SAMPLE(b, 0.01, 0);
	put_stat(391, 0);
	EXPECT_SAMPLE(b, 0.01, 0);
	put_stat(391, 3);
	EXPECT_SAMPLE(b, 0.01, 0);
	put_stat(391, 4);
	EXPECT_SAMPLE(b, 0.01, 0);
	put_stat(391, 6);
	EXPECT_SAMPLE(b, 0.01, 0);

	/* One tick back, when time goes over from idle to iowait. */
	put_stat(389, 7);
	EXPECT_SAMPLE(b, 0.01, 100);
	put_stat(389, 9);
	EXPECT_SAMPLE(b, 0.01, 50);

	/* What was idle for longer than the time that has passed does not make
	 * the next samples 0 too: two ticks and one of each CPU at most, of
	 * 200. */
	put_stat(1313, 9);
	EXPECT_SAMPLE(b, 0.01, 0);
	EXPECT_SAMPLE(b, 1, 98);

	/* The clock tick can bring the time of both up to date at once. */
	put_stat(1315, 9);
	EXPECT_SAMPLE(b, 0.01, 0);
	put_stat(1319, 9);
	EXPECT_SAMPLE(b, 0.01, 0);
	EXPECT_SAMPLE(b, 0.01, 0);
	put_stat(1323, 9);
	EXPECT_SAMPLE(b, 0.01, 0);
	EXPECT_SAMPLE(b, 0.01, 0);

	/* Nor does the idle time add up to a load when it goes back. */
	put_stat(1423, 9);
	EXPECT_SAMPLE(b, 0.5, 0);
	for (int idle = 1421; idle > 1411; idle -= 2) {
		put_stat(idle, 9);
		EXPECT_SAMPLE(b, 0.01, 100);
	}
	put_stat(1613, 9);
	EXPECT_SAMPLE(b, 1, 2);
	put_stat(1323, 9);
	EXPECT_SAMPLE(b, 1, REBASED);

	/* One of them went away and is back. The kernel makes this directory
	 * of it anew, and it was not idle meanwhile. */
	char old[256];

	put("/sys/devices/system/cpu/cpu1/topology/core_id", "1\n");
	EXPECT_SAMPLE(b, 1, REBASED);
	put_stat(1423, 9);
	EXPECT_SAMPLE(b, 1, 50);
	snprintf(old, sizeof(old), "%s",
		 in_root("/sys/devices/system/cpu/cpu1/topology"));
	INTP_EXPECT_EQ(rename(old, in_root("/sys/devices/system/cpu/old")), 0);
	put("/sys/devices/system/cpu/cpu1/topology/core_id", "1\n");
	put_stat(1523, 9);
	EXPECT_SAMPLE(b, 1, REBASED);
	put_stat(1623, 9);
	EXPECT_SAMPLE(b, 1, 50);
	b->cleanup();
	remove_tree(in_root("/sys/devices/system/cpu/cpu1"));
	remove_tree(in_root("/sys/devices/system/cpu/old"));
	take("/sys/devices/system/cpu/online");
}

/* The kernel makes the cpu.stat of the root cgroup from the fields of
 * /proc/stat that do not add up to the time. */
static void test_cpu_root(void)
{
	const struct intp_core_backend *cgroup = backend("cpu", "cgroup");
	const struct intp_core_backend *b = backend("cpu", "procfs_system");

	put_stat(5000, 0);
	put("/sys/fs/cgroup/cgroup.controllers", "cpu io\n");
	put("/sys/fs/cgroup/cpu.stat", "usage_usec 0\n");
	target.cgroup_path = "/sys/fs/cgroup";
	intp_core_target_set(&target);
	INTP_EXPECT(cgroup->probe() != 0);
	INTP_EXPECT_EQ(b->probe(), 0);

	/* That of a namespace, and any other. */
	put("/sys/fs/cgroup/cgroup.type", "domain\n");
	INTP_EXPECT_EQ(cgroup->probe(), 0);
	INTP_EXPECT(b->probe() != 0);

	/* That of cgroup v1. */
	take("/sys/fs/cgroup/cgroup.type");
	take("/sys/fs/cgroup/cgroup.controllers");
	take("/sys/fs/cgroup/cpu.stat");
	put("/sys/fs/cgroup/cpuacct.usage", "0\n");
	INTP_EXPECT_EQ(cgroup->probe(), 0);
	INTP_EXPECT(b->probe() != 0);
	take("/sys/fs/cgroup/cpuacct.usage");
	target.cgroup_path = NULL;
	intp_core_target_set(&target);
}

/* The CPU time of a cgroup is in microseconds. */
static void test_cpu_cgroup(void)
{
	static const char stat[] = "/sys/fs/cgroup/x/cpu.stat";
	const struct intp_core_backend *b = backend("cpu", "cgroup");

	put_cpus("0-1");
	put(stat, "usage_usec 0\n");
	target.cgroup_path = "/sys/fs/cgroup/x";
	intp_core_target_set(&target);
	INTP_EXPECT_EQ(b->init(), 0);
	put(stat, "usage_usec 500000\n");
	EXPECT_SAMPLE(b, 1, 25);

	/* More than there is in a short sample is of the next one, ... */
	put(stat, "usage_usec 526000\n");
	EXPECT_SAMPLE(b, 0.01, 100);
	put(stat, "usage_usec 530000\n");
	EXPECT_SAMPLE(b, 0.01, 50);

	/* ... up to a clock tick of each CPU, ... */
	put(stat, "usage_usec 1530000\n");
	EXPECT_SAMPLE(b, 0.01, 100);
	EXPECT_SAMPLE(b, 0.1, 10);
	EXPECT_SAMPLE(b, 0.1, 0);

	/* ... but not after a change of the CPUs, ... */
	put(stat, "usage_usec 2530000\n");
	EXPECT_SAMPLE(b, 0.01, 100);
	put_cpus("0");
	EXPECT_SAMPLE(b, 0.1, REBASED);
	EXPECT_SAMPLE(b, 0.1, 0);

	/* ... or when it is opened again. */
	put(stat, "usage_usec 3530000\n");
	EXPECT_SAMPLE(b, 0.01, 100);
	b->cleanup();
	INTP_EXPECT_EQ(b->init(), 0);
	EXPECT_SAMPLE(b, 0.1, 0);
	put(stat, "usage_usec 0\n");
	EXPECT_SAMPLE(b, 0.1, REBASED);
	EXPECT_SAMPLE(b, 0, 0);
	b->cleanup();
	take(stat);
	EXPECT_SAMPLE(b, 1, UNREAD);
	target.cgroup_path = NULL;
	intp_core_target_set(&target);
	take("/sys/devices/system/cpu/online");
}

static const char *proc_dir(int pid)
{
	static char p[32];

	snprintf(p, sizeof(p), "/proc/%d", pid);
	return p;
}

/* Above the limit of the kernel, so that no process of the host has them. */
#define PID_A 2147480100
#define PID_B 2147480200

static void test_cpu_pid(void)
{
	const struct intp_core_backend *b = backend("cpu", "procfs_pid");

	put_cpus("3"); /* it has 100 ticks in a second */
	target.n_pids = 2;
	target.pids[0] = PID_A;
	target.pids[1] = PID_B;
	intp_core_target_set(&target);
	put_pid(PID_A, 50, 50);
	put_pid(PID_B, 500, 500);
	INTP_EXPECT_EQ(b->init(), 0);
	put_pid(PID_A, 55, 55);
	put_pid(PID_B, 510, 510);
	EXPECT_SAMPLE(b, 1, 30);
	put_pid(PID_A, 60, 60);
	EXPECT_SAMPLE(b, 1, 10);

	/* One of them cannot be read. The one before it is not forgotten. */
	put_pid(PID_A, 65, 65);
	block("/proc/2147480200/stat");
	EXPECT_SAMPLE(b, 1, UNREAD);
	put_pid(PID_B, 520, 520);
	EXPECT_SAMPLE(b, 2, 15);

	/* The kernel brings its times up to date at a tick: more than the time
	 * that has passed is of the next samples. */
	put_pid(PID_B, 520, 523);
	EXPECT_SAMPLE(b, 0.01, 100);
	EXPECT_SAMPLE(b, 0.01, 100);
	put_pid(PID_B, 520, 524);
	EXPECT_SAMPLE(b, 0.02, 100);
	EXPECT_SAMPLE(b, 0.01, 0);

	/* But no more than two of its ticks, and one for each CPU. */
	put_pid(PID_B, 520, 624);
	EXPECT_SAMPLE(b, 0.01, 100);
	EXPECT_SAMPLE(b, 1, 3);

	/* There is another CPU, since an unknown time. */
	put_cpus("2-3");
	put_pid(PID_A, 75, 75);
	EXPECT_SAMPLE(b, 1, REBASED);
	put_pid(PID_A, 85, 85);
	EXPECT_SAMPLE(b, 1, 10);
	put_cpus("3");
	EXPECT_SAMPLE(b, 1, REBASED);

	/* One of them ended, and what it did last is not known. */
	put_pid(PID_A, 90, 90);
	take("/proc/2147480200/stat");
	EXPECT_SAMPLE(b, 1, REBASED);
	put_pid(PID_A, 95, 95);
	EXPECT_SAMPLE(b, 1, 10);
	take("/proc/2147480100/stat");
	EXPECT_SAMPLE(b, 1, REBASED);
	EXPECT_SAMPLE(b, 1, 0);
	b->cleanup();

	/* Or before intp started. */
	INTP_EXPECT_EQ(b->init(), 0);
	EXPECT_SAMPLE(b, 1, 0);
	b->cleanup();

	/* Without the count of one of them there is no baseline. */
	put_pid(PID_A, 0, 0);
	put_pid(PID_B, 0, 0);
	block("/proc/2147480200/stat");
	INTP_EXPECT(b->init() != 0);

	/* /proc hides one that is there, such as this one, from now on. */
	target.pids[1] = getpid();
	intp_core_target_set(&target);
	put_pid(getpid(), 10, 10);
	INTP_EXPECT_EQ(b->init(), 0);
	remove_tree(in_root(proc_dir(getpid())));
	put_pid(PID_A, 5, 5);
	EXPECT_SAMPLE(b, 1, UNREAD);
	b->cleanup();
	target.n_pids = 0;
	intp_core_target_set(&target);
	take("/sys/devices/system/cpu/online");
}

/* What a cgroup may use is not in its directory when the limits are those of
 * cgroup v1 next to it. */
static void test_cpu_capacity(void)
{
	static const char dir[] = "/sys/fs/cgroup/x";
	static const struct {
		const char *of_intp;
		bool in_v2;
	} v[] = {
		{"0::/cpu\n", true},
		{"1:name=systemd:/a:cpu:/b\n5:devices:/\n0::/\n", true},
		{"4:cpu,cpuacct:/a\n0::/a\n", false},
		{"2:cpuset:/\n0::/a\n", false},
	};

	put("/sys/fs/cgroup/x/cpu.max", "50000 100000\n");
	put("/sys/devices/system/cpu/online", "0-3\n");
	INTP_EXPECT(procutil_cgroup_cpu_capacity(in_root(dir)) == 0.5);
	for (size_t i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
		put("/proc/self/cgroup", "%s", v[i].of_intp);

		double cpus = procutil_cgroup_cpu_capacity(in_root(dir));

		INTP_EXPECT(v[i].in_v2 ? cpus == 0.5 : cpus < 0);
	}
	take("/proc/self/cgroup");
	put("/sys/fs/cgroup/x/cpu.max", "max 100000\n");
	INTP_EXPECT(procutil_cgroup_cpu_capacity(in_root(dir)) == 4);
	take("/sys/fs/cgroup/x/cpu.max");
	take("/sys/devices/system/cpu/online");
}

/* ---- nets --------------------------------------------------------------- */

static void put_softirqs(unsigned int net_tx, unsigned int net_rx, int timer)
{
	put("/proc/softirqs",
	    "                    CPU0       CPU1\n"
	    "          HI:          0          0\n"
	    "       TIMER:          0 %10d\n"
	    "      NET_TX: %10u          0\n"
	    "      NET_RX: %10u          0\n",
	    timer, net_tx, net_rx);
}

static void put_softirq_time(int softirq)
{
	put("/proc/stat", "cpu  1 2 3 4 5 6 %d 8 0 0\n", softirq);
}

static void test_nets_softirq(void)
{
	const struct intp_core_backend *b = backend("nets", "procfs_softirq");

	put_softirqs(100, 100, 1000);
	put_softirq_time(100);
	INTP_EXPECT_EQ(b->init(), 0);

	/* Half of the softirqs, and a tenth of the time of one CPU. */
	put_softirqs(110, 140, 1050);
	put_softirq_time(110);
	EXPECT_SAMPLE(b, 1, 5);

	/* No file: the next value covers that time too. */
	put_softirqs(200, 200, 1050);
	put_softirq_time(120);
	take("/proc/softirqs");
	EXPECT_SAMPLE(b, 1, UNREAD);
	put_softirqs(120, 230, 1150);
	EXPECT_SAMPLE(b, 2, 2.5);
	take("/proc/stat");
	EXPECT_SAMPLE(b, 1, UNREAD);

	/* A count that passes 32 bits. */
	put_softirqs(4294967290u, 230, 1150);
	put_softirq_time(120);
	EXPECT_SAMPLE(b, 1, 0);
	put_softirqs(4, 230, 1160);
	put_softirq_time(130);
	EXPECT_SAMPLE(b, 1, REBASED);
	put_softirqs(14, 230, 1160);
	put_softirq_time(140);
	EXPECT_SAMPLE(b, 1, 10);

	/* All CPUs together can be at it for longer than the time. */
	put_softirqs(24, 230, 1160);
	put_softirq_time(340);
	EXPECT_SAMPLE(b, 1, 99);
	b->cleanup();
}

/* Packets of three interfaces: a negative count leaves one out. */
static void put_netdev(int lo, int docker0, int intp0, int intp1)
{
	const int packets[] = {lo, docker0, intp0, intp1};
	const char *const name[] = {"lo", "docker0", "intp0", "intp1"};
	char line[4][96];

	for (int i = 0; i < 4; i++) {
		line[i][0] = '\0';
		if (packets[i] >= 0)
			snprintf(line[i], sizeof(line[i]),
				 "%s: 9 %d 0 0 0 0 0 0 9 1000 0 0 0 0 0 0\n",
				 name[i], packets[i]);
	}
	put("/proc/net/dev", "Inter-|\n face |\n%s%s%s%s", line[0], line[1],
	    line[2], line[3]);
}

static void test_nets_packets(void)
{
	const struct intp_core_backend *b =
		backend("nets", "procfs_throughput");

	/* 10000 packets in a second are 1 %. */
	put_netdev(0, 0, 500000, 1000000);
	INTP_EXPECT_EQ(b->init(), 0);
	put_netdev(10000, 77, 510000, 1010000);
	EXPECT_SAMPLE(b, 1, 3);

	take("/proc/net/dev");
	EXPECT_SAMPLE(b, 1, UNREAD);
	put_netdev(10000, 77, 530000, 1010000);
	EXPECT_SAMPLE(b, 2, 1);

	/* One goes away, and comes with what it counted elsewhere. */
	put_netdev(10000, 77, 540000, -1);
	EXPECT_SAMPLE(b, 1, 1);
	put_netdev(10000, 77, 550000, 7000000);
	EXPECT_SAMPLE(b, 1, 1);
	put_netdev(10000, 77, 550000, 7020000);
	EXPECT_SAMPLE(b, 1, 2);

	/* All that is left started over. */
	put_netdev(-1, 77, 5, -1);
	EXPECT_SAMPLE(b, 1, REBASED);
	put_netdev(-1, 77, 20005, -1);
	EXPECT_SAMPLE(b, 1, 2);
	b->cleanup();
}

/* ---- netp --------------------------------------------------------------- */

static void put_lo(unsigned int index)
{
	put("/sys/class/net/lo/ifindex", "%u\n", index);
	put("/sys/class/net/lo/statistics/rx_bytes", "5\n");
	put("/sys/class/net/lo/statistics/tx_bytes", "5\n");
}

/* After nsenter -n, /sys is that of another network namespace: procfs comes
 * first, and sysfs leaves out what is not in our own. */
static void test_netp_host(void)
{
	const struct intp_core_backend *b = backend("netp", "sysfs");
	const struct intp_core_selection *netp = &ctx.sel[0];
	int first = 0;

	while (strcmp(netp->candidates[first]->id, "procfs") != 0 &&
	       netp->candidates[first] != b)
		first++;
	INTP_EXPECT_STREQ(netp->candidates[first]->id, "procfs");

	target.iface = "lo";
	intp_core_target_set(&target);
	put_lo(if_nametoindex("lo"));
	INTP_EXPECT_EQ(b->init(), 0);
	put_lo(if_nametoindex("lo") + 1);
	EXPECT_SAMPLE(b, 1, UNREAD);
	b->cleanup();
	INTP_EXPECT_EQ(b->init(), -1);
	b->cleanup();
	target.iface = NULL;
	intp_core_target_set(&target);
}

/* The interface intp-tap has one count in our network namespace, and another
 * one in the /sys of the namespace that intp was started from. */
static void put_tap(int here, int there)
{
	put("/proc/net/dev",
	    "h1\nh2\n  eth0: 99999 1 0 0 0 0 0 0 0 1 0 0 0 0 0 0\n"
	    "intp-tap: %d 1 0 0 0 0 0 0 0 1 0 0 0 0 0 0\n",
	    here);
	put("/sys/class/net/intp-tap/ifindex", "7\n");
	put("/sys/class/net/intp-tap/statistics/rx_bytes", "%d\n", there);
	put("/sys/class/net/intp-tap/statistics/tx_bytes", "0\n");
}

static void test_netp_tap(void)
{
	const struct intp_core_backend *b = backend("netp", "tap");
	double t[4], v;

	target.tap_iface = "intp-tap";
	target.nic_speed_bps_override = 1000000000;
	intp_core_target_set(&target);
	INTP_EXPECT_EQ(backend("netp", "sysfs")->probe(), -1);
	INTP_EXPECT_EQ(backend("netp", "procfs")->probe(), -1);

	put_tap(1000, 5000);
	INTP_EXPECT_EQ(b->probe(), 0);
	t[0] = intp_core_now();
	INTP_EXPECT_EQ(b->init(), 0);
	t[1] = intp_core_now();
	put_tap(1100, 900000);
	t[2] = intp_core_now();
	v = sample(b, 1);
	t[3] = intp_core_now();

	/* 100 bytes in this time, as a percentage of 1e9 a second. */
	INTP_EXPECT(v >= 100 / 1e7 / (t[3] - t[0]) * 0.999 &&
		    v <= 100 / 1e7 / (t[2] - t[1]) * 1.001);

	/* It goes away, and only the other one is left. */
	put("/proc/net/dev", "h1\nh2\n");
	EXPECT_SAMPLE(b, 1, UNREAD);
	INTP_EXPECT_EQ(b->probe(), -1);
	b->cleanup();
	INTP_EXPECT_EQ(b->init(), -1);
	target.tap_iface = NULL;
	target.nic_speed_bps_override = 0;
	intp_core_target_set(&target);
}

/* ---- blk ---------------------------------------------------------------- */

/* Of each disk "<name> <ms busy> [<requests done> [<waiting>]]", as many reads
 * as writes; "" ends the list. */
static void put_disks(const char *const *d)
{
	char text[2048];
	size_t n = 0;

	for (int i = 0; d[i][0]; i++) {
		char p[96], name[32], stat[96];
		unsigned int ms = 0, done = 0, waiting = 0;

		(void)sscanf(d[i], "%31s %u %u %u", name, &ms, &done, &waiting);
		snprintf(stat, sizeof(stat),
			 "%u 0 40 7 %u 0 48 9 %u %u 16 0 0 0 0 0 0\n",
			 (done + 1) / 2, done / 2, waiting, ms);
		n += (size_t)snprintf(text + n, sizeof(text) - n,
				      "%4d %7d %s %s", 8, i, name, stat);
		snprintf(p, sizeof(p), "/sys/class/block/%s/stat", name);
		put(p, "%s", stat);
	}
	put("/proc/diskstats", "%s", text);
}

#define DISKS(...) put_disks((const char *const[]){__VA_ARGS__, ""})

static void put_iostats(const char *disk, int v)
{
	char p[96];

	snprintf(p, sizeof(p), "/sys/class/block/%s/queue/iostats", disk);
	put(p, "%d\n", v);
}

static void set_disk(const char *name)
{
	target.disk = name;
	intp_core_target_set(&target);
}

/* Every whole disk, whatever its name, and only those. */
static void test_blk_disks(void)
{
	const struct intp_core_backend *b = backend("blk", "diskstats");

	put("/sys/class/block/sda1/partition", "1\n");
	put("/sys/class/block/bcache0/slaves/sda", "a link\n");
	DISKS("sda 1000", "sda1 9000", "nvme0n1 500", "nvme0n1p1 9000",
	      "rbd0 100", "md0 9000", "loop0 9000", "dm-0 9000", "zram0 9000",
	      "zd0 9000", "md_data 9000", "sr0 9000", "fd0 9000",
	      "bcache0 9000", "xvda1 9000");
	/* Nothing tells what this one is. */
	remove_tree(in_root("/sys/class/block/xvda1"));
	set_disk(NULL);
	INTP_EXPECT_EQ(b->init(), 0);
	DISKS("sda 1100", "sda1 9999", "nvme0n1 550", "nvme0n1p1 9999",
	      "rbd0 120", "md0 9999", "loop0 9999", "dm-0 9999", "zram0 9999",
	      "zd0 9999", "md_data 9999", "sr0 9999", "fd0 9999",
	      "bcache0 9999", "xvda1 9999");
	remove_tree(in_root("/sys/class/block/xvda1"));
	EXPECT_SAMPLE(b, 1, 17);

	/* The file cannot be read: the next value covers that time too. */
	take("/proc/diskstats");
	EXPECT_SAMPLE(b, 1, UNREAD);
	DISKS("sda 1300", "nvme0n1 550", "rbd0 120");
	EXPECT_SAMPLE(b, 2, 10);

	/* A disk comes, starts over, and goes. */
	DISKS("sda 1300", "nvme0n1 600", "rbd0 120", "sdb 50");
	EXPECT_SAMPLE(b, 1, 10);
	DISKS("sda 1400", "nvme0n1 600", "rbd0 120", "sdb 3");
	EXPECT_SAMPLE(b, 1, REBASED);
	DISKS("sda 1400", "rbd0 120", "sdb 13");
	EXPECT_SAMPLE(b, 1, REBASED);
	DISKS("sda 1400", "rbd0 130", "sdb 23");
	EXPECT_SAMPLE(b, 1, 2);

	/* What it did before nobody knows, and it is not of one second. */
	DISKS("sda 1450", "rbd0 130", "sdb 23", "sdc 1001");
	EXPECT_SAMPLE(b, 1, REBASED);
	DISKS("sda 1500", "rbd0 130", "sdb 23", "sdc 1011");
	EXPECT_SAMPLE(b, 1, 6);

	/* No disk at all is not an idle one. */
	DISKS("loop0 9000");
	EXPECT_SAMPLE(b, 1, REBASED);
	EXPECT_SAMPLE(b, 1, REBASED);
	b->cleanup();
}

/* The disk of --disk goes away and comes back. */
static void test_blk_one(const char *id)
{
	const struct intp_core_backend *b = backend("blk", id);

	set_disk("sdc");
	DISKS("sda 1000", "sdc 1000");
	INTP_EXPECT_EQ(b->init(), 0);
	DISKS("sda 1500", "sdc 1100");
	EXPECT_SAMPLE(b, 1, 10);
	remove_tree(in_root("/sys/class/block/sdc"));
	DISKS("sda 2000");
	EXPECT_SAMPLE(b, 1, REBASED);
	EXPECT_SAMPLE(b, 1, REBASED);
	DISKS("sda 2500", "sdc 200");
	EXPECT_SAMPLE(b, 1, 20);

	/* The kernel counts nothing: that is not an idle disk. */
	put_iostats("sdc", 0);
	EXPECT_SAMPLE(b, 1, REBASED);
	EXPECT_SAMPLE(b, 1, REBASED);
	put_iostats("sdc", 1);
	DISKS("sda 2500", "sdc 210");
	EXPECT_SAMPLE(b, 1, REBASED);
	DISKS("sda 2500", "sdc 260");
	EXPECT_SAMPLE(b, 1, 5);
	EXPECT_SAMPLE(b, 1, 0);

	/* Some drivers count even so, and of a disk with a request intp cannot
	 * ask for the flag. */
	put_iostats("sdc", 0);
	EXPECT_SAMPLE(b, 1, REBASED);
	DISKS("sda 2500", "sdc 300");
	EXPECT_SAMPLE(b, 1, 4);
	EXPECT_SAMPLE(b, 1, REBASED);
	DISKS("sda 2500", "sdc 310 0 1");
	EXPECT_SAMPLE(b, 1, REBASED);
	b->cleanup();

	/* A partition has the flag of its disk. */
	put("/sys/devices/sdd/queue/iostats", "0\n");
	put("/sys/devices/sdd/sdd1/partition", "1\n");
	INTP_EXPECT(symlink("../../devices/sdd/sdd1",
			    in_root("/sys/class/block/sdd1")) == 0);
	DISKS("sdd1 100");
	set_disk("sdd1");
	INTP_EXPECT_EQ(b->init(), 0);
	EXPECT_SAMPLE(b, 1, REBASED);
	b->cleanup();
	take("/sys/class/block/sdd1");

	/* These count whatever it is, so this one is idle. */
	DISKS("drbd0 100");
	put_iostats("drbd0", 0);
	set_disk("drbd0");
	INTP_EXPECT_EQ(b->init(), 0);
	EXPECT_SAMPLE(b, 1, 0);
	b->cleanup();
	set_disk(NULL);
	remove_tree(in_root("/sys/class/block/sdc"));
}

/* A disk that nobody measures does not hide the others. */
static void test_blk_some(void)
{
	const struct intp_core_backend *b = backend("blk", "diskstats");

	put_iostats("sdc", 1);
	DISKS("sda 1000", "sdc 1000");
	INTP_EXPECT_EQ(b->init(), 0);
	DISKS("sda 1100", "sdc 1050");
	EXPECT_SAMPLE(b, 1, 15);
	put_iostats("sdc", 0);
	DISKS("sda 1200", "sdc 1050");
	EXPECT_SAMPLE(b, 1, REBASED);
	DISKS("sda 1300", "sdc 1050");
	EXPECT_SAMPLE(b, 1, 10);
	b->cleanup();
	INTP_EXPECT_EQ(b->init(), 0);
	DISKS("sda 1400", "sdc 1050");
	EXPECT_SAMPLE(b, 1, 10);
	b->cleanup();
	remove_tree(in_root("/sys/class/block/sdc"));
}

/* What a sample says. */
static const char *said(const struct intp_core_backend *b)
{
	static char text[512];
	int fds[2], err = dup(STDERR_FILENO);
	ssize_t n;

	INTP_EXPECT(pipe(fds) == 0 && dup2(fds[1], STDERR_FILENO) >= 0);
	(void)sample(b, 1);
	INTP_EXPECT(dup2(err, STDERR_FILENO) >= 0);
	close(err);
	close(fds[1]);
	n = read(fds[0], text, sizeof(text) - 1);
	close(fds[0]);
	text[n > 0 ? n : 0] = '\0';
	return text;
}

/* Why there is no value for a disk is said once. */
static void test_blk_messages(void)
{
	const struct intp_core_backend *b = backend("blk", "diskstats");
	char disk[] = "sda";

	for (; disk[2] <= 'f'; disk[2]++)
		put_iostats(disk, 0);
	put("/sys/class/block/sdb/size", "0\n"); /* no medium */
	DISKS("sda 0", "sdb 0", "sdc 0", "sdd 0", "sde 0", "sdf 0");
	INTP_EXPECT_EQ(b->init(), 0);
	INTP_EXPECT_STREQ(said(b),
			  "intp: blk cannot measure sda, sdc, sdd, sde "
			  "and 1 more: the kernel does not count the "
			  "I/O of a disk while its queue/iostats is "
			  "0\n");
	INTP_EXPECT_STREQ(said(b), "");
	b->cleanup();

	/* A request may take a second. */
	set_disk("sda");
	DISKS("sda 0 0 1");
	INTP_EXPECT_EQ(b->init(), 0);
	INTP_EXPECT_STREQ(said(b), "");
	INTP_EXPECT_STREQ(said(b), "intp: blk cannot measure sda: it has "
				   "requests, but the kernel shows no busy "
				   "time (queue/iostats is 0, or the disk does "
				   "not answer)\n");
	INTP_EXPECT_STREQ(said(b), "");
	b->cleanup();
	set_disk(NULL);
	for (disk[2] = 'a'; disk[2] <= 'f'; disk[2]++) {
		char p[64];

		snprintf(p, sizeof(p), "/sys/class/block/%s", disk);
		remove_tree(in_root(p));
	}
}

/* Requests that do not end. */
static void test_blk_waiting(const char *id)
{
	const struct intp_core_backend *b = backend("blk", id);

	set_disk("sdc");
	put_iostats("sdc", 1);
	DISKS("sdc 100 5 0");
	INTP_EXPECT_EQ(b->init(), 0);

	/* Many are so fast that the clock does not move. */
	put_iostats("sdc", 0);
	DISKS("sdc 100 6 0");
	EXPECT_SAMPLE(b, 1, 0);
	DISKS("sdc 100 7 0");
	EXPECT_SAMPLE(b, 1, 0);
	DISKS("sdc 101 9 1");
	EXPECT_SAMPLE(b, 0.1, 1);

	/* Linux 5.15 counts the time of a long one at its end, and the
	 * samples until then have no value. The flag is not read. */
	DISKS("sdc 101 9 1");
	EXPECT_SAMPLE(b, 1, REBASED);
	EXPECT_SAMPLE(b, 1, REBASED);
	EXPECT_SAMPLE(b, 1, REBASED);
	DISKS("sdc 3401 10 1");
	EXPECT_SAMPLE(b, 0.5, 99);
	DISKS("sdc 3411 11 0");
	EXPECT_SAMPLE(b, 0.5, 2);

	/* It shows also those that it does not count. The flag is not read
	 * again before they end, and is then on, for an idle disk too. */
	EXPECT_SAMPLE(b, 1, REBASED);
	put_iostats("sdc", 1);
	DISKS("sdc 3411 11 2");
	EXPECT_SAMPLE(b, 1, REBASED);
	EXPECT_SAMPLE(b, 1, REBASED);
	DISKS("sdc 3411 11 0");
	EXPECT_SAMPLE(b, 1, REBASED);
	EXPECT_SAMPLE(b, 1, 0);
	DISKS("sdc 3421 12 0");
	EXPECT_SAMPLE(b, 1, 1);
	DISKS("sdc 3441 12 0");
	EXPECT_SAMPLE(b, 1, 2);
	EXPECT_SAMPLE(b, 1, 0);
	DISKS("sdc 3441 12 1");
	EXPECT_SAMPLE(b, 1, REBASED);

	/* Another disk by the same name. */
	DISKS("sdc 3451 2 0");
	EXPECT_SAMPLE(b, 1, REBASED);
	b->cleanup();
	set_disk(NULL);
	if (strcmp(id, "sysfs") == 0)
		return;

	/* One disk that takes long is one disk, and does not hide another. */
	DISKS("sda 1000 5 0", "sdc 0 5 1");
	INTP_EXPECT_EQ(b->init(), 0);
	DISKS("sda 1100 6 0", "sdc 0 5 1");
	EXPECT_SAMPLE(b, 1, 10);
	DISKS("sda 1100 6 0", "sdc 9000 6 0");
	EXPECT_SAMPLE(b, 10, 90);
	b->cleanup();
	remove_tree(in_root("/sys/class/block/sdc"));
}

/* An NVMe disk with two paths has a line for each of the three. */
static void test_blk_paths(void)
{
	const struct intp_core_backend *b = backend("blk", "diskstats");

	for (int named = 0; named < 2; named++) {
		set_disk(named ? "nvme0n1" : NULL);
		put_iostats("nvme0n1", 1);
		DISKS("nvme0c0n1 100", "nvme0n1 100", "nvme0c1n1 0");
		INTP_EXPECT_EQ(b->init(), 0);
		DISKS("nvme0c0n1 200", "nvme0n1 250", "nvme0c1n1 50");
		EXPECT_SAMPLE(b, 1, 15);
		b->cleanup();

		/* Before Linux 6.2 the disk counts nothing, whatever its
		 * flag says. */
		put_iostats("nvme0n1", named);
		DISKS("nvme0c0n1 100", "nvme0n1 0", "nvme0c1n1 0");
		INTP_EXPECT_EQ(b->init(), 0);
		DISKS("nvme0c0n1 200", "nvme0n1 0", "nvme0c1n1 50");
		EXPECT_SAMPLE(b, 1, 15);

		/* No path counts either. */
		put_iostats("nvme0n1", 0);
		EXPECT_SAMPLE(b, 1, 0);
		put_iostats("nvme0c0n1", 0);
		EXPECT_SAMPLE(b, 1, 0);
		put_iostats("nvme0c1n1", 0);
		EXPECT_SAMPLE(b, 1, REBASED);
		EXPECT_SAMPLE(b, 1, REBASED);
		remove_tree(in_root("/sys/class/block/nvme0c0n1"));
		remove_tree(in_root("/sys/class/block/nvme0c1n1"));
		b->cleanup();

		/* A path that does not answer. */
		put_iostats("nvme0n1", 1);
		DISKS("nvme0c0n1 100 5 1", "nvme0n1 0");
		INTP_EXPECT_EQ(b->init(), 0);
		EXPECT_SAMPLE(b, 1, REBASED);
		b->cleanup();
	}

	/* Each path belongs to one disk. */
	set_disk(NULL);
	DISKS("nvme0c0n1 100", "nvme0n1 0", "nvme1c0n1 100", "nvme1n1 0");
	INTP_EXPECT_EQ(b->init(), 0);
	DISKS("nvme0c0n1 200", "nvme0n1 0", "nvme1c0n1 150", "nvme1n1 0");
	EXPECT_SAMPLE(b, 1, 15);
	b->cleanup();

	/* Its partitions are never counted, but those of another disk are. */
	set_disk("nvme0n1p1");
	put_iostats("nvme0n1", 1);
	for (int i = 0; i < 2; i++) {
		b = backend("blk", i ? "sysfs" : "diskstats");
		DISKS("nvme0c0n1 100", "nvme0n1 100", "nvme0n1p1 0");
		INTP_EXPECT_EQ(b->init(), 0);
		EXPECT_SAMPLE(b, 1, REBASED);
		b->cleanup();
		remove_tree(in_root("/sys/class/block/nvme0c0n1"));
		DISKS("nvme0c0n2 100", "nvme0n1 100", "nvme0n1p1 0");
		INTP_EXPECT_EQ(b->init(), 0);
		EXPECT_SAMPLE(b, 1, 0);
		b->cleanup();
	}
	set_disk(NULL);
}

static void test_blk_cgroup(void)
{
	const struct intp_core_backend *b = backend("blk", "cgroup");
	static const char io_stat[] = "/sys/fs/cgroup/x/io.stat";

	target.cgroup_path = "/sys/fs/cgroup/x";
	target.disk_bw_max_bps_override = 1000;
	intp_core_target_set(&target);

	/* The root has no type, and in its io.stat the counters of the disks. */
	put(io_stat, "%s", "");
	INTP_EXPECT(b->probe() != 0);
	put("/sys/fs/cgroup/x/cgroup.type", "domain\n");
	INTP_EXPECT_EQ(b->probe(), 0);

	/* No I/O so far. The first bytes for a disk come in a new line. */
	INTP_EXPECT_EQ(b->init(), 0);
	EXPECT_SAMPLE(b, 1, 0);
	put(io_stat, "8:0 rbytes=60 wbytes=40 rios=2 wios=1 dbytes=0 dios=0\n");
	EXPECT_SAMPLE(b, 1, 10);
	put(io_stat, "(unknown) rbytes=0 wbytes=0 rios=9 wios=0\n"
		     "259:1 rbytes=20 wbytes=0 rios=9 wios=0\n"
		     "8:0 rbytes=70 wbytes=40 rios=2 wios=1 dbytes=0 dios=0\n");
	EXPECT_SAMPLE(b, 1, 3);

	/* Linux 5.15 does not end the line of a disk without I/O. */
	put(io_stat, "7:1 7:0 259:1 rbytes=20 wbytes=0 rios=9 wios=0\n"
		     "11:0 8:0 rbytes=70 wbytes=50 rios=2 wios=1\n");
	EXPECT_SAMPLE(b, 1, 1);

	/* A disk goes away, and what it carried hides nothing. */
	put(io_stat, "8:0 rbytes=170 wbytes=40 rios=2 wios=1\n");
	EXPECT_SAMPLE(b, 1, REBASED);
	put(io_stat, "8:0 rbytes=170 wbytes=60 rios=2 wios=1\n");
	EXPECT_SAMPLE(b, 1, 2);
	take(io_stat);
	EXPECT_SAMPLE(b, 1, UNREAD);
	put(io_stat, "8:0 rbytes=170 wbytes=100 rios=2 wios=1\n");
	EXPECT_SAMPLE(b, 2, 2);
	put(io_stat, "8:0 rbytes=170 wbytes=0 rios=2 wios=1\n");
	EXPECT_SAMPLE(b, 1, REBASED);
	b->cleanup();

	/* A volume on an encrypted one on a partition of a disk, and an array
	 * of two disks: the kernel adds the bytes to every line. */
	put("/sys/dev/block/253:1/slaves/dm-0/dev", "253:0\n");
	put("/sys/dev/block/253:0/slaves/sda3/partition", "3\n");
	put("/sys/dev/block/253:0/slaves/dev", "8:0\n");
	put("/sys/dev/block/9:0/slaves/sdb/dev", "8:16\n");
	put("/sys/dev/block/9:0/slaves/sdc/dev", "8:32\n");
	put(io_stat, "8:0 rbytes=1000 wbytes=0\n9:0 rbytes=0 wbytes=70\n");
	INTP_EXPECT_EQ(b->init(), 0);
	put(io_stat, "8:0 rbytes=1100 wbytes=20\n9:0 rbytes=0 wbytes=70\n"
		     "253:0 rbytes=100 wbytes=0\n253:1 rbytes=100 wbytes=0\n");
	EXPECT_SAMPLE(b, 1, 12);
	put(io_stat, "8:0 rbytes=1100 wbytes=20\n9:0 rbytes=0 wbytes=120\n"
		     "253:0 rbytes=100 wbytes=0\n253:1 rbytes=100 wbytes=0\n"
		     "8:16 rbytes=0 wbytes=50\n8:32 rbytes=0 wbytes=50\n");
	EXPECT_SAMPLE(b, 1, 5);
	b->cleanup();

	/* The disk that holds the file of a loop device shows all or a part of
	 * its bytes. Memory is not a disk. */
	put("/sys/dev/block/251:0/mm_stat", "0\n");
	put(io_stat, "8:0 rbytes=0 wbytes=0\n");
	INTP_EXPECT_EQ(b->init(), 0);
	put(io_stat, "7:0 rbytes=60 wbytes=0\n8:0 rbytes=70 wbytes=0\n");
	EXPECT_SAMPLE(b, 1, 7);
	put(io_stat, "7:0 rbytes=60 wbytes=50\n8:0 rbytes=70 wbytes=10\n"
		     "251:0 rbytes=0 wbytes=900\n1:0 rbytes=900 wbytes=0\n");
	EXPECT_SAMPLE(b, 1, 5);
	put("/sys/dev/block/253:2/slaves/loop0/dev", "7:0\n");
	put("/sys/dev/block/253:3/slaves/dm-2/dev", "253:2\n");
	put(io_stat, "7:0 rbytes=160 wbytes=50\n8:0 rbytes=170 wbytes=10\n"
		     "253:2 rbytes=100 wbytes=0\n253:3 rbytes=100 wbytes=0\n"
		     "251:0 rbytes=0 wbytes=900\n1:0 rbytes=900 wbytes=0\n");
	EXPECT_SAMPLE(b, 1, 10);
	b->cleanup();
	target.cgroup_path = NULL;
	target.disk_bw_max_bps_override = 0;
	intp_core_target_set(&target);
}

/* Partition 1 of a disk is below a volume. */
static void put_part(const char *volume, const char *disk, const char *dev)
{
	char p[64], to[64];

	snprintf(p, sizeof(p), "/sys/devices/%s/dev", disk);
	put(p, "%s\n", dev);
	snprintf(p, sizeof(p), "/sys/devices/%s/%s1/partition", disk, disk);
	put(p, "1\n");
	snprintf(p, sizeof(p), "/sys/dev/block/%s/slaves/.x", volume);
	put(p, "%s", "");
	snprintf(p, sizeof(p), "/sys/dev/block/%s/slaves/%s1", volume, disk);
	snprintf(to, sizeof(to), "../../../../devices/%s/%s1", disk, disk);
	INTP_EXPECT(symlink(to, in_root(p)) == 0);
}

/* The disks that an array has in use, and one that is not. */
static void put_members(int n)
{
	char p[64];

	for (int i = 0; i < 4; i++) {
		snprintf(p, sizeof(p), "/sys/dev/block/9:1/md/dev-sd%c1/slot",
			 'w' + i);
		if (i < n)
			put(p, "%d\n", i);
		else if (i == n)
			put(p, "none\n");
	}
}

/* A cgroup reads and writes 120 bytes on a volume that has partitions of two
 * disks, and 30 on another partition of the first one. */
static void test_blk_cgroup_parts(void)
{
	const struct intp_core_backend *b = backend("blk", "cgroup");
	static const char io_stat[] = "/sys/fs/cgroup/x/io.stat";
	static const char both[] = "[writethrough] writeback none";
	static const char one[] = "writethrough [writeback] none";
	static const struct {
		const char *level, *cache; /* of an array, or of bcache */
		int members, raid_disks;
		const char *degraded, *reshape;
		int r[2], w[2]; /* what is in the lines of the disks */
	} kinds[] = {
		{"raid0", NULL, 2, 2, "0", "none", {60, 60}, {60, 60}},
		{"linear", NULL, 2, 2, "0", "none", {120, 0}, {0, 120}},
		{"raid1", NULL, 2, 2, "0", "none", {60, 60}, {120, 120}},
		{"raid1", NULL, 1, 2, "1", "none", {120, 0}, {120, 0}},
		{"raid5", NULL, 3, 3, "0", "none", {50, 70}, {0, 0}},
		{"raid5", NULL, 2, 3, "1", "none", {0, 0}, {0, 0}},
		{"raid6", NULL, 4, 4, "0", "512", {0, 0}, {0, 0}},
		{"raid10", NULL, 3, 3, "0", "none", {60, 60}, {80, 160}},
		{"raid10", NULL, 2, 3, "1", "none", {60, 60}, {80, 80}},
		{NULL, NULL, 0, 0, NULL, NULL, {60, 60}, {10, 110}}, /* LVM */
		{NULL, both, 0, 0, NULL, NULL, {20, 100}, {120, 120}},
		{NULL, one, 0, 0, NULL, NULL, {20, 100}, {120, 0}},
	};

	target.cgroup_path = "/sys/fs/cgroup/x";
	target.disk_bw_max_bps_override = 1000;
	intp_core_target_set(&target);
	put_part("9:1", "sdx", "8:16");
	put_part("9:1", "sdy", "8:32");
	for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
		if (kinds[i].level) {
			put("/sys/dev/block/9:1/md/level", "%s\n",
			    kinds[i].level);
			put("/sys/dev/block/9:1/md/layout", "258\n"); /* two */
			put("/sys/dev/block/9:1/md/raid_disks", "%d\n",
			    kinds[i].raid_disks);
			put("/sys/dev/block/9:1/md/degraded", "%s\n",
			    kinds[i].degraded);
			put("/sys/dev/block/9:1/md/reshape_position", "%s\n",
			    kinds[i].reshape);
			put_members(kinds[i].members);
		} else if (kinds[i].cache) {
			put("/sys/dev/block/9:1/bcache/cache_mode", "%s\n",
			    kinds[i].cache);
		}
		put(io_stat, "%s", "");
		INTP_EXPECT_EQ(b->init(), 0);
		put(io_stat,
		    "8:16 rbytes=%d wbytes=%d\n8:32 rbytes=%d wbytes=%d\n"
		    "9:1 rbytes=120 wbytes=120\n",
		    kinds[i].r[0] + 30, kinds[i].w[0] + 30, kinds[i].r[1],
		    kinds[i].w[1]);
		EXPECT_SAMPLE(b, 1, 30);
		b->cleanup();
		remove_tree(in_root("/sys/dev/block/9:1/md"));
		remove_tree(in_root("/sys/dev/block/9:1/bcache"));
	}

	/* A second volume has a part of the first disk only. */
	put("/sys/dev/block/9:1/md/level", "raid1\n");
	put_members(2);
	put_part("253:9", "sdx", "8:16");
	put(io_stat, "%s", "");
	INTP_EXPECT_EQ(b->init(), 0);
	put(io_stat, "253:9 rbytes=0 wbytes=50\n8:16 rbytes=0 wbytes=180\n"
		     "8:32 rbytes=0 wbytes=100\n9:1 rbytes=0 wbytes=100\n");
	EXPECT_SAMPLE(b, 1, 18);
	b->cleanup();
	target.cgroup_path = NULL;
	target.disk_bw_max_bps_override = 0;
	intp_core_target_set(&target);
}

/* ---- the portable metrics ----------------------------------------------- */

static size_t portable(const char *metric, const char *id)
{
	size_t i = 0;

	while (i < INTP_PORTABLE_COUNT &&
	       strcmp(intp_portable_name(i) + strlen("system.portable."),
		      metric) != 0)
		i++;
	INTP_EXPECT_STREQ(intp_portable_backend(i), id);
	return i;
}

static double read_portable(size_t i)
{
	struct intp_core_sample s;

	intp_portable_read(i, &s);
	if (s.status == INTP_CORE_UNAVAILABLE)
		return NAN;
	INTP_EXPECT(!isnan(s.value));
	return s.value;
}

static void put_steal(int steal)
{
	put("/proc/stat", "cpu  1 2 3 4 5 6 7 %d 0 0\n", steal);
}

static double after(int seconds, size_t i)
{
	fake_now += seconds;
	return read_portable(i);
}

static void test_steal(void)
{
	size_t i;

	fake_now = 1000;
	put_cpus("0-3"); /* they have 400 ticks in a second */
	put_steal(100);
	INTP_EXPECT_EQ(intp_portable_select_and_init(), 0);
	i = portable("steal", "proc_stat");
	put_steal(140);
	INTP_EXPECT(after(1, i) == 10);

	/* No file: the next value covers that time too. */
	take("/proc/stat");
	INTP_EXPECT(isnan(after(1, i)));
	put_steal(300);
	INTP_EXPECT(after(1, i) == 20);

	/* It went back, as after the move of a guest to another host. */
	put_steal(50);
	INTP_EXPECT(isnan(after(1, i)));
	put_steal(170);
	INTP_EXPECT(after(2, i) == 15);

	/* A guest got more CPUs, at an unknown time. */
	put_cpus("0-7");
	put_steal(210);
	INTP_EXPECT(isnan(after(1, i)));
	put_steal(250);
	INTP_EXPECT(after(1, i) == 5);
	intp_portable_cleanup();
	take("/sys/devices/system/cpu/online");
	fake_now = 0;
}

static void put_run(int tid, long long cpu_ns, long long wait_ns)
{
	char p[64];

	snprintf(p, sizeof(p), "/proc/%d/task/%d/schedstat", tid, tid);
	put(p, "%lld %lld 1\n", cpu_ns, wait_ns);
}

static void put_wait(int tid, long long wait_ns)
{
	put_run(tid, 5, wait_ns);
}

/* The thread 400, and others that have ended, n in all. */
static void put_threads(int n)
{
	put("/sys/fs/cgroup/x/cgroup.threads", "400\n");

	FILE *f = fopen(in_root("/sys/fs/cgroup/x/cgroup.threads"), "a");

	for (int i = 1; f && i < n; i++)
		fprintf(f, "%d\n", PID_A - i);
	if (f)
		fclose(f);
}

/* When it began, in ticks since boot. */
static void put_start(int tid, const char *ticks)
{
	char p[64];

	snprintf(p, sizeof(p), "/proc/%d/task/%d/stat", tid, tid);
	put(p, "%d (a) b) S 1 1 1 0 -1 0 1 2 3 4 5 6 0 0 20 0 1 0 %s 0\n", tid,
	    ticks);
}

/* Above the limit of the kernel, so that no process of the host has it. */
#define ENDS 2147480100

/* Threads that no scan has seen, or not to the end, are in the CPU time of the
 * target. Without 5 % of it schedlat and psp have a value, and without more
 * they have none. */
static void test_short_threads(void)
{
	static const long long second = 1000000000;
	size_t i, k;

	put("/sys/devices/system/cpu/online", "1-5\n");
	target.n_pids = 2;
	target.pids[0] = 300;
	target.pids[1] = ENDS;
	intp_core_target_set(&target);
	process.pid = 300;
	put_run(300, 1, 1);
	put_run(ENDS, 1, 1);
	put("/proc/300/task/300/status", "nonvoluntary_ctxt_switches:\t0\n");
	put("/proc/2147480100/task/2147480100/status",
	    "nonvoluntary_ctxt_switches:\t0\n");
	INTP_EXPECT_EQ(intp_portable_select_and_init(), 0);
	i = portable("schedlat", "schedstat_pid");
	k = portable("psp", "nonvol_ctxt_pid");

	process.ns = 1000000;
	put_run(300, 950001, 9000 * second);
	INTP_EXPECT(read_portable(i) == 100);
	INTP_EXPECT(read_portable(k) == 0);
	process.ns = 2000000;
	put_run(300, 1899001, 18000 * second);
	INTP_EXPECT(isnan(read_portable(i)));
	INTP_EXPECT(isnan(read_portable(k)));
	process.ns = 3000000;
	put_run(300, 2899001, 27000 * second);
	INTP_EXPECT(read_portable(i) == 100);
	INTP_EXPECT(read_portable(k) == 0);

	/* What it uses while intp reads its threads is not missing. */
	process.step = 1000000;
	process.ns = 10000000;
	put_run(300, 11000000, 27000 * second);
	(void)read_portable(i);
	process.ns = 21000000;
	put_run(300, 21000000, 36000 * second);
	INTP_EXPECT(read_portable(i) == 100);
	process.step = 0;
	process.ns = 3000000;
	put_run(300, 2899001, 27000 * second);
	(void)read_portable(i);

	/* A new thread has the ID of one that has ended. */
	process.ns = 4000000;
	put_run(300, 999001, 9000 * second);
	put_start(300, "99999999999");
	INTP_EXPECT(read_portable(i) == 100);

	/* One of the processes ends, and what it did last is not known. */
	process.ended = ENDS;
	remove_tree(in_root("/proc/2147480100"));
	put_run(300, 999001, 18000 * second);
	INTP_EXPECT(isnan(read_portable(i)));
	put_run(300, 999001, 27000 * second);
	INTP_EXPECT(read_portable(i) == 100);
	process.ended = 0;
	intp_portable_cleanup();

	/* The same with a cgroup, which has its CPU time in microseconds. */
	target.n_pids = 0;
	target.cgroup_path = "/sys/fs/cgroup/x";
	intp_core_target_set(&target);
	put("/sys/fs/cgroup/x/cgroup.threads", "300\n");
	put("/sys/fs/cgroup/x/cpu.stat", "usage_usec 7000\n");
	INTP_EXPECT_EQ(intp_portable_select_and_init(), 0);
	i = portable("schedlat", "schedstat_pid");
	put("/sys/fs/cgroup/x/cpu.stat", "usage_usec 8000\n");
	put_run(300, 999001 + 940000, 36000 * second);
	INTP_EXPECT(isnan(read_portable(i)));
	put("/sys/fs/cgroup/x/cpu.stat", "usage_usec 9000\n");
	put_run(300, 999001 + 1900000, 45000 * second);
	INTP_EXPECT(read_portable(i) == 100);
	intp_portable_cleanup();

	/* Without CONFIG_SCHED_INFO the kernel has 0 for all threads. */
	put("/proc/300/task/300/schedstat", "0 0 0\n");
	INTP_EXPECT_EQ(intp_portable_select_and_init(), 0);
	for (i = 0; i < intp_portable_count(); i++)
		if (strstr(intp_portable_name(i), "schedlat"))
			INTP_EXPECT(!intp_portable_backend(i) ||
				    strcmp(intp_portable_backend(i),
					   "schedstat_pid") != 0);
	intp_portable_cleanup();
	target.cgroup_path = NULL;
	intp_core_target_set(&target);
	remove_tree(in_root("/proc/300"));
	remove_tree(in_root("/sys/fs/cgroup/x"));
}

/* schedlat follows each thread. One that a scan leaves out must not count
 * as new in the next one, with all that it waited in its life. */
static void test_threads(void)
{
	double all = 6000.0 / 1e7 / 5; /* percent, in a second */
	double t[4], v;
	size_t i;

	put("/sys/devices/system/cpu/online", "1-5\n");
	target.n_pids = 2;
	target.pids[0] = 300;
	target.pids[1] = 400;
	intp_core_target_set(&target);
	put_wait(400, 5000);
	put_wait(300, 5000);
	put("/proc/300/task/301/comm", "a thread\n");
	put_wait(301, 9000000000000);
	t[0] = intp_core_now();
	INTP_EXPECT_EQ(intp_portable_select_and_init(), 0);
	t[1] = intp_core_now();
	i = portable("schedlat", "schedstat_pid");

	put_wait(300, 6000);
	block("/proc/301/task/301/schedstat");
	INTP_EXPECT(isnan(read_portable(i)));

	/* 1000 and 5000 ns since the start. */
	put_wait(301, 9000000005000);
	t[2] = intp_core_now();
	v = read_portable(i);
	t[3] = intp_core_now();
	INTP_EXPECT(v >= all / (t[3] - t[0]) * 0.999 &&
		    v <= all / (t[2] - t[1]) * 1.001);

	/* Two that were not in the list: one is new, with 6000 ns, and the
	 * other one was there before. */
	put("/proc/300/task/302/comm", "a thread\n");
	put_wait(302, 6000);
	put_start(302, "99999999999");
	put("/proc/300/task/303/comm", "a thread\n");
	put_wait(303, 9000000000000);
	put_start(303, "1");
	t[0] = intp_core_now();
	v = read_portable(i);
	t[1] = intp_core_now();
	INTP_EXPECT(v >= all / (t[1] - t[2]) * 0.999 &&
		    v <= all / (t[0] - t[3]) * 1.001);
	put_wait(303, 9000000006000);
	t[2] = intp_core_now();
	v = read_portable(i);
	t[3] = intp_core_now();
	INTP_EXPECT(v >= all / (t[3] - t[0]) * 0.999 &&
		    v <= all / (t[2] - t[1]) * 1.001);

	/* A value is the share of 10 CPUs from now on. */
	put("/sys/devices/system/cpu/online", "1-10\n");
	put_wait(303, 9000000012000);
	t[0] = intp_core_now();
	INTP_EXPECT(isnan(read_portable(i)));
	t[1] = intp_core_now();
	put_wait(303, 9000000018000);
	t[2] = intp_core_now();
	v = read_portable(i);
	t[3] = intp_core_now();
	INTP_EXPECT(v >= all / 2 / (t[3] - t[0]) * 0.999 &&
		    v <= all / 2 / (t[2] - t[1]) * 1.001);

	/* The list of the threads of one of the processes. */
	remove_tree(in_root("/proc/300/task"));
	put("/proc/300/task", "not a directory\n");
	INTP_EXPECT(isnan(read_portable(i)));
	intp_portable_cleanup();

	/* /proc hides one that is there, such as this one, from now on. */
	target.pids[0] = getpid();
	intp_core_target_set(&target);
	put_wait(getpid(), 5000);
	INTP_EXPECT_EQ(intp_portable_select_and_init(), 0);
	i = portable("schedlat", "schedstat_pid");
	remove_tree(in_root(proc_dir(getpid())));
	put_wait(400, 6000);
	INTP_EXPECT(isnan(read_portable(i)));
	intp_portable_cleanup();
	target.n_pids = 0;

	/* One of another PID namespace is listed as 0, and nothing can be read
	 * of it. */
	target.cgroup_path = "/sys/fs/cgroup/x";
	intp_core_target_set(&target);
	put("/sys/fs/cgroup/x/cgroup.threads", "400\n");
	put("/sys/fs/cgroup/x/cpu.stat", "usage_usec 0\n");
	INTP_EXPECT_EQ(intp_portable_select_and_init(), 0);
	i = portable("schedlat", "schedstat_pid");
	INTP_EXPECT(read_portable(i) == 0);
	put("/sys/fs/cgroup/x/cgroup.threads", "400\n0\n");
	put_wait(400, 9000000000000);
	INTP_EXPECT(isnan(read_portable(i)));
	put("/sys/fs/cgroup/x/cgroup.threads", "400\n");
	INTP_EXPECT(read_portable(i) == 100);

	/* More threads than one scan takes: the wait of a part of them is too
	 * low, and later that of those that have ended. */
	put_wait(400, 18000000000000);
	put_threads(16384);
	INTP_EXPECT(isnan(read_portable(i)));
	put_threads(1);
	INTP_EXPECT(isnan(read_portable(i)));
	put_wait(400, 27000000000000);
	INTP_EXPECT(read_portable(i) == 100);
	intp_portable_cleanup();
	put_wait(400, 18000000000000);

	/* So many when it starts: the first scan that has all of them is what
	 * the next one is compared with. */
	put_threads(16384);
	INTP_EXPECT_EQ(intp_portable_select_and_init(), 0);
	i = portable("schedlat", "schedstat_pid");
	INTP_EXPECT(isnan(read_portable(i)));
	put_threads(1);
	INTP_EXPECT(isnan(read_portable(i)));
	INTP_EXPECT(read_portable(i) == 0);
	put_wait(400, 27000000000000);
	INTP_EXPECT(read_portable(i) == 100);
	intp_portable_cleanup();
	target.cgroup_path = NULL;
	intp_core_target_set(&target);
}

/* The metrics chosen after `metric` and `name` were disabled, if any. */
static void choose(const char *metric, const char *name)
{
	intp_portable_cleanup();
	if (metric)
		INTP_EXPECT_EQ(intp_portable_disable_metric(metric), 0);
	if (name)
		INTP_EXPECT_EQ(intp_portable_disable_backend(name), 0);
	INTP_EXPECT_EQ(intp_portable_select_and_init(), 0);
}

/* The portable metrics follow --disable-metric and --disable-backend: the
 * next backend of the chain, or none. */
static void test_portable_disabled(void)
{
	size_t i, steal;

	target.n_pids = 1;
	target.pids[0] = 500;
	intp_core_target_set(&target);
	put_wait(500, 5000);
	put_steal(0);
	put("/proc/pressure/cpu", "some avg10=0.00 total=1000\n");

	choose(NULL, NULL);
	i = portable("schedlat", "schedstat_pid");
	steal = portable("steal", "proc_stat");
	INTP_EXPECT(!intp_portable_of_host(i));
	INTP_EXPECT(intp_portable_of_host(steal));
	/* A virtual machine whose cgroup is not given. */
	target.n_pids = 0;
	intp_core_target_set(&target);
	INTP_EXPECT(intp_portable_of_host(i));
	target.n_pids = 1;
	intp_core_target_set(&target);
	choose(NULL, "schedstat_pid");
	(void)portable("schedlat", "psi_cpu_system");
	INTP_EXPECT(intp_portable_of_host(i));
	choose(NULL, "schedlat:schedstat_pid");
	(void)portable("schedlat", "psi_cpu_system");
	INTP_EXPECT(!intp_portable_disabled(i));
	choose(NULL, "steal:proc_stat");
	(void)portable("schedlat", "schedstat_pid");
	INTP_EXPECT(!intp_portable_backend(steal));
	choose("schedlat", NULL);
	(void)portable("steal", "proc_stat");
	INTP_EXPECT(!intp_portable_backend(i));
	INTP_EXPECT(!intp_portable_of_host(i));
	INTP_EXPECT(intp_portable_disabled(i));
	INTP_EXPECT(!intp_portable_disabled(steal));

	/* A disabled one cannot be forced. */
	INTP_EXPECT_EQ(intp_portable_force("schedlat", "psi_cpu_system"),
		       -ECANCELED);
	INTP_EXPECT_EQ(intp_portable_disable_backend("proc_stat"), 0);
	INTP_EXPECT_EQ(intp_portable_force("steal", "proc_stat"), -ECANCELED);

	/* One of another metric, and what does not exist. */
	INTP_EXPECT_EQ(intp_portable_disable_metric("cpu"), -ENOENT);
	INTP_EXPECT_EQ(intp_portable_disable_backend("schedthr:schedstat_pid"),
		       -ENOENT);
	INTP_EXPECT_EQ(intp_portable_disable_backend("steal"), -ENOENT);

	/* The next context starts without them. */
	choose(NULL, NULL);
	(void)portable("schedlat", "schedstat_pid");
	(void)portable("steal", "proc_stat");
	intp_portable_cleanup();
	target.n_pids = 0;
	intp_core_target_set(&target);
}

int main(void)
{
	INTP_TEST_BEGIN("backends/proc-counters");

	if (begin_fake_files() != 0)
		return INTP_TEST_END();

	test_cpu_system();
	test_cpu_root();
	test_cpu_cgroup();
	test_cpu_pid();
	test_cpu_capacity();
	test_nets_softirq();
	test_nets_packets();
	test_netp_host();
	test_netp_tap();
	test_blk_disks();
	test_blk_one("diskstats");
	test_blk_one("sysfs");
	test_blk_some();
	test_blk_messages();
	test_blk_waiting("diskstats");
	test_blk_waiting("sysfs");
	test_blk_paths();
	test_blk_cgroup();
	test_blk_cgroup_parts();
	test_steal();
	test_short_threads();
	test_threads();
	test_portable_disabled();

	end_fake_files();
	return INTP_TEST_END();
}
