/* SPDX-License-Identifier: MIT */
/*
 * test_dispatcher.c — sampling pipeline: ratio conversion, frozen
 * metric order, unavailable metrics carried as INTP_VALUE_NONE, the
 * first interval, the end of a target process or cgroup, and the
 * sample-buffer append helpers.
 */

#include <sys/stat.h>
#include <sys/wait.h>

#include <errno.h>
#include <math.h>
#include <signal.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../../src/backends/common/procutil.h"
#include "../../src/core/core.h"
#include "intp_test.h"

/* A deterministic backend for "mbw" so the dispatcher has a known
 * value to publish (50% → 0.5 ratio). */
static int fifty_probe(void)
{
	return 0;
}

static int fifty_init(void)
{
	return 0;
}

static int fifty_read(struct intp_core_sample *out, double interval_sec)
{
	(void)interval_sec;
	out->value = 50.0;
	out->status = INTP_CORE_OK;
	out->backend_id = "fake_fifty";
	out->note = NULL;
	return 0;
}

static void fifty_cleanup(void)
{
}

static const struct intp_core_backend fake_fifty = {
	.metric = "mbw",
	.id = "fake_fifty",
	.description = "test backend returning 50%",
	.model = "test",
	.scope = "system",
	.requires = "always available",
	.priority = INTP_PRIORITY_HIGHEST,
	.probe = fifty_probe,
	.init = fifty_init,
	.read = fifty_read,
	.cleanup = fifty_cleanup,
};

INTP_BACKEND_REGISTER(fake_fifty);

/* A backend for "llcocc" that works as the real ones do: it returns what
 * accrued since it last took its baseline. Here that is time, so the value
 * is 10% whatever the sample covers. It can fail, or start over. */
static double accrual_prev;
static int accrual_fail;   /* so many readings from now on */
static int accrual_rebase; /* at the next one */
static int accrual_slow;   /* the next one takes so many ms */
static int accrual_steady; /* and every other one so many */
static double accrual_end; /* of the last one */

static void pass_ms(int ms)
{
	struct timespec t = {.tv_nsec = ms * 1000000L};

	nanosleep(&t, NULL);
}

static int accrual_init(void)
{
	accrual_prev = intp_core_now();
	return 0;
}

static int accrual_read(struct intp_core_sample *out, double interval_sec)
{
	if (accrual_fail > 0) {
		accrual_fail--;
		return -1;
	}

	double now = intp_core_now();
	double sec = now - accrual_prev;

	accrual_prev = now;
	if (accrual_rebase) {
		accrual_rebase = 0;
		return INTP_CORE_REBASED;
	}
	pass_ms(accrual_slow ? accrual_slow : accrual_steady);
	accrual_slow = 0;
	accrual_end = intp_core_now();
	out->value = 10.0 * sec / interval_sec;
	out->status = INTP_CORE_OK;
	out->backend_id = "fake_accrual";
	out->note = NULL;
	return 0;
}

static const struct intp_core_backend fake_accrual = {
	.metric = "llcocc",
	.id = "fake_accrual",
	.description = "test backend returning the time since its last read",
	.model = "test",
	.scope = "system",
	.requires = "always available",
	.priority = INTP_PRIORITY_HIGHEST,
	.probe = fifty_probe,
	.init = accrual_init,
	.read = accrual_read,
	.cleanup = fifty_cleanup,
};

INTP_BACKEND_REGISTER(fake_accrual);

/* Take a sample. The value of fake_accrual in it, 0 when it has none, or -1
 * when there is no sample. */
static double accrual_sample(struct intp_ctx *ctx)
{
	struct intp_sample s;

	if (intp_sample(ctx, &s) != 0)
		return -1;

	const struct intp_metric_value *v =
		intp_sample_find(&s, INTP_METRIC_LLCOCC);

	return v ? v->d : 0;
}

/* When the next sample is due. */
static double due(const struct intp_ctx *ctx)
{
	return (double)ctx->next_deadline.tv_sec +
	       (double)ctx->next_deadline.tv_nsec / 1e9;
}

