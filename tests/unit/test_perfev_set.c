/* SPDX-License-Identifier: MIT */
/*
 * test_perfev_set.c — the counters of a target: which ones are opened, and
 * what the backends read from them when the PMU does not have room for all.
 *
 * Neither needs a PMU. A pipe with the three words of a reading stands for a
 * counter, and a function of the test opens the pairs.
 */

#include <sys/stat.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../src/backends/common/perfev.h"
#include "../../src/backends/common/procutil.h"
#include "intp_test.h"

/* ---- reading ------------------------------------------------------------ */

#define N 3

static int wr[N]; /* the writing ends of the pipes */

static void count(int i, uint64_t value, uint64_t enabled, uint64_t running)
{
	struct perfev_count c = {value, enabled, running};

	INTP_EXPECT_EQ(write(wr[i], &c, sizeof(c)), (ssize_t)sizeof(c));
}

/* What the set reads, or -1. */
static double events(struct perfev_set *s)
{
	double v;

	if (perfev_set_read(s, &v) != 0)
		return -1;
	perfev_set_advance(s);
	return v;
}

#define EXPECT_EVENTS(s, want)                                                \
	do {                                                                  \
		double got_ = events(s);                                      \
                                                                              \
		if (!(fabs(got_ - (want)) < 1e-6))                            \
			INTP_FAIL_("reads %g, not %g", got_, (double)(want)); \
	} while (0)

static void test_read(void)
{
	struct perfev_set s;

	INTP_EXPECT_EQ(perfev_set_alloc(&s, N + 1), 0);
	for (int i = 0; i < N; i++) {
		int p[2];

		INTP_EXPECT_EQ(pipe2(p, O_NONBLOCK | O_CLOEXEC), 0);
		s.v[i].fd = p[0];
		wr[i] = p[1];
	}
	INTP_EXPECT_EQ(s.v[N].fd, -1);

	/* Without its first reading there is no baseline. */
	INTP_EXPECT_EQ(perfev_set_start(&s), -1);
	count(0, 1000, 50, 50);
	count(1, 1000, 50, 20);
	count(2, 0, 0, 0);
	INTP_EXPECT_EQ(perfev_set_start(&s), 0);

	/* The whole time on the PMU, half of it, and nothing to count. What a
	 * counter missed before the baseline does not matter. */
	count(0, 1010, 60, 60);
	count(1, 1010, 60, 25);
	count(2, 0, 0, 0);
	EXPECT_EVENTS(&s, 10 + 20);

	/* The thread of the third one ran, but the kernel gave the counter no
	 * turn: as many events as in the time of the others. */
	count(0, 1020, 70, 70);
	count(1, 1015, 70, 30);
	count(2, 0, 10, 0);
	EXPECT_EVENTS(&s, (10 + 10) * 1.5);

	/* No turn for any of them is not a 0, and the next value covers it. */
	count(0, 1020, 80, 70);
	count(1, 1015, 80, 30);
	count(2, 0, 10, 0);
	EXPECT_EVENTS(&s, -1);
	count(0, 1030, 90, 80);
	count(1, 1015, 90, 40);
	count(2, 0, 10, 0);
	EXPECT_EVENTS(&s, 20);

	/* Nor is one that cannot be read. */
	count(0, 1040, 100, 90);
	EXPECT_EVENTS(&s, -1);
	count(0, 1050, 110, 100);
	count(1, 1015, 110, 60);
	count(2, 0, 10, 0);
	EXPECT_EVENTS(&s, 20);

	/* Nothing ran. */
	count(0, 1050, 110, 100);
	count(1, 1015, 110, 60);
	count(2, 0, 10, 0);
	EXPECT_EVENTS(&s, 0);

	/* The counter of a cgroup can count while its times stand still. Its
	 * events are taken as they are, or with the share of the time that the
	 * others were on the PMU. */
	count(0, 1057, 110, 100);
	count(1, 1015, 110, 60);
	count(2, 3, 10, 0);
	EXPECT_EVENTS(&s, 7 + 3);
	count(0, 1067, 120, 110);
	count(1, 1015, 110, 60);
	count(2, 7, 10, 0);
	EXPECT_EVENTS(&s, 10 + 4);
	count(0, 1077, 140, 120);
	count(1, 1015, 110, 60);
	count(2, 12, 10, 0);
	EXPECT_EVENTS(&s, 20 + 5 * 2);

	/* And then start with the time since the boot of the machine. */
	count(0, 1087, 150, 130);
	count(1, 1015, 110, 60);
	count(2, 16, 1000010, 1000000);
	EXPECT_EVENTS(&s, 10 + 4);

	for (int i = 0; i < N; i++)
		close(wr[i]);
	perfev_set_free(&s);
	INTP_EXPECT(!s.v && s.n == 0);
}

