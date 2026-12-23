/* SPDX-License-Identifier: MIT */
/*
 * test_cgroup_counters.c — the metrics that read the files of a cgroup:
 * what a value covers, and what happens when the counters start over.
 *
 * The target is a directory of the test with files in the format of the
 * kernel, all with the same count. Each metric reads 100 % at some number
 * of counts per second, so one loop checks them all.
 */

#include <sys/stat.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../../src/core/core.h"
#include "../../src/plugins/portable-metrics/portable.h"
#include "intp_test.h"

static const char *const files[] = {
	"cpu.stat", "io.stat", "cpu.pressure", "memory.pressure", "io.pressure",
};

#define N_FILES (sizeof(files) / sizeof(files[0]))

static char top[] = "/tmp/intp-cgroup-XXXXXX";
static char cg[64], old[64];
static unsigned long long count; /* in every file */
static int version1; /* cgroup v1 has the CPU time in a file of its own */

static void file_path(char *out, size_t size, const char *dir, size_t i)
{
	snprintf(out, size, "%s/%s", dir, files[i]);
}

static void write_files(const char *dir)
{
	for (size_t i = 0; i < N_FILES; i++) {
		char p[128];

		file_path(p, sizeof(p), dir, i);

		FILE *f = fopen(p, "w");

		if (!f) {
			INTP_EXPECT(0 && "cannot write a file of the test");
			return;
		}
		if (i == 0 && version1)
			fputs("nr_periods 0\nnr_throttled 0\n", f);
		else if (i == 0)
			fprintf(f,
				"usage_usec %llu\nuser_usec 0\n"
				"throttled_usec %llu\n",
				count, count);
		else if (i == 1)
			fprintf(f,
				"8:0 rbytes=%llu wbytes=%llu rios=1 wios=1\n",
				count / 2, count - count / 2);
		else
			fprintf(f,
				"some avg10=0.00 avg60=0.00 avg300=0.00 "
				"total=%llu\nfull avg10=0.00 avg60=0.00 "
				"avg300=0.00 total=0\n",
				count);
		fclose(f);
	}
}

static void remove_files(const char *dir)
{
	for (size_t i = 0; i < N_FILES; i++) {
		char p[128];

		file_path(p, sizeof(p), dir, i);
		unlink(p);
	}
}

static void make_cgroup(unsigned long long start)
{
	INTP_EXPECT(mkdir(cg, 0755) == 0);
	count = start;
	write_files(cg);
}

/* The target goes away, and another one comes in its place, as when a
 * service restarts. A file system may give a new directory the inode number
 * of one that was removed, which the kernel does not do for cgroups, so the
 * old one stays until then. */
static void take_away(void)
{
	INTP_EXPECT(rename(cg, old) == 0);
}

static void put_another(unsigned long long start)
{
	make_cgroup(start);
	remove_files(old);
	INTP_EXPECT(rmdir(old) == 0);
}

/* ---- the metrics -------------------------------------------------------- */

struct metric {
	const char *name;
	double full; /* counts per second that read 100 % */
	int core;    /* index in the context, or -1 */
	int portable;
};

static struct metric metrics[] = {
	{"blk", 5e6, -1, -1},	   {"cpu", 0, -1, -1},
	{"schedlat", 1e6, -1, -1}, {"psi_mem", 1e6, -1, -1},
	{"psi_io", 1e6, -1, -1},   {"schedthr", 1e6, -1, -1},
};

#define N_METRICS (sizeof(metrics) / sizeof(metrics[0]))

static struct intp_ctx ctx;
static struct intp_core_target target;

