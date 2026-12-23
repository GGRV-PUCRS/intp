/* SPDX-License-Identifier: MIT */
/*
 * test_proc_counters.c — the backends that take the difference of a counter
 * of /proc or /sys: what they do when it cannot be read, when it did not
 * move, and when it started over. A sample without a value is right then,
 * and a 0 is not.
 *
 * The files are those of a directory of the test, and read() is called with
 * the interval, so the values are exact.
 */

#include <sys/stat.h>

#include <dirent.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../src/backends/common/procutil.h"
#include "../../src/core/core.h"
#include "../../src/core/detect.h"
#include "../../src/plugins/portable-metrics/portable.h"
#include "intp_test.h"

static char root[] = "/tmp/intp-proc-XXXXXX";
static struct intp_ctx ctx;
static struct intp_core_target target;

/* ---- the files ---------------------------------------------------------- */

static const char *in_root(const char *path)
{
	static char p[256];

	snprintf(p, sizeof(p), "%s%s", root, path);
	return p;
}

/* Write a file, and make the directories above it. */
__attribute__((format(printf, 2, 3))) static void put(const char *path,
						      const char *fmt, ...)
{
	char p[256];
	va_list ap;

	snprintf(p, sizeof(p), "%s", in_root(path));
	for (char *s = p + strlen(root) + 1; (s = strchr(s, '/')); s++) {
		*s = '\0';
		(void)mkdir(p, 0755);
		*s = '/';
	}
	(void)unlink(p);

	FILE *f = fopen(p, "w");

	if (!f) {
		INTP_FAIL_("cannot write %s", p);
		return;
	}
	va_start(ap, fmt);
	vfprintf(f, fmt, ap);
	va_end(ap);
	fclose(f);
}

static void take(const char *path)
{
	INTP_EXPECT(unlink(in_root(path)) == 0);
}

/* A file that is there and that nobody can open, root included. */
static void block(const char *path)
{
	char p[256];

	take(path);
	snprintf(p, sizeof(p), "%s", in_root(path));
	INTP_EXPECT(symlink(p, p) == 0);
}

static void remove_tree(const char *dir)
{
	DIR *d = opendir(dir);
	struct dirent *e;

	while (d && (e = readdir(d)) != NULL) {
		char p[512];
		struct stat sb;

		if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
			continue;
		snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
		if (lstat(p, &sb) == 0 && S_ISDIR(sb.st_mode))
			remove_tree(p);
		else
			(void)unlink(p);
	}
	if (d)
		closedir(d);
	(void)rmdir(dir);
}

/* ---- the backends ------------------------------------------------------- */

static const struct intp_core_backend *backend(const char *metric,
					       const char *id)
{
	for (int i = 0; i < INTP_CORE_METRICS_COUNT; i++)
		for (int k = 0; k < ctx.sel[i].n_candidates; k++) {
			const struct intp_core_backend *b =
				ctx.sel[i].candidates[k];

			if (strcmp(b->metric, metric) == 0 &&
			    strcmp(b->id, id) == 0)
				return b;
		}
	INTP_FAIL_("no backend %s:%s", metric, id);
	exit(1);
}

/* What read() returns, or its value when it has one: neither of the codes is
 * a value that a test expects. */
static double sample(const struct intp_core_backend *b, double interval_sec)
{
	struct intp_core_sample s = {.value = NAN};
	int rc = b->read(&s, interval_sec);

	if (rc != 0)
		return rc < 0 ? -1.0 : -2.0;
	return s.value;
}

#define UNREAD	-1.0 /* no value, and the baseline stays */
#define REBASED -2.0 /* no value, and a new baseline */

#define EXPECT_SAMPLE(b, interval_sec, want)                              \
	do {                                                              \
		double got_ = sample((b), (interval_sec));                \
                                                                          \
		if (!(fabs(got_ - (want)) < 0.001))                       \
			INTP_FAIL_("%s:%s reads %g, not %g", (b)->metric, \
				   (b)->id, got_, (double)(want));        \
	} while (0)

/* ---- cpu ---------------------------------------------------------------- */

/* user nice system idle iowait irq softirq steal guest guest_nice */
static void put_stat(int user, int idle)
{
	put("/proc/stat", "cpu  %d 0 0 %d 0 0 0 0 0 0\ncpu0 0 0 0 0\n", user,
	    idle);
}

static void put_pid(int pid, int utime, int stime)
{
	char p[64];

	snprintf(p, sizeof(p), "/proc/%d/stat", pid);
	put(p, "%d (a b) S 1 1 1 0 -1 0 1 2 3 4 %d %d 0 0\n", pid, utime,
	    stime);
}

static void test_cpu_system(void)
{
	const struct intp_core_backend *b = backend("cpu", "procfs_system");

	put_stat(1000, 5000);
	INTP_EXPECT_EQ(b->init(), 0);
	put_stat(1100, 5300);
	EXPECT_SAMPLE(b, 1, 25);

	/* The clock did not tick, or the file cannot be read: the next value
	 * covers that time too. */
	EXPECT_SAMPLE(b, 1, UNREAD);
	take("/proc/stat");
	EXPECT_SAMPLE(b, 1, UNREAD);
	put_stat(1200, 5400);
	EXPECT_SAMPLE(b, 1, 50);

	/* It started over. */
	put_stat(10, 10);
	EXPECT_SAMPLE(b, 1, REBASED);
	put_stat(40, 20);
	EXPECT_SAMPLE(b, 1, 75);
	b->cleanup();
}