/* ---- opening ------------------------------------------------------------ */

static char root[] = "/tmp/intp-perfev-XXXXXX";

static struct {
	int calls;
	pid_t pid[8];
	int cpu;
	int fail_pid, fail_errno; /* the pair of this pid does not open */
	int arch_pid;		  /* the one of this pid is of that family */
	int last_loads;
	int births; /* so many of the first calls see a thread start */
} opened;

static void put_threads(const char *list);

static int open_pair(pid_t pid, int cpu, int *fd_loads, int *fd_misses)
{
	if (opened.calls < 8)
		opened.pid[opened.calls] = pid;
	if (opened.calls < opened.births) {
		char list[32];

		snprintf(list, sizeof(list), "10\n%d\n", 20 + opened.calls);
		put_threads(list);
	}
	opened.calls++;
	opened.cpu = cpu;
	*fd_loads = *fd_misses = -1;
	if (pid == opened.fail_pid) {
		errno = opened.fail_errno;
		return -1;
	}
	*fd_loads = open("/dev/null", O_RDONLY | O_CLOEXEC);
	*fd_misses = open("/dev/null", O_RDONLY | O_CLOEXEC);
	opened.last_loads = *fd_loads;
	return pid == opened.arch_pid ? PERFEV_LLC_ARCH : PERFEV_LLC_LL;
}

static int is_open(int fd)
{
	return fcntl(fd, F_GETFD) >= 0;
}

static void put_threads(const char *list)
{
	char p[64];

	snprintf(p, sizeof(p), "%s/cgroup.threads", root);

	FILE *f = fopen(p, "w");

	INTP_EXPECT(f != NULL);
	if (f) {
		fputs(list, f);
		fclose(f);
	}
}

static void test_open_threads(void)
{
	struct perfev_set loads = {0}, misses = {0};

	put_threads("10\n11\n12\n");

	/* One pair per thread, on any CPU. */
	memset(&opened, 0, sizeof(opened));
	INTP_EXPECT_EQ(perfev_open_target(NULL, 0, root, open_pair, &loads,
					  &misses),
		       PERFEV_LLC_LL);
	INTP_EXPECT_EQ(opened.calls, 3);
	INTP_EXPECT_EQ(opened.pid[2], 12);
	INTP_EXPECT_EQ(opened.cpu, -1);
	INTP_EXPECT_EQ(loads.n, 3);
	INTP_EXPECT_EQ(misses.n, 3);
	INTP_EXPECT(is_open(loads.v[2].fd) && is_open(misses.v[2].fd));

	int fd = misses.v[0].fd;

	perfev_set_free(&loads);
	perfev_set_free(&misses);
	INTP_EXPECT(!is_open(fd));

	/* A thread that ended leaves a free place. One of the pairs is of the
	 * other family, and the loads are not wanted. */
	opened.fail_pid = 11;
	opened.fail_errno = ESRCH;
	opened.arch_pid = 12;
	INTP_EXPECT_EQ(perfev_open_target(NULL, 0, root, open_pair, NULL,
					  &misses),
		       PERFEV_LLC_ARCH);
	INTP_EXPECT_EQ(misses.n, 3);
	INTP_EXPECT_EQ(misses.v[1].fd, -1);
	INTP_EXPECT(is_open(misses.v[2].fd));
	INTP_EXPECT(opened.last_loads != misses.v[2].fd &&
		    !is_open(opened.last_loads));
	perfev_set_free(&misses);

	/* Any other failure leaves nothing open, and says why. */
	opened.fail_pid = 12;
	opened.fail_errno = EMFILE;
	INTP_EXPECT_EQ(perfev_open_target(NULL, 0, root, open_pair, &loads,
					  &misses),
		       -1);
	INTP_EXPECT_EQ(errno, EMFILE);
	INTP_EXPECT(!is_open(opened.last_loads));
	INTP_EXPECT(!loads.v && !misses.v);

	/* No thread is left. */
	put_threads("12\n");
	opened.fail_errno = ESRCH;
	INTP_EXPECT_EQ(perfev_open_target(NULL, 0, root, open_pair, &loads,
					  &misses),
		       -1);
	INTP_EXPECT_EQ(errno, ESRCH);
	put_threads("");
	errno = 0;
	INTP_EXPECT_EQ(perfev_open_target(NULL, 0, root, open_pair, &loads,
					  &misses),
		       -1);
	INTP_EXPECT_EQ(errno, ESRCH);
}