static int reads_ten_percent(struct intp_ctx *ctx)
{
	double v = accrual_sample(ctx);

	return v > 0.05 && v < 0.2;
}

static int reads_nothing(struct intp_ctx *ctx, int samples)
{
	int ok = 1;

	while (samples-- > 0)
		ok &= accrual_sample(ctx) == 0;
	return ok;
}

/* Whether the sample has a value of the target (cpu), and one of the whole host
 * (mbw); and what the outputs are told of the target. */
static int has(const struct intp_sample *s, int cpu, int mbw)
{
	return !intp_sample_find(s, INTP_METRIC_CPU) == !cpu &&
	       !intp_sample_find(s, INTP_METRIC_MBW) == !mbw;
}

static int target_up(void)
{
	struct intp_output_target ot;

	intp_core_output_target(&ot);
	return ot.up;
}

/* What the outputs are told of the metric: its backend, what the values are of,
 * and whether 100 % is a guess. "" when nothing measures it. */
static const char *origin(const char *metric)
{
	struct intp_core_origin o;
	static char text[128];
	int rc;

	text[0] = '\0';
	for (size_t i = 0; (rc = intp_core_origin(i, &o)) >= 0; i++)
		if (rc > 0 && strcmp(o.metric, metric) == 0)
			snprintf(text, sizeof(text), "%s %s %d", o.backend,
				 o.scope, o.guess);
	return text;
}

static pid_t sleeping_child(void)
{
	pid_t pid = fork();

	if (pid == 0) {
		pause();
		_exit(0);
	}
	return pid;
}

/* No metric looks for the ID of a process that is gone, which another program
 * can get. Nobody gets that of one that nobody has waited for. */
static void test_target_ends(void)
{
	pid_t pids[] = {sleeping_child(), sleeping_child()};
	struct intp_core_extras extras = {
		.pids = pids,
		.n_pids = 2,
		.mem_bw_max_bps_override = 1000,
	};
	struct intp_options opts = {.interval_ms = 20};
	struct intp_ctx *ctx = NULL;
	struct intp_sample s;

	INTP_EXPECT_EQ(intp_core_open_ex(&opts, &extras, &ctx), 0);
	INTP_EXPECT_EQ(intp_sample(ctx, &s), 0);

	const pid_t *now = intp_core_target_get()->pids;

	INTP_EXPECT(now[0] == pids[0] && now[1] == pids[1]);
	INTP_EXPECT(has(&s, 1, 1));
	INTP_EXPECT_EQ(target_up(), 1);
	INTP_EXPECT_STREQ(origin(INTP_METRIC_CPU), "procfs_pid pid -1");
	INTP_EXPECT_STREQ(origin(INTP_METRIC_LLCOCC), "fake_accrual system -1");
	INTP_EXPECT_STREQ(origin(INTP_METRIC_MBW), "fake_fifty system 0");

	siginfo_t ended;

	kill(pids[1], SIGKILL);
	waitid(P_PID, (id_t)pids[1], &ended, WEXITED | WNOWAIT);
	INTP_EXPECT_EQ(intp_sample(ctx, &s), 0);
	INTP_EXPECT(now[1] == pids[1]);
	waitpid(pids[1], NULL, 0);

	/* A cgroup goes on without the processes that it had at the start. */
	ctx->target.cgroup_path = "/x";
	INTP_EXPECT_EQ(intp_sample(ctx, &s), 0);
	INTP_EXPECT(now[1] == pids[1]);
	ctx->target.cgroup_path = NULL;
	INTP_EXPECT_EQ(intp_sample(ctx, &s), 0);
	INTP_EXPECT(now[0] == pids[0] && now[1] == INTP_CORE_NO_PID);
	INTP_EXPECT_EQ(ctx->n_ended, 0);
	INTP_EXPECT_EQ(target_up(), 1);

	/* No call of a backend takes it for another process. */
	unsigned long long ns;

	INTP_EXPECT_EQ(procutil_process_cpu_ns(now[0], &ns), 0);
	INTP_EXPECT_EQ(procutil_process_cpu_ns(now[1], &ns), -1);
	INTP_EXPECT_EQ(kill(now[1], 0), -1);

	/* One of another user is there although it takes no signal. */
	ctx->target.pids[1] = 1;
	INTP_EXPECT_EQ(intp_sample(ctx, &s), 0);
	INTP_EXPECT_EQ(ctx->target.pids[1], 1);
	ctx->target.pids[1] = INTP_CORE_NO_PID;

	/* The sample in which the last one ends has what it did up to then. */
	kill(pids[0], SIGKILL);
	waitid(P_PID, (id_t)pids[0], &ended, WEXITED | WNOWAIT);
	INTP_EXPECT_EQ(intp_sample(ctx, &s), 0);
	INTP_EXPECT(ctx->n_ended == 2 && now[0] == pids[0]);
	INTP_EXPECT(has(&s, 1, 1));
	INTP_EXPECT_EQ(target_up(), 0);
	/* After it nothing is measured of them, which is not 0. What is of the
	 * whole host goes on. */
	INTP_EXPECT_EQ(intp_sample(ctx, &s), 0);
	INTP_EXPECT(has(&s, 0, 1));
	INTP_EXPECT_EQ(target_up(), 0);
	/* Also when intp has said that none is left. */
	waitpid(pids[0], NULL, 0);
	INTP_EXPECT_EQ(intp_sample(ctx, &s), 0);
	INTP_EXPECT(now[0] == INTP_CORE_NO_PID);
	INTP_EXPECT(has(&s, 0, 1));
	INTP_EXPECT_EQ(target_up(), 0);
	intp_close(ctx);

	/* Nor in the first sample, when they ended before it. */
	pids[0] = sleeping_child();
	extras.n_pids = 1;
	INTP_EXPECT_EQ(intp_core_open_ex(&opts, &extras, &ctx), 0);
	kill(pids[0], SIGKILL);
	waitid(P_PID, (id_t)pids[0], &ended, WEXITED | WNOWAIT);
	INTP_EXPECT_EQ(intp_sample(ctx, &s), 0);
	INTP_EXPECT(has(&s, 0, 1));
	INTP_EXPECT_EQ(target_up(), 0);
	waitpid(pids[0], NULL, 0);
	intp_close(ctx);
}

