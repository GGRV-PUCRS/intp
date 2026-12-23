/* SPDX-License-Identifier: MIT */
/*
 * test_dispatcher.c — sampling pipeline: ratio conversion, frozen
 * metric order, unavailable metrics carried as INTP_VALUE_NONE, the
 * first interval, and the sample-buffer append helpers.
 */

#include <errno.h>
#include <math.h>
#include <string.h>
#include <time.h>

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
 * accrued since it was last read. Here that is time, 10% per interval. */
static struct timespec accrual_prev;

static int accrual_init(void)
{
	return clock_gettime(CLOCK_MONOTONIC, &accrual_prev);
}

static int accrual_read(struct intp_core_sample *out, double interval_sec)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	double sec = (double)(now.tv_sec - accrual_prev.tv_sec) +
		     (double)(now.tv_nsec - accrual_prev.tv_nsec) / 1e9;

	accrual_prev = now;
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
		"nets:procfs_softirq", "nets:procfs_throughput",
		"ebpf_bytes",	       "ebpf_softirq",
		"ebpf_svctm",	       "ebpf_sched",
		"ebpf_perf",	       NULL,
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
	INTP_EXPECT_EQ((int)s.values_len, INTP_CORE_METRICS_COUNT);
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

	/* host string is populated. */
	INTP_EXPECT_NOT_NULL(s.host);
	INTP_EXPECT(strlen(s.host) > 0);

	intp_close(ctx);

	return INTP_TEST_END();
}