static void open_metrics(void)
{
	target.cgroup_path = cg;
	target.disk_bw_max_bps_override = 5000000;
	intp_core_target_set(&target);
	intp_core_engine_set(INTP_ENGINE_STABLE);

	INTP_EXPECT_EQ(intp_core_registry_build(&ctx), 0);
	INTP_EXPECT_EQ(intp_core_select(&ctx), 0);
	INTP_EXPECT_EQ(intp_core_init_backends(&ctx), 0);
	INTP_EXPECT_EQ(intp_portable_select_and_init(), 0);

	long cpus = sysconf(_SC_NPROCESSORS_ONLN);

	metrics[1].full = 1e6 * (double)cpus;
	for (size_t m = 0; m < N_METRICS; m++) {
		const char *id = NULL;

		for (int i = 0; i < INTP_CORE_METRICS_COUNT; i++)
			if (strcmp(ctx.sel[i].metric, metrics[m].name) == 0) {
				metrics[m].core = i;
				id = ctx.sel[i].active ? ctx.sel[i].active->id
						       : NULL;
			}
		for (int i = 0; i < INTP_PORTABLE_COUNT; i++)
			if (strcmp(intp_portable_name((size_t)i) +
					   strlen("system.portable."),
				   metrics[m].name) == 0) {
				metrics[m].portable = i;
				id = intp_portable_backend((size_t)i);
			}
		/* The backend that reads the directory, not another one. */
		INTP_EXPECT_NOT_NULL(id);
		if (id && strcmp(id, "cgroup") != 0 &&
		    strcmp(id, "cpu.stat") != 0 && !strstr(id, "_cgroup"))
			INTP_FAIL_("%s is read by %s", metrics[m].name, id);
	}
}

static double read_one(const struct metric *m)
{
	struct intp_core_sample s;

	if (m->core >= 0)
		intp_core_read_metric(&ctx.sel[m->core], &s);
	else
		intp_portable_read((size_t)m->portable, &s);
	return s.status == INTP_CORE_UNAVAILABLE ? NAN : s.value;
}

/* When each metric last took its baseline, from right before to right after
 * the reading. */
static struct {
	double from, to;
} base[N_METRICS];

static void read_none(const char *why, int new_base)
{
	for (size_t m = 0; m < N_METRICS; m++) {
		double from = intp_core_now();
		double v = read_one(&metrics[m]);

		if (!isnan(v))
			INTP_FAIL_("%s: %s reads %g", why, metrics[m].name, v);
		if (!new_base)
			continue;
		base[m].from = from;
		base[m].to = intp_core_now();
	}
}

/* Every metric shows `counts` over the time since its baseline. */
static void read_all(const char *why, unsigned long long counts)
{
	for (size_t m = 0; m < N_METRICS; m++) {
		double from = intp_core_now();
		double v = read_one(&metrics[m]);
		double to = intp_core_now();
		double all = (double)counts / metrics[m].full * 100.0;
		double lo = all / (to - base[m].from);
		double hi = all / (from - base[m].to);

		if (isnan(v) || v < lo * 0.999 || v > hi * 1.001)
			INTP_FAIL_("%s: %s reads %g, not %g to %g", why,
				   metrics[m].name, v, lo, hi);
		base[m].from = from;
		base[m].to = to;
	}
}

/* cpu is a share of `cpus` from now on, as --cpu-norm=cgroup makes it. 0
 * removes the file. */
static void limit_cpu(double cpus)
{
	char p[128];
	FILE *f;

	snprintf(p, sizeof(p), "%s/cpu.max", cg);
	if (cpus <= 0) {
		unlink(p);
		return;
	}
	f = fopen(p, "w");
	INTP_EXPECT_NOT_NULL(f);
	if (!f)
		return;
	fprintf(f, "%.0f 100000\n", cpus * 100000);
	fclose(f);
	target.cpu_norm_cgroup = 1;
	intp_core_target_set(&target);
	metrics[1].full = 1e6 * cpus;
}

static void pass_ms(long ms)
{
	struct timespec t = {.tv_nsec = ms * 1000000};

	nanosleep(&t, NULL);
}

/* A cgroup v1 directory gives the CPU time in ns, and in another file. */
static void test_version1(void)
{
	unsigned long long before = count;
	double from = intp_core_now(), v, to;
	char p[128];
	FILE *f;

	snprintf(p, sizeof(p), "%s/cpuacct.usage", cg);
	version1 = 1;
	pass_ms(20);
	count += 1000;
	write_files(cg);
	f = fopen(p, "w");
	INTP_EXPECT_NOT_NULL(f);
	if (!f)
		return;
	fprintf(f, "%llu\n", count * 1000);
	fclose(f);
	v = read_one(&metrics[1]);
	to = intp_core_now();
	INTP_EXPECT(v >= (double)(count - before) / metrics[1].full * 100.0 /
				 (to - base[1].from) * 0.999);
	INTP_EXPECT(v <= (double)(count - before) / metrics[1].full * 100.0 /
				 (from - base[1].to) * 1.001);
	unlink(p);
}