/* The lowest number that is free: a file that stays open takes it. */
static int free_fd(void)
{
	int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);

	close(fd);
	return fd;
}

/* A thread that starts while the pairs open may have been started before the
 * pair of its parent was there to count it. */
static void test_open_again(void)
{
	struct perfev_set loads = {0}, misses = {0};
	int first = free_fd();

	put_threads("10\n");
	memset(&opened, 0, sizeof(opened));
	opened.births = 1;
	INTP_EXPECT_EQ(perfev_open_target(NULL, 0, root, open_pair, &loads,
					  &misses),
		       PERFEV_LLC_LL);
	INTP_EXPECT_EQ(opened.calls, 1 + 2);
	INTP_EXPECT_EQ(opened.pid[2], 20);
	INTP_EXPECT_EQ(loads.n, 2);
	INTP_EXPECT_EQ(misses.n, 2);
	INTP_EXPECT(is_open(loads.v[1].fd) && is_open(misses.v[1].fd));
	perfev_set_free(&loads);
	perfev_set_free(&misses);
	INTP_EXPECT_EQ(free_fd(), first);

	/* One that always starts another: what is open in the end is kept. */
	put_threads("10\n");
	memset(&opened, 0, sizeof(opened));
	opened.births = 1000;
	INTP_EXPECT_EQ(perfev_open_target(NULL, 0, root, open_pair, NULL,
					  &misses),
		       PERFEV_LLC_LL);
	INTP_EXPECT_EQ(opened.calls, 1 + 7 * 2);
	INTP_EXPECT_EQ(misses.n, 2);
	INTP_EXPECT(is_open(misses.v[0].fd) && is_open(misses.v[1].fd));
	perfev_set_free(&misses);
	INTP_EXPECT_EQ(free_fd(), first);
}

/* The threads of the target have ended, and others have come. */
static void test_left_behind(void)
{
	struct perfev_set misses = {0};
	pid_t gone = fork();
	char list[32];

	if (gone == 0)
		_exit(0);
	INTP_EXPECT(gone > 0 && waitpid(gone, NULL, 0) == gone);
	snprintf(list, sizeof(list), "%d\n", (int)gone);
	put_threads(list);
	memset(&opened, 0, sizeof(opened));
	INTP_EXPECT_EQ(perfev_open_target(NULL, 0, root, open_pair, NULL,
					  &misses),
		       PERFEV_LLC_LL);
	put_threads("");
	INTP_EXPECT(!perfev_set_left_behind(&misses, root));
	snprintf(list, sizeof(list), "%d\n", (int)getpid());
	put_threads(list);
	INTP_EXPECT(perfev_set_left_behind(&misses, root));
	INTP_EXPECT(!perfev_set_left_behind(&misses, NULL));
	perfev_set_free(&misses);

	/* One of them is still there. */
	INTP_EXPECT_EQ(perfev_open_target(NULL, 0, root, open_pair, NULL,
					  &misses),
		       PERFEV_LLC_LL);
	INTP_EXPECT(!perfev_set_left_behind(&misses, root));
	perfev_set_free(&misses);

	/* The counter of a CPU has no thread. */
	INTP_EXPECT_EQ(perfev_open_target(NULL, 0, NULL, open_pair, NULL,
					  &misses),
		       PERFEV_LLC_LL);
	INTP_EXPECT(!perfev_set_left_behind(&misses, root));
	perfev_set_free(&misses);
}

