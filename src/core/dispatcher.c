/* SPDX-License-Identifier: MIT */
/*
 * dispatcher.c — the sampling loop: absolute-deadline cadence, per-
 * metric reads through the registry, sample buffer management.
 *
 * Cadence ported from across-intp:
 *   variants/v2.1-c-abi-cgroup/intp-hybrid.c @ 2e87b30fc762
 * (clock_nanosleep TIMER_ABSTIME with timespec_add_sec) so long runs
 * do not drift.
 *
 * Value semantics (ADR-0010): backends report percent [0,100] — the
 * engines' native unit, preserved verbatim from across-intp. The
 * public sample carries the seven core metrics as RATIO [0,1]
 * (value / 100), matching ADR-0002's JSONL example and the
 * `intp_<metric>_ratio` Prometheus naming. tsv-legacy-v1 multiplies
 * back by 100 at the sink. An unavailable metric is appended with
 * kind INTP_VALUE_NONE — sinks must omit it, never write 0.
 */

#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../backends/common/procutil.h"
#include "../plugins/portable-metrics/portable.h"
#include "core.h"
#include "plugin_loader.h"

static void timespec_add_ns(struct timespec *ts, int64_t ns)
{
	ns += ts->tv_nsec;
	ts->tv_sec += ns / 1000000000;
	ts->tv_nsec = ns % 1000000000;
}

/* Move the deadline that has just passed to the next one, a whole number of
 * intervals later. Those that intp was held up past are left out: samples
 * taken at once to make up for them would cover a few microseconds each.
 * The next one covers half an interval at least. */
static void advance_deadline(struct timespec *deadline, uint32_t interval_ms)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);

	int64_t interval = (int64_t)interval_ms * 1000000;
	int64_t late = (int64_t)(now.tv_sec - deadline->tv_sec) * 1000000000 +
		       (now.tv_nsec - deadline->tv_nsec);

	timespec_add_ns(deadline,
			((late + interval / 2) / interval + 1) * interval);
}

/* A metric that was opened again, or a reading that was held up, has its
 * baseline at the end of this sample, whose readings started at `began`.
 * Leave at least half an interval until the next one: over next to no time a
 * metric reads 0 or its maximum. Readings that always take long are no reason
 * to: those of the next sample come as late. */
static void leave_time(struct intp_ctx *ctx, double began)
{
	struct timespec now, *deadline = &ctx->next_deadline;
	double before = intp_core_reopened() ? 0.0 : ctx->readings_sec;

	ctx->readings_sec = intp_core_now() - began;
	clock_gettime(CLOCK_MONOTONIC, &now);

	int64_t interval = (int64_t)ctx->opts.interval_ms * 1000000;
	int64_t left = (int64_t)(deadline->tv_sec - now.tv_sec) * 1000000000 +
		       (deadline->tv_nsec - now.tv_nsec);

	if (left <= 0 || left + (int64_t)(before * 1e9) < interval / 2) {
		int64_t skipped = (interval / 2 - left) / interval + 1;

		timespec_add_ns(deadline, skipped * interval);
	}
}

int intp_core_buf_append(struct intp_sample_buffer *buf, const char *name,
			 enum intp_unit unit, enum intp_value_kind kind,
			 double d, int64_t i64, uint64_t u64)
{
	if (!buf || !name)
		return -EINVAL;

	/* As 0/0. Prometheus refuses the whole page for one "-nan". */
	if (kind == INTP_VALUE_DOUBLE && !isfinite(d))
		kind = INTP_VALUE_NONE;

	/* Replace an existing entry with the same name (one value per
	 * metric per tick). */
	struct intp_metric_value *slot = NULL;

	for (size_t i = 0; i < buf->len; i++) {
		if (buf->vals[i].name && strcmp(buf->vals[i].name, name) == 0) {
			slot = &buf->vals[i];
			break;
		}
	}
	if (!slot) {
		if (buf->len == buf->cap) {
			size_t ncap = buf->cap ? buf->cap * 2 : 16;
			struct intp_metric_value *nv =
				realloc(buf->vals, ncap * sizeof(*nv));

			if (!nv)
				return -ENOMEM;
			buf->vals = nv;
			buf->cap = ncap;
		}
		slot = &buf->vals[buf->len++];
		slot->name = name;
	}

	/* The name that is there stays: it lasts, while that of a plugin may
	 * be gone when its sample() returns. */
	slot->unit = unit;
	slot->kind = kind;
	switch (kind) {
	case INTP_VALUE_DOUBLE:
		slot->d = d;
		break;
	case INTP_VALUE_INT64:
		slot->i64 = i64;
		break;
	case INTP_VALUE_UINT64:
		slot->u64 = u64;
		break;
	case INTP_VALUE_NONE:
	default:
		slot->d = 0.0;
		break;
	}
	return 0;
}

/* See which processes of the target have ended. Returns whether all have. */
static bool processes_ended(struct intp_ctx *ctx)
{
	struct intp_core_target *t = &ctx->target;
	bool gone = false;

	/* Another program can get the ID of one that is gone. The backends get
	 * one that no process has. */
	for (int i = 0; i < t->n_pids; i++) {
		if (t->pids[i] == INTP_CORE_NO_PID ||
		    kill(t->pids[i], 0) == 0 || errno != ESRCH)
			continue;
		t->pids[i] = INTP_CORE_NO_PID;
		gone = true;
	}
	if (gone)
		intp_core_target_set(t);
	while (ctx->n_ended < t->n_pids &&
	       procutil_process_has_ended(t->pids[ctx->n_ended]))
		ctx->n_ended++;
	return t->n_pids > 0 && ctx->n_ended == t->n_pids;
}

