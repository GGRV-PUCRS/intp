/* SPDX-License-Identifier: MIT */
/*
 * test_target.c — target parsing and override propagation.
 *
 * Ported from across-intp:
 *   variants/v2.1-c-abi-cgroup/tests/test-target.c @ 2e87b30fc762
 * onto the intp_test.h macros. Covers:
 *   - intp_parse_pid_list("1,2,3") -> 3 PIDs, correct values
 *   - intp_find_pids_by_comm(<own comm>) includes our own pid
 *   - nic_speed_bps_override flows through netp_resolve_speed
 *   - a PID list is a "pid" target in the output, not "system" (intp)
 *   - a target that does not exist is refused (intp)
 *   - so is one while /proc shows another PID namespace (intp)
 *   - a process named twice counts once (intp)
 *   - netp of a VM target is never the traffic of the host (intp)
 *   - a cgroup that is created again while intp opens (intp)
 */

#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>

#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../src/backends/common/procutil.h"
#include "../../src/backends/netp/netp.h"
#include "../../src/core/core.h"
#include "intp_test.h"

static void test_parse_pid_list(void)
{
	pid_t pids[INTP_CORE_MAX_PIDS];
	int n = intp_parse_pid_list("1,2,3", pids, INTP_CORE_MAX_PIDS);

	INTP_EXPECT_EQ(n, 3);
	INTP_EXPECT_EQ(pids[0], 1);
	INTP_EXPECT_EQ(pids[1], 2);
	INTP_EXPECT_EQ(pids[2], 3);

	/* The output of pgrep, one per line, and a trailing comma. */
	INTP_EXPECT_EQ(intp_parse_pid_list("4\n5\n", pids, 8), 2);
	INTP_EXPECT_EQ(pids[1], 5);
	INTP_EXPECT_EQ(intp_parse_pid_list("7,", pids, 8), 1);

	/* A bad item refuses the list; the origin measured the 42 alone. */
	INTP_EXPECT_EQ(intp_parse_pid_list("42,abc", pids, 8), 0);
	INTP_EXPECT_EQ(intp_parse_pid_list("42abc", pids, 8), 0);
	INTP_EXPECT_EQ(intp_parse_pid_list("42.5", pids, 8), 0);

	/* Zero/negative PIDs are rejected. */
	n = intp_parse_pid_list("0,1", pids, INTP_CORE_MAX_PIDS);
	INTP_EXPECT_EQ(n, 0);
}

/* Read /proc/self/comm so the test does not depend on a specific
 * binary name being present. */
static int read_self_comm(char *buf, size_t buf_size)
{
	FILE *f = fopen("/proc/self/comm", "r");

	if (!f)
		return -1;
	if (!fgets(buf, (int)buf_size, f)) {
		fclose(f);
		return -1;
	}
	fclose(f);
	size_t n = strlen(buf);

	while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
		buf[--n] = '\0';
	return 0;
}

static void test_find_pids_by_comm(void)
{
	char comm[64];

	if (read_self_comm(comm, sizeof(comm)) != 0 || !comm[0]) {
		fprintf(stderr, "# SKIP find_pids_by_comm: /proc/self/comm "
				"unreadable\n");
		return;
	}
	pid_t pids[INTP_CORE_MAX_PIDS];
	int n = intp_find_pids_by_comm(comm, pids, INTP_CORE_MAX_PIDS);

	INTP_EXPECT(n >= 1);
	int found = 0;
	pid_t me = getpid();

	for (int i = 0; i < n; i++) {
		if (pids[i] == me) {
			found = 1;
			break;
		}
	}
	INTP_EXPECT(found);
}

static void test_nic_speed_override(void)
{
	struct intp_core_target tgt;

	memset(&tgt, 0, sizeof(tgt));
	tgt.nic_speed_bps_override = 10000000000L; /* 10 Gb/s */
	intp_core_target_set(&tgt);

	int assumed = -1;
	long bps = netp_resolve_speed("eth0", &assumed);

	INTP_EXPECT(bps == 10000000000L);
	INTP_EXPECT_EQ(assumed, 0);

	/* Clearing the override should fall through to detection (and
	 * when the named iface does not exist, to the DEFAULT_BPS
	 * assumed path). */
	memset(&tgt, 0, sizeof(tgt));
	intp_core_target_set(&tgt);
	assumed = -1;
	bps = netp_resolve_speed("__no_such_iface__", &assumed);
	INTP_EXPECT(bps > 0);
	INTP_EXPECT_EQ(assumed, 1);
}

