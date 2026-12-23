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

int main(void)
{
	INTP_TEST_BEGIN("backends/proc-counters");

	if (!mkdtemp(root)) {
		INTP_EXPECT(0 && "mkdtemp failed");
		return INTP_TEST_END();
	}
	intp_core_target_set(&target);
	INTP_EXPECT_EQ(intp_core_registry_build(&ctx), 0);
	procutil_set_root(root);

	test_cpu_system();
	test_cpu_pid();

	procutil_set_root("");
	remove_tree(root);
	return INTP_TEST_END();
}