static void test_cpu_pid(void)
{
	const struct intp_core_backend *b = backend("cpu", "procfs_pid");

	target.n_pids = 2;
	target.pids[0] = 100;
	target.pids[1] = 200;
	intp_core_target_set(&target);
	put_stat(0, 1000);
	put_pid(100, 50, 50);
	put_pid(200, 500, 500);
	INTP_EXPECT_EQ(b->init(), 0);

	put_stat(0, 1100);
	put_pid(100, 55, 55);
	put_pid(200, 510, 510);
	EXPECT_SAMPLE(b, 1, 30);

	/* No tick. */
	put_pid(100, 60, 60);
	EXPECT_SAMPLE(b, 1, UNREAD);

	/* One of them cannot be read. The one before it is not forgotten. */
	put_stat(0, 1200);
	block("/proc/200/stat");
	EXPECT_SAMPLE(b, 1, UNREAD);
	put_stat(0, 1300);
	put_pid(200, 520, 520);
	EXPECT_SAMPLE(b, 1, 15);

	/* One of them ended. */
	put_stat(0, 1400);
	put_pid(100, 65, 65);
	take("/proc/200/stat");
	EXPECT_SAMPLE(b, 1, 10);

	/* The clock started over. */
	put_stat(0, 100);
	put_pid(100, 75, 75);
	EXPECT_SAMPLE(b, 1, REBASED);
	put_stat(0, 200);
	put_pid(100, 80, 80);
	EXPECT_SAMPLE(b, 1, 10);
	b->cleanup();

	/* Without the count of one of them there is no baseline. */
	put_pid(200, 0, 0);
	block("/proc/200/stat");
	INTP_EXPECT(b->init() != 0);
	target.n_pids = 0;
	intp_core_target_set(&target);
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

static void put_softirq_time(int softirq, int idle)
{
	put("/proc/stat", "cpu  0 0 0 %d 0 0 %d 0 0 0\n", idle, softirq);
}

static void test_nets_softirq(void)
{
	const struct intp_core_backend *b = backend("nets", "procfs_softirq");
	double cpus = detect_cached()->num_cores;

	put_softirqs(100, 100, 1000);
	put_softirq_time(100, 100000);
	INTP_EXPECT_EQ(b->init(), 0);

	/* Half of the softirqs, in 1/1000 of the time of all CPUs. */
	put_softirqs(110, 140, 1050);
	put_softirq_time(110, 109990);
	EXPECT_SAMPLE(b, 1, 0.05 * cpus);

	/* No tick, then no file. */
	put_softirqs(200, 200, 1050);
	EXPECT_SAMPLE(b, 1, UNREAD);
	put_softirq_time(120, 119980);
	take("/proc/softirqs");
	EXPECT_SAMPLE(b, 1, UNREAD);
	put_softirqs(120, 230, 1150);
	EXPECT_SAMPLE(b, 1, 0.05 * cpus);

	/* A count that passes 32 bits. */
	put_softirqs(4294967290u, 230, 1150);
	put_softirq_time(120, 129980);
	EXPECT_SAMPLE(b, 1, 0);
	put_softirqs(4, 230, 1160);
	put_softirq_time(130, 139970);
	EXPECT_SAMPLE(b, 1, REBASED);
	put_softirqs(14, 230, 1160);
	put_softirq_time(140, 149960);
	EXPECT_SAMPLE(b, 1, 0.1 * cpus);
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

static void put_steal(int steal, int idle)
{
	put("/proc/stat", "cpu  0 0 0 %d 0 0 0 %d 0 0\n", idle, steal);
}

static void test_steal(void)
{
	size_t i;

	put_steal(100, 1000);
	INTP_EXPECT_EQ(intp_portable_select_and_init(), 0);
	i = portable("steal", "proc_stat");
	put_steal(110, 1090);
	INTP_EXPECT(fabs(read_portable(i) - 10) < 0.001);

	/* No tick, no file, and both in the next value. */
	INTP_EXPECT(isnan(read_portable(i)));
	take("/proc/stat");
	INTP_EXPECT(isnan(read_portable(i)));
	put_steal(150, 1150);
	INTP_EXPECT(fabs(read_portable(i) - 40) < 0.001);

	/* It went back, as after the move of a guest to another host. */
	put_steal(50, 1350);
	INTP_EXPECT(isnan(read_portable(i)));
	put_steal(70, 1430);
	INTP_EXPECT(fabs(read_portable(i) - 20) < 0.001);
	intp_portable_cleanup();
}

static void put_wait(int tid, long long wait_ns)
{
	char p[64];

	snprintf(p, sizeof(p), "/proc/%d/task/%d/schedstat", tid, tid);
	put(p, "5 %lld 1\n", wait_ns);
}

/* schedlat follows each thread. One that a scan leaves out must not count
 * as new in the next one, with all that it waited in its life. */
static void test_threads(void)
{
	long cpus = sysconf(_SC_NPROCESSORS_ONLN);
	double all = 6000.0 / 1e7 / (double)cpus; /* percent, in a second */
	double t[4], v;
	size_t i;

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

	/* The list of the threads of one of the processes. */
	remove_tree(in_root("/proc/300/task"));
	put("/proc/300/task", "not a directory\n");
	INTP_EXPECT(isnan(read_portable(i)));
	intp_portable_cleanup();
	target.n_pids = 0;
	intp_core_target_set(&target);
}

int main(void)
{
	INTP_TEST_BEGIN("backends/proc-counters");

	if (!mkdtemp(root)) {
		INTP_EXPECT(0 && "mkdtemp failed");
		return INTP_TEST_END();
	}
	intp_core_target_set(&target);
	intp_core_engine_set(INTP_ENGINE_STABLE);
	INTP_EXPECT_EQ(intp_core_registry_build(&ctx), 0);
	procutil_set_root(root);

	test_cpu_system();
	test_cpu_pid();
	test_nets_softirq();
	test_nets_packets();
	test_steal();
	test_threads();

	procutil_set_root("");
	remove_tree(root);
	return INTP_TEST_END();
}