static void expect_target(pid_t opt_pid, pid_t *pids, int n, long want_pid)
{
	struct intp_options opts = {0};
	struct intp_core_extras ex = {0};
	struct intp_output_target ot;
	struct intp_ctx *ctx = NULL;

	if (opt_pid > 0) {
		opts.target.kind = INTP_TARGET_PID;
		opts.target.pid = opt_pid;
	}
	ex.engine = INTP_ENGINE_STABLE;
	ex.pids = pids;
	ex.n_pids = n;
	INTP_EXPECT_EQ(intp_core_open_ex(&opts, &ex, &ctx), 0);
	if (!ctx)
		return;
	INTP_EXPECT_EQ(intp_core_output_target(&ot), 0);
	INTP_EXPECT_STREQ(ot.kind, "pid");
	INTP_EXPECT_EQ(ot.pid, want_pid);
	intp_close(ctx);
}

static void test_pid_list_label(void)
{
	pid_t pids[2] = {getpid(), getppid()};

	expect_target(0, pids, 1, (long)pids[0]);
	expect_target(0, pids, 2, 0);
	/* The list replaces -p, so the output must not name that pid. */
	expect_target(pids[1], pids, 1, (long)pids[0]);
	expect_target(pids[0], pids, 2, 0);
}

static int open_target(enum intp_target_kind kind, pid_t pid, const char *path,
		       const char *tap)
{
	struct intp_options opts = {.experimental = true};
	struct intp_ctx *ctx = NULL;

	opts.target.kind = kind;
	if (kind == INTP_TARGET_PID)
		opts.target.pid = pid;
	else
		opts.target.cgroup_path = path;
	opts.target.tap_iface = tap;

	int rc = intp_open(&opts, &ctx);

	if (ctx)
		intp_close(ctx);
	return rc;
}

static void test_missing_target(void)
{
	char path[1024];
	pid_t gone = fork();

	if (gone == 0)
		_exit(0);
	INTP_EXPECT(gone > 0);
	waitpid(gone, NULL, 0);

	INTP_EXPECT_EQ(open_target(INTP_TARGET_PID, getpid(), NULL, NULL), 0);
	INTP_EXPECT_EQ(open_target(INTP_TARGET_PID, gone, NULL, NULL), -ESRCH);
	INTP_EXPECT_EQ(open_target(INTP_TARGET_CGROUP, 0, "/nonexistent", NULL),
		       -ENOENT);
	/* A directory, but not a cgroup. */
	INTP_EXPECT_EQ(open_target(INTP_TARGET_CGROUP, 0, "/", NULL), -ENOENT);
	memset(path, 'x', sizeof(path) - 1);
	path[0] = '/';
	path[sizeof(path) - 1] = '\0';
	INTP_EXPECT_EQ(open_target(INTP_TARGET_CGROUP, 0, path, NULL),
		       -ENAMETOOLONG);
	INTP_EXPECT_EQ(open_target(INTP_TARGET_VM, 0, NULL, "no-such-tap"),
		       -ENODEV);

	/* In a list, only the processes that exist are kept. */
	pid_t pids[2] = {gone, getpid()};
	struct intp_options opts = {0};
	struct intp_core_extras ex = {.pids = pids, .n_pids = 1};
	struct intp_ctx *ctx = NULL;

	INTP_EXPECT_EQ(intp_core_open_ex(&opts, &ex, &ctx), -ESRCH);
	expect_target(0, pids, 2, (long)getpid());
}

/* In the /proc of another PID namespace intp has another ID, or none when that
 * is one below its own. */