static void test_open_system(void)
{
	struct perfev_set loads = {0}, misses = {0};
	int *cpus, n = perfev_online_cpus(&cpus);

	memset(&opened, 0, sizeof(opened));
	INTP_EXPECT_EQ(perfev_open_target(NULL, 0, NULL, open_pair, &loads,
					  &misses),
		       PERFEV_LLC_LL);
	INTP_EXPECT_EQ(opened.calls, n);
	INTP_EXPECT_EQ(opened.pid[0], -1);
	INTP_EXPECT_EQ(opened.cpu, cpus[n - 1]);
	INTP_EXPECT_EQ(misses.n, n);
	perfev_set_free(&loads);
	perfev_set_free(&misses);
	free(cpus);

	/* No CPU may be counted. */
	opened.fail_pid = -1;
	opened.fail_errno = EACCES;
	INTP_EXPECT_EQ(perfev_open_target(NULL, 0, NULL, open_pair, &loads,
					  &misses),
		       -1);
	INTP_EXPECT_EQ(errno, EACCES);
}

/* A pipe in the place of the only counter of the set: the test says what it
 * reads. */
static void replace_counter(struct perfev_set *s)
{
	int p[2];

	INTP_EXPECT_EQ(s->n, 1);
	INTP_EXPECT_EQ(pipe2(p, O_NONBLOCK | O_CLOEXEC), 0);
	perfev_close(s->v[0].fd);
	perfev_close(s->v[0].clock_fd);
	s->v[0].fd = p[0];
	s->v[0].clock_fd = -1;
	wr[0] = p[1];
}

/* A child ended while its counter waited for a turn on the PMU. The time that
 * it had been waiting is not in that of the counter. */
static void test_clock(void)
{
	struct perfev_set s;
	int p[2];

	INTP_EXPECT_EQ(perfev_set_alloc(&s, 1), 0);
	replace_counter(&s);
	INTP_EXPECT_EQ(pipe2(p, O_NONBLOCK | O_CLOEXEC), 0);
	s.v[0].clock_fd = p[0];
	wr[1] = p[1];
	count(0, 0, 0, 0);
	count(1, 0, 10, 10);
	INTP_EXPECT_EQ(perfev_set_start(&s), 0);
	count(0, 100, 50, 50);
	count(1, 0, 110, 110);
	EXPECT_EVENTS(&s, 200);
	/* It does not wait. */
	count(0, 200, 150, 150);
	count(1, 0, 210, 210);
	EXPECT_EVENTS(&s, 100);
	/* There is no reading without the clock. */
	count(0, 300, 250, 250);
	EXPECT_EVENTS(&s, -1);
	close(wr[0]);
	close(wr[1]);
	perfev_set_free(&s);
}

int main(void)
{
	INTP_TEST_BEGIN("backends/perfev-set");

	if (!mkdtemp(root)) {
		INTP_EXPECT(0 && "mkdtemp failed");
		return INTP_TEST_END();
	}
	test_read();
	test_open_threads();
	test_open_again();
	test_left_behind();
	test_clock();
	test_open_system();

	char p[64];

	snprintf(p, sizeof(p), "%s/cgroup.threads", root);
	(void)unlink(p);
	(void)rmdir(root);
	return INTP_TEST_END();
}
