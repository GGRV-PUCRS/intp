/* SPDX-License-Identifier: MIT */
/*
 * fake_files.h — for the tests of what a backend reads from /proc and /sys:
 * the files are those of a directory of the test, and read() is called with
 * the interval, so the values are exact.
 */

#ifndef INTP_FAKE_FILES_H
#define INTP_FAKE_FILES_H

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

static inline const char *in_root(const char *path)
{
	static char p[256];

	snprintf(p, sizeof(p), "%s%s", root, path);
	return p;
}

/* Write a file, and make the directories above it. One that is there stays
 * the same file. */
__attribute__((format(printf, 2, 3))) static inline void
put(const char *path, const char *fmt, ...)
{
	char p[256];
	struct stat sb;
	va_list ap;

	snprintf(p, sizeof(p), "%s", in_root(path));
	for (char *s = p + strlen(root) + 1; (s = strchr(s, '/')); s++) {
		*s = '\0';
		(void)mkdir(p, 0755);
		*s = '/';
	}
	if (lstat(p, &sb) == 0 && !S_ISREG(sb.st_mode))
		(void)unlink(p); /* see block() */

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

static inline void take(const char *path)
{
	INTP_EXPECT(unlink(in_root(path)) == 0);
}

/* A file that is there and that nobody can open, root included. */
static inline void block(const char *path)
{
	char p[256];

	take(path);
	snprintf(p, sizeof(p), "%s", in_root(path));
	INTP_EXPECT(symlink(p, p) == 0);
}

static inline void remove_tree(const char *dir);

static inline void empty_dir(const char *dir)
{
	DIR *d = opendir(dir);
	struct dirent *e;

	while (d && (e = readdir(d)) != NULL) {
		char p[512];
		struct stat sb;

		if (strcmp(e->d_name, ".") == 0 ||
		    strcmp(e->d_name, "..") == 0 ||
		    snprintf(p, sizeof(p), "%s/%s", dir, e->d_name) >=
			    (int)sizeof(p))
			continue;
		if (lstat(p, &sb) == 0 && S_ISDIR(sb.st_mode))
			remove_tree(p);
		else
			(void)unlink(p);
	}
	if (d)
		closedir(d);
}

static inline void remove_tree(const char *dir)
{
	empty_dir(dir);
	(void)rmdir(dir);
}

/* ---- the backends ------------------------------------------------------- */

static inline const struct intp_core_backend *backend(const char *metric,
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
static inline double sample(const struct intp_core_backend *b,
			    double interval_sec)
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

/* ---- start and end ------------------------------------------------------ */

static inline int begin_fake_files(void)
{
	if (!mkdtemp(root)) {
		INTP_EXPECT(0 && "mkdtemp failed");
		return -1;
	}
	intp_core_target_set(&target);
	intp_core_engine_set(INTP_ENGINE_STABLE);
	INTP_EXPECT_EQ(intp_core_registry_build(&ctx), 0);
	procutil_set_root(root);
	return 0;
}

static inline void end_fake_files(void)
{
	procutil_set_root("");
	remove_tree(root);
}

#endif /* INTP_FAKE_FILES_H */