/* The cgroup of the target is removed, and created again. */
static void test_target_cgroup_goes(void)
{
	char dir[] = "/tmp/intp-test-dispatcher-XXXXXX";
	char procs[64], stat[64];
	struct intp_options opts = {
		.target = {.kind = INTP_TARGET_CGROUP, .cgroup_path = dir},
		.interval_ms = 20,
	};
	struct intp_ctx *ctx = NULL;
	struct intp_sample s;

	INTP_EXPECT_NOT_NULL(mkdtemp(dir));
	snprintf(procs, sizeof(procs), "%s/cgroup.procs", dir);
	snprintf(stat, sizeof(stat), "%s/cpu.stat", dir);
	for (int i = 0; i < 2; i++) {
		FILE *f = fopen(procs, "w");

		fclose(f);
		f = fopen(stat, "w");
		fputs("usage_usec 1000\n", f);
		fclose(f);
		if (!ctx)
			INTP_EXPECT_EQ(intp_open(&opts, &ctx), 0);
		/* It has no baseline yet in the first one after a pause. */
		INTP_EXPECT_EQ(intp_sample(ctx, &s), 0);
		INTP_EXPECT_EQ(intp_sample(ctx, &s), 0);
		INTP_EXPECT(has(&s, 1, 1));
		INTP_EXPECT_EQ(target_up(), 1);

		unlink(procs);
		unlink(stat);
		INTP_EXPECT_EQ(rmdir(dir), 0);
		INTP_EXPECT_EQ(intp_sample(ctx, &s), 0);
		INTP_EXPECT(has(&s, 0, 1));
		INTP_EXPECT_EQ(target_up(), 0);
		INTP_EXPECT_EQ(mkdir(dir, 0700), 0);
	}
	rmdir(dir);
	intp_close(ctx);
}