/* See whether the target is still there, its cgroup or one of its processes,
 * and say so when it is not, once. */
static void look_at_target(struct intp_ctx *ctx)
{
	const char *gone = NULL;

	if (ctx->target.cgroup_path) {
		if (!intp_core_target_cgroup())
			gone = "the cgroup of the target is gone; what is "
			       "measured of it has no value until it is there "
			       "again";
	} else if (processes_ended(ctx)) {
		gone = "the target has ended; what it started is not measured "
		       "any more (--cgroup measures that, and a service that "
		       "restarts)";
	}
	if (gone && !ctx->told_gone) {
		fprintf(stderr, "intp: %s\n", gone);
		ctx->told_gone = true;
	}
	ctx->target_gone = gone != NULL;
}

/* Start the first interval now, for every metric at once. A backend takes
 * its baseline when it starts, but opening the counters of a process with
 * many threads takes a while, and a program may open the context long
 * before its first sample: that sample then covered more than an interval
 * and read high. The values read here are discarded. */
static void start_first_interval(struct intp_ctx *ctx)
{
	struct intp_core_sample s;
	double began = intp_core_now();

	intp_core_next_tick();
	for (size_t m = 0; m < INTP_CORE_METRICS_COUNT; m++)
		intp_core_read_metric(&ctx->sel[m], &s);
	if (ctx->portable_enabled)
		for (size_t i = 0; i < intp_portable_count(); i++)
			intp_portable_read(i, &s);
	look_at_target(ctx);

	/* The readings can take a while themselves. */
	ctx->readings_sec = intp_core_now() - began;
	clock_gettime(CLOCK_MONOTONIC, &ctx->next_deadline);
	timespec_add_ns(&ctx->next_deadline,
			(int64_t)ctx->opts.interval_ms * 1000000);
	ctx->deadline_armed = true;
}

/**
 * intp_core_sample — block until the next deadline, then read every
 * core metric in the frozen order (netp nets blk mbw llcmr llcocc cpu)
 * and publish the buffer through *out.
 */
int intp_core_sample(struct intp_ctx *ctx, struct intp_sample *out)
{
	if (!ctx || !out)
		return -EINVAL;
	if (ctx->n_active == 0)
		return -ENODEV;

	if (!ctx->deadline_armed)
		start_first_interval(ctx);

	int rc = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME,
				 &ctx->next_deadline, NULL);
	if (rc == EINTR)
		return -EINTR;
	if (rc != 0)
		return -rc;
	advance_deadline(&ctx->next_deadline, ctx->opts.interval_ms);
	intp_core_next_tick();

	double began = intp_core_now();

	/* Of processes that had all ended before this interval there is nothing
	 * to measure, which is not 0. When they ended in it, the values are of
	 * the time up to then. A cgroup can come back: its backends see to
	 * that. */
	const bool ended = ctx->target_gone && !ctx->target.cgroup_path;

	ctx->buf.len = 0;
	for (size_t m = 0; m < INTP_CORE_METRICS_COUNT; m++) {
		const struct intp_core_backend *b = ctx->sel[m].active;
		struct intp_core_sample s;

		intp_core_read_metric(&ctx->sel[m], &s);

		if (s.status == INTP_CORE_UNAVAILABLE || isnan(s.value) ||
		    (ended && strcmp(intp_core_scope(ctx, b), "pid") == 0)) {
			intp_core_buf_append(&ctx->buf,
					     intp_core_metric_names[m],
					     INTP_UNIT_RATIO, INTP_VALUE_NONE,
					     0.0, 0, 0);
			continue;
		}
		intp_core_buf_append(&ctx->buf, intp_core_metric_names[m],
				     INTP_UNIT_RATIO, INTP_VALUE_DOUBLE,
				     s.value / 100.0, 0, 0);
	}

	/* system.portable.* (ADR-0009), appended AFTER the seven core
	 * metrics so tsv-legacy-v1's by-name rendering of the frozen
	 * columns is unaffected. Providers report the upstream scale;
	 * convert here: percent → ratio (/100), membw_est MB/s →
	 * bytes/s (×1e6), psp/idle_preempt events/s pass through. */
	if (ctx->portable_enabled) {
		for (size_t i = 0; i < intp_portable_count(); i++) {
			struct intp_core_sample s;
			enum intp_unit unit = intp_portable_unit(i);
			const char *name = intp_portable_name(i);

			intp_portable_read(i, &s);

			if (s.status == INTP_CORE_UNAVAILABLE ||
			    isnan(s.value) ||
			    (ended && !intp_portable_of_host(i))) {
				intp_core_buf_append(&ctx->buf, name, unit,
						     INTP_VALUE_NONE, 0.0, 0,
						     0);
				continue;
			}

			double v = s.value;

			if (unit == INTP_UNIT_RATIO)
				v /= 100.0;
			else if (unit == INTP_UNIT_BYTES_PER_SECOND)
				v *= 1e6;
			intp_core_buf_append(&ctx->buf, name, unit,
					     INTP_VALUE_DOUBLE, v, 0, 0);
		}
	}

	/* Plugin metric-providers append last, under their own namespaces
	 * (never one of intp; enforced at load). */
	intp_plugin_sample_providers(ctx, &ctx->buf);
	look_at_target(ctx);
	leave_time(ctx, began);

	clock_gettime(CLOCK_REALTIME, &ctx->sample.ts);
	ctx->sample.host = ctx->host;
	ctx->sample.values = ctx->buf.vals;
	ctx->sample.values_len = ctx->buf.len;

	*out = ctx->sample;
	return 0;
}