static void test_foreign_proc(void)
{
	char top[] = "/tmp/intp-proc-XXXXXX", proc[64], self[80];
	char id[16];
	pid_t me = getpid();
	struct intp_options opts = {0};
	struct intp_core_extras ex = {.pids = &me, .n_pids = 1};
	struct intp_ctx *ctx = NULL;

	INTP_EXPECT_NOT_NULL(mkdtemp(top));
	snprintf(proc, sizeof(proc), "%s/proc", top);
	snprintf(self, sizeof(self), "%s/self", proc);
	INTP_EXPECT_EQ(mkdir(proc, 0755), 0);
	procutil_set_root(top);
	INTP_EXPECT(!procutil_is_foreign()); /* no /proc at all */

	/* No link that readlink() can read, as in the /proc of a namespace
	 * below, also when that shows only the processes (subset=pid). */
	fclose(fopen(self, "w"));
	INTP_EXPECT(procutil_is_foreign());
	unlink(self);
	snprintf(id, sizeof(id), "%d", (int)me);
	INTP_EXPECT_EQ(symlink(id, self), 0);
	INTP_EXPECT(!procutil_is_foreign());
	unlink(self);
	snprintf(id, sizeof(id), "%d", (int)me + 1);
	INTP_EXPECT_EQ(symlink(id, self), 0);
	INTP_EXPECT_EQ(open_target(INTP_TARGET_PID, me, NULL, NULL), -EREMOTE);
	INTP_EXPECT_EQ(open_target(INTP_TARGET_CGROUP, 0, "/", NULL), -EREMOTE);
	INTP_EXPECT_EQ(intp_core_open_ex(&opts, &ex, &ctx), -EREMOTE);
	/* The whole host has no need for them. */
	ex.n_pids = 0;
	INTP_EXPECT_EQ(intp_core_open_ex(&opts, &ex, &ctx), 0);
	intp_close(ctx);
	procutil_set_root("");

	unlink(self);
	rmdir(proc);
	INTP_EXPECT_EQ(rmdir(top), 0);
}

static pthread_barrier_t g_named;

static void *thread_id(void *arg)
{
	*(pid_t *)arg = (pid_t)syscall(SYS_gettid);
	pthread_barrier_wait(&g_named); /* the ID is known */
	pthread_barrier_wait(&g_named); /* the test is over */
	return NULL;
}

/* The same process three times, once by the ID of a thread. */
static void test_process_counts_once(void)
{
	pid_t pids[3] = {getpid(), 0, getpid()};
	struct intp_options opts = {0};
	struct intp_core_extras ex = {.pids = pids, .n_pids = 3};
	struct intp_ctx *ctx = NULL;
	pthread_t th;

	pthread_barrier_init(&g_named, NULL, 2);
	INTP_EXPECT_EQ(pthread_create(&th, NULL, thread_id, &pids[1]), 0);
	pthread_barrier_wait(&g_named);
	INTP_EXPECT(pids[1] != getpid());
	INTP_EXPECT_EQ(intp_core_open_ex(&opts, &ex, &ctx), 0);
	INTP_EXPECT_EQ(intp_core_target_get()->n_pids, 1);
	INTP_EXPECT_EQ(intp_core_target_get()->pids[0], getpid());
	intp_close(ctx);
	pthread_barrier_wait(&g_named);
	pthread_join(th, NULL);
	pthread_barrier_destroy(&g_named);
}

/* netp of a virtual machine is the traffic of its tap. A backend that counts
 * the host does not stand in for it, even when it is forced. */
static void test_vm_netp(void)
{
	static const char *const host[] = {"sysfs", "procfs"};
	struct intp_options opts = {.experimental = true};

	opts.target.kind = INTP_TARGET_VM;
	opts.target.tap_iface = "lo";
	for (size_t i = 0; i < 2; i++) {
		struct intp_core_force force = {.metric = "netp",
						.backend_id = host[i]};
		struct intp_core_extras ex = {.forces = &force, .n_forces = 1};
		struct intp_ctx *ctx = NULL;

		INTP_EXPECT_EQ(intp_core_open_ex(&opts, &ex, &ctx), 0);
		for (size_t m = 0; m < INTP_CORE_METRICS_COUNT; m++) {
			const struct intp_core_backend *b = ctx->sel[m].active;

			if (b && strcmp(b->metric, "netp") == 0)
				INTP_EXPECT(strcmp(b->id, host[i]) != 0);
		}
		intp_close(ctx);
	}
}