int main(void)
{
	INTP_TEST_BEGIN("core/dispatcher");

	/* --- sample buffer helpers --- */
	struct intp_sample_buffer buf = {0};

	INTP_EXPECT_EQ(intp_sample_append_double(&buf, "a.b", INTP_UNIT_RATIO,
						 0.25),
		       0);
	INTP_EXPECT_EQ(intp_sample_append_unavailable(&buf, "a.c"), 0);
	INTP_EXPECT_EQ((int)buf.len, 2);
	INTP_EXPECT_EQ((int)buf.vals[0].kind, (int)INTP_VALUE_DOUBLE);
	INTP_EXPECT_EQ((int)buf.vals[1].kind, (int)INTP_VALUE_NONE);

	/* Re-appending an existing name replaces, not duplicates. */
	INTP_EXPECT_EQ(intp_sample_append_double(&buf, "a.b", INTP_UNIT_RATIO,
						 0.75),
		       0);
	INTP_EXPECT_EQ((int)buf.len, 2);
	INTP_EXPECT(buf.vals[0].d > 0.74 && buf.vals[0].d < 0.76);

	/* What is not a finite number is no value. */
	INTP_EXPECT_EQ(intp_sample_append_double(&buf, "a.b", INTP_UNIT_RATIO,
						 -NAN),
		       0);
	INTP_EXPECT_EQ(intp_sample_append_double(&buf, "a.d", INTP_UNIT_RATIO,
						 INFINITY),
		       0);
	INTP_EXPECT_EQ((int)buf.len, 3);
	INTP_EXPECT_EQ((int)buf.vals[0].kind, (int)INTP_VALUE_NONE);
	INTP_EXPECT_EQ((int)buf.vals[2].kind, (int)INTP_VALUE_NONE);
	free(buf.vals);

	/* --- end-to-end sample through the dispatcher --- */
	/* nets is disabled so the unavailable->INTP_VALUE_NONE path is
	 * exercised deterministically on any host. The eBPF backends are
	 * disabled too: on a root + BTF host they probe successfully and
	 * win selection, which would back nets (ebpf_softirq) and cpu
	 * (ebpf_sched) and contradict the assertions below. An id that
	 * matches no registered backend (a -Dwith_ebpf=disabled build) is
	 * a harmless no-op. */
	const char *nets_off[] = {
		"nets:procfs_softirq",
		"nets:procfs_throughput",
		"ebpf_bytes",
		"ebpf_softirq",
		"ebpf_svctm",
		"ebpf_sched",
		NULL,
	};
	struct intp_options opts = {
		.interval_ms = 100, /* keep the test fast */
		.disabled_backends = nets_off,
	};
	struct intp_ctx *ctx = NULL;

	INTP_EXPECT_EQ(intp_open(&opts, &ctx), 0);

	/* The first sample covers one interval, whatever passed since the
	 * open: here ten intervals did. */
	struct timespec late = {.tv_sec = 1};
	struct intp_sample s;

	nanosleep(&late, NULL);
	INTP_EXPECT_EQ(intp_sample(ctx, &s), 0);

	const struct intp_metric_value *acc =
		intp_sample_find(&s, INTP_METRIC_LLCOCC);

	INTP_EXPECT_NOT_NULL(acc);
	INTP_EXPECT(acc->d > 0.09 && acc->d < 0.5);

	/* All seven core metrics appear, in the frozen order. */
	/* A plugin that is installed here adds its own. */
	INTP_EXPECT(s.values_len >= INTP_CORE_METRICS_COUNT);
	for (size_t i = 0; i < INTP_CORE_METRICS_COUNT; i++)
		INTP_EXPECT_STREQ(s.values[i].name, intp_core_metric_names[i]);

	/* mbw backed by the fake: 50% → ratio 0.5. */
	const struct intp_metric_value *mbw =
		intp_sample_find(&s, INTP_METRIC_MBW);

	INTP_EXPECT_NOT_NULL(mbw);
	INTP_EXPECT_EQ((int)mbw->kind, (int)INTP_VALUE_DOUBLE);
	INTP_EXPECT_EQ((int)mbw->unit, (int)INTP_UNIT_RATIO);
	INTP_EXPECT(mbw->d > 0.49 && mbw->d < 0.51);

	/* cpu backed by the real procfs backend: a valid ratio. */
	const struct intp_metric_value *cpu =
		intp_sample_find(&s, INTP_METRIC_CPU);

	INTP_EXPECT_NOT_NULL(cpu);
	INTP_EXPECT_EQ((int)cpu->kind, (int)INTP_VALUE_DOUBLE);
	INTP_EXPECT(cpu->d >= 0.0 && cpu->d <= 1.0);

	/* nets was operator-disabled: present in the array but NONE
	 * (and therefore invisible to intp_sample_find / JSONL). */
	const struct intp_metric_value *nets = NULL;

	for (size_t i = 0; i < s.values_len; i++) {
		if (strcmp(s.values[i].name, INTP_METRIC_NETS) == 0)
			nets = &s.values[i];
	}
	INTP_EXPECT_NOT_NULL(nets);
	INTP_EXPECT_EQ((int)nets->kind, (int)INTP_VALUE_NONE);
	INTP_EXPECT(intp_sample_find(&s, INTP_METRIC_NETS) == NULL);
	INTP_EXPECT(intp_sample_find(&s, "app.no.such") == NULL);

	/* host string is populated. */
	INTP_EXPECT_NOT_NULL(s.host);
	INTP_EXPECT(strlen(s.host) > 0);

	/* --- a value is the mean over the time it covers --- */
	/* The one after samples without a reading covers them too. */
	accrual_fail = 3;
	INTP_EXPECT(reads_nothing(ctx, 3));
	INTP_EXPECT(reads_ten_percent(ctx));

	/* Unless the counter started over: that sample has no value, and
	 * the next one covers one interval. */
	accrual_fail = 3;
	accrual_rebase = 1;
	INTP_EXPECT(reads_nothing(ctx, 4));
	INTP_EXPECT(reads_ten_percent(ctx));

	/* A program that is held up, or calls late, gets the mean as well.
	 * The next sample does not follow at once, to make up for those that
	 * it missed: it covers half an interval at least. */
	late = (struct timespec){.tv_nsec = 450 * 1000 * 1000};
	nanosleep(&late, NULL);

	double from = intp_core_now();

	INTP_EXPECT(reads_ten_percent(ctx));
	INTP_EXPECT(reads_ten_percent(ctx));
	INTP_EXPECT(intp_core_now() - from >= 0.05);

	/* Nor does it follow at once when a reading takes that long: the
	 * metrics read after it would cover next to no time. */
	accrual_slow = 150;
	INTP_EXPECT(reads_ten_percent(ctx));
	from = intp_core_now();
	INTP_EXPECT(reads_ten_percent(ctx));
	INTP_EXPECT(intp_core_now() - from >= 0.05);

	/* Or most of it. A busy machine can hold up the sample before that
	 * one as well, and then this says nothing. */
	for (int i = 0; i < 3; i++) {
		double at = due(ctx);

		(void)accrual_sample(ctx);

		int in_time = intp_core_now() - at < 0.02;

		accrual_slow = 80;
		(void)accrual_sample(ctx);
		INTP_EXPECT(!in_time || due(ctx) - accrual_end >= 0.05);
	}

	/* Where every sample takes more than half of it, none is left out:
	 * one that ends in time is followed by the next one. */
	accrual_steady = 60;
	(void)accrual_sample(ctx);
	for (int i = 0; i < 3; i++) {
		double at = due(ctx);

		(void)accrual_sample(ctx);
		INTP_EXPECT(intp_core_now() - at >= 0.1 ||
			    due(ctx) - at < 0.15);
	}
	accrual_steady = 0;

	INTP_EXPECT_EQ(target_up(), -1);
	intp_close(ctx);
	test_target_ends();
	test_target_cgroup_goes();

	return INTP_TEST_END();
}