/* A backend that follows threads says when all of them have ended. */
static int inits, ended;

static int thread_init(void)
{
	inits++;
	ended = 0;
	return 0;
}

static int thread_read(struct intp_core_sample *out, double sec)
{
	out->value = sec;
	return ended ? INTP_CORE_REOPEN : 0;
}

static void test_open_again(void)
{
	static const struct intp_core_ops ops = {thread_init, thread_read,
						 NULL};
	struct intp_core_base b;
	struct intp_core_sample s;

	intp_core_start_base(&b, true);
	INTP_EXPECT_EQ(intp_core_read_backend(&ops, &b, &s), 0);
	INTP_EXPECT_EQ(inits, 0);
	pass_ms(20);
	ended = 1;
	INTP_EXPECT_EQ(intp_core_read_backend(&ops, &b, &s), INTP_CORE_REBASED);
	INTP_EXPECT_EQ(inits, 1);
	INTP_EXPECT_EQ(intp_core_read_backend(&ops, &b, &s), 0);
	INTP_EXPECT_EQ(inits, 1);
	INTP_EXPECT(s.value < 0.02);
}

int main(void)
{
	INTP_TEST_BEGIN("backends/cgroup-counters");

	if (!mkdtemp(top)) {
		INTP_EXPECT(0 && "mkdtemp failed");
		return INTP_TEST_END();
	}
	snprintf(cg, sizeof(cg), "%s/target", top);
	snprintf(old, sizeof(old), "%s/old", top);
	make_cgroup(1000000);
	open_metrics();

	/* The first reading covers the time since the metric was opened. */
	for (size_t m = 0; m < N_METRICS; m++)
		(void)read_one(&metrics[m]);
	for (size_t m = 0; m < N_METRICS; m++) {
		base[m].from = intp_core_now();
		(void)read_one(&metrics[m]);
		base[m].to = intp_core_now();
	}

	pass_ms(20);
	count += 5000;
	write_files(cg);
	read_all("one interval", 5000);

	/* The value after a reading that failed covers its time too. */
	pass_ms(20);
	count += 5000;
	remove_files(cg);
	read_none("without its file", 0);
	pass_ms(20);
	count += 5000;
	write_files(cg);
	read_all("after a failed reading", 10000);

	/* The counters of the same cgroup start over, as when a controller is
	 * turned off and on again. What they had counted is lost. */
	pass_ms(20);
	count = 3000;
	write_files(cg);
	read_none("counting from zero", 1);
	pass_ms(20);
	count += 4000;
	write_files(cg);
	read_all("after it counted from zero", 4000);

	/* The cgroup is another one. The count tells nothing when the new one
	 * has already used more than the old one had. */
	pass_ms(20);
	take_away();
	put_another(9000000);
	read_none("in another cgroup", 1);
	pass_ms(20);
	count += 5000;
	write_files(cg);
	read_all("after another cgroup came", 5000);

	/* It is gone for a while. */
	take_away();
	read_none("without its cgroup", 0);
	pass_ms(20);
	put_another(40000000);
	read_none("back in another cgroup", 1);
	pass_ms(20);
	count += 5000;
	write_files(cg);
	read_all("after its cgroup came back", 5000);

	/* The limit of the cgroup is the one that it has at the sample: a new
	 * cgroup gets it after its directory, and it can change. */
	limit_cpu(0.5);
	pass_ms(20);
	count += 1000;
	write_files(cg);
	read_all("with a limit", 1000);
	limit_cpu(0.25);
	pass_ms(20);
	count += 1000;
	write_files(cg);
	read_all("with a lower limit", 1000);

	test_version1();
	test_open_again();

	intp_core_cleanup_backends(&ctx);
	intp_portable_cleanup();
	remove_files(cg);
	limit_cpu(0);
	INTP_EXPECT(rmdir(cg) == 0);
	INTP_EXPECT(rmdir(top) == 0);
	return INTP_TEST_END();
}