/* A service restarts while a backend starts: the first `restarts` times, the
 * cgroup of the target goes, and another one takes its place unless `ends`.
 * A file system may give a new directory the inode number of one that was
 * removed, which the kernel does not do for cgroups, so all of them stay. */
static char dir[] = "/tmp/intp-target-XXXXXX";
static char cg[64];
static int cgroups, starts, restarts;
static bool ends;

static void make_cgroup(pid_t member)
{
	char p[96];

	snprintf(p, sizeof(p), "%s/cgroup.procs", cg);
	INTP_EXPECT_EQ(mkdir(cg, 0755), 0);

	FILE *f = fopen(p, "w");

	INTP_EXPECT_NOT_NULL(f);
	if (!f)
		return;
	fprintf(f, "%d\n", (int)member);
	fclose(f);
}

static void take_away(void)
{
	char old[96];

	snprintf(old, sizeof(old), "%s/%d", dir, cgroups++);
	INTP_EXPECT_EQ(rename(cg, old), 0);
}

static int restart_probe(void)
{
	return restarts > 0 ? 0 : -1;
}

static int restart_init(void)
{
	if (starts++ < restarts) {
		take_away();
		if (!ends)
			make_cgroup(1);
	}
	return 0;
}

static int restart_read(struct intp_core_sample *out, double sec)
{
	out->value = sec;
	return 0;
}

static const struct intp_core_backend restart = {
	.metric = "mbw",
	.id = "restart",
	.description = "test backend that restarts the target",
	.priority = INTP_PRIORITY_HIGHEST,
	.probe = restart_probe,
	.init = restart_init,
	.read = restart_read,
};

INTP_BACKEND_REGISTER(restart);

static void test_restart(void)
{
	struct intp_options opts = {0};
	struct intp_core_extras ex = {.engine = INTP_ENGINE_STABLE};
	struct intp_ctx *ctx = NULL;

	INTP_EXPECT_NOT_NULL(mkdtemp(dir));
	snprintf(cg, sizeof(cg), "%s/target", dir);
	opts.target.kind = INTP_TARGET_CGROUP;
	opts.target.cgroup_path = cg;

	/* Everything is opened for the cgroup that is there at the end. */
	make_cgroup(getpid());
	restarts = 2;
	INTP_EXPECT_EQ(intp_core_open_ex(&opts, &ex, &ctx), 0);
	INTP_EXPECT_EQ(starts, 3);
	INTP_EXPECT_EQ(intp_core_target_get()->n_pids, 1);
	INTP_EXPECT_EQ(intp_core_target_get()->pids[0], 1);
	intp_close(ctx);

	/* One that does not come back is refused, as before intp opened. */
	ctx = NULL;
	starts = 0;
	ends = true;
	INTP_EXPECT_EQ(intp_core_open_ex(&opts, &ex, &ctx), -ENOENT);
	INTP_EXPECT_EQ(starts, 1);
	INTP_EXPECT(ctx == NULL);

	/* One that never stays does not hold up intp for ever. */
	make_cgroup(getpid());
	starts = 0;
	restarts = 1000;
	ends = false;
	INTP_EXPECT_EQ(intp_core_open_ex(&opts, &ex, &ctx), -ESTALE);
	INTP_EXPECT(starts < restarts);
	INTP_EXPECT(ctx == NULL);
	restarts = 0;

	take_away();
	while (cgroups-- > 0) {
		char p[128];

		snprintf(p, sizeof(p), "%s/%d/cgroup.procs", dir, cgroups);
		unlink(p);
		*strrchr(p, '/') = '\0';
		INTP_EXPECT_EQ(rmdir(p), 0);
	}
	INTP_EXPECT_EQ(rmdir(dir), 0);
}

int main(void)
{
	INTP_TEST_BEGIN("target-parsing");
	test_parse_pid_list();
	test_find_pids_by_comm();
	test_nic_speed_override();
	test_pid_list_label();
	test_missing_target();
	test_foreign_proc();
	test_process_counts_once();
	test_vm_netp();
	test_restart();
	return INTP_TEST_END();
}
