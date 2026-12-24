/* SPDX-License-Identifier: MIT */
/*
 * test_cpu_vendor.c — the cache events that llcmr and membw_est take on Intel,
 * AMD and ARM, and what intp says of them (docs/METRICS.md, "Cross-vendor
 * portability"). A syscall() and an ioctl() of the test stand for the kernel:
 * a counter is a pipe with its next readings. The cached detection result is
 * edited in place to stand for the CPU.
 */

#include <sys/ioctl.h>
#include <sys/syscall.h>

#include <linux/perf_event.h>

#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "../../src/core/core.h"
#include "../../src/core/detect.h"
#include "../../src/plugins/portable-metrics/portable.h"
#include "intp_test.h"

#define MEMBW_EST 2 /* its index among the portable metrics */

static bool has_ll;	/* the kernel has events for the last-level cache */
static uint64_t raw[2]; /* the last two raw codes that were opened */

/* A pipe with some readings: value, time enabled and time running. One miss
 * for four accesses. */
static int counter(const struct perf_event_attr *attr)
{
	bool miss = attr->config == 0x412E;
	int fds[2];

	if (attr->type == PERF_TYPE_HW_CACHE)
		miss = attr->config >> 16 == PERF_COUNT_HW_CACHE_RESULT_MISS;
	if (attr->type == PERF_TYPE_HARDWARE)
		miss = attr->config == PERF_COUNT_HW_CACHE_MISSES;
	if (attr->type == PERF_TYPE_RAW) {
		raw[0] = raw[1];
		raw[1] = attr->config;
	}
	if (pipe(fds) != 0)
		return -1;
	for (uint64_t i = 1; i <= 8; i++) {
		uint64_t c[3] = {(miss ? 1 : 4) * 1000 * i, i * 1000000,
				 i * 1000000};

		if (write(fds[1], c, sizeof(c)) != (ssize_t)sizeof(c))
			break;
	}
	close(fds[1]);
	return fds[0];
}

long syscall(long number, ...)
{
	const struct perf_event_attr *attr;
	va_list ap;

	va_start(ap, number);
	attr = va_arg(ap, const struct perf_event_attr *);
	va_end(ap);
	if (number != __NR_perf_event_open ||
	    (attr->type == PERF_TYPE_HW_CACHE && !has_ll)) {
		errno = number == __NR_perf_event_open ? ENOENT : ENOSYS;
		return -1;
	}
	return counter(attr);
}

#ifdef __GLIBC__
int ioctl(int fd, unsigned long request, ...)
#else
int ioctl(int fd, int request, ...)
#endif
{
	(void)fd;
	(void)request;
	return 0;
}

static struct intp_core_selection *llcmr(struct intp_ctx *ctx)
{
	for (size_t m = 0; m < INTP_CORE_METRICS_COUNT; m++)
		if (strcmp(ctx->sel[m].metric, "llcmr") == 0)
			return &ctx->sel[m];
	return NULL;
}

/* The process itself, with only the backends of llcmr and the portable
 * metrics. */
static struct intp_ctx *open_self(const struct intp_core_force *force)
{
	static const char *const others[] = {"netp",   "nets", "blk", "mbw",
					     "llcocc", "cpu",  NULL};
	struct intp_options opts = {
		.target = {.kind = INTP_TARGET_PID, .pid = getpid()},
		.experimental = true,
	};
	struct intp_core_extras ex = {
		.engine = INTP_ENGINE_STABLE,
		.portable_metrics = 1,
		.disabled_metrics = others,
		.forces = force,
		.n_forces = force ? 1 : 0,
	};
	struct intp_ctx *ctx = NULL;

	INTP_EXPECT_EQ(intp_core_open_ex(&opts, &ex, &ctx), 0);
	return ctx;
}

/* Whether intp names just these metrics when it says at the start that the
 * counters of the process can change a load. */
static bool warns_of(const struct intp_ctx *ctx, const char *metrics)
{
	char text[4096] = "", line[128];
	FILE *f = fmemopen(text, sizeof(text), "w");

	if (!f)
		return false;
	intp_core_print_caveats(f, ctx);
	fclose(f);
	snprintf(line, sizeof(line), "intp: %s: the counters can change a",
		 metrics);
	return strstr(text, line) != NULL;
}

int main(void)
{
	INTP_TEST_BEGIN("backends/cpu-vendor");

	const system_capabilities_t *cached = detect_cached();
	system_capabilities_t *caps;

	memcpy(&caps, &cached, sizeof(caps));
	caps->perf_usable = 1;
	caps->perf_paranoid = -1;
	caps->env = ENV_BAREMETAL;

	static const struct {
		cpu_vendor_t vendor;
		bool has_ll;
		const char *family;
		bool membw_est;
	} hosts[] = {
		{VENDOR_INTEL, true, "ll_read", true},
		{VENDOR_INTEL, false, "arch_cache_refs", true}, /* a guest */
		{VENDOR_AMD, true, "arch_cache_refs", false},
		{VENDOR_AMD, false, "arch_cache_refs", false},
		{VENDOR_ARM, true, "ll_read", true},
		{VENDOR_ARM, false, "arch_cache_refs", false},
	};

	for (size_t i = 0; i < sizeof(hosts) / sizeof(hosts[0]); i++) {
		caps->vendor = hosts[i].vendor;
		has_ll = hosts[i].has_ll;

		struct intp_ctx *ctx = open_self(NULL);

		if (!ctx)
			break;

		struct intp_core_selection *sel = llcmr(ctx);
		bool degraded = strcmp(hosts[i].family, "ll_read") != 0;
		struct intp_core_sample s;

		INTP_EXPECT_NOT_NULL(sel->active);
		INTP_EXPECT_STREQ(sel->active ? sel->active->id : NULL,
				  "perf_hwcache");
		INTP_EXPECT_STREQ(intp_llcmr_event_family(), hosts[i].family);
		intp_core_read_metric(sel, &s);
		INTP_EXPECT_EQ(s.status,
			       degraded ? INTP_CORE_DEGRADED : INTP_CORE_OK);
		INTP_EXPECT(s.value > 24.9 && s.value < 25.1);
		INTP_EXPECT_EQ(intp_portable_backend(MEMBW_EST) != NULL,
			       hosts[i].membw_est);

		INTP_EXPECT(warns_of(ctx, hosts[i].membw_est
						  ? "llcmr, membw_est"
						  : "llcmr"));

		const char *note = intp_portable_note(MEMBW_EST);

		INTP_EXPECT_EQ(note != NULL, hosts[i].membw_est && degraded);
		if (note)
			INTP_EXPECT_STREQ(note, "from the generic cache "
						"events, not comparable with "
						"other hosts");
		intp_close(ctx);
	}

	/* The raw codes are those of Intel. */
	static const struct intp_core_force force_raw = {
		.metric = "llcmr",
		.backend_id = "perf_raw",
	};
	static const cpu_vendor_t vendors[] = {VENDOR_INTEL, VENDOR_AMD,
					       VENDOR_ARM};

	for (size_t i = 0; i < sizeof(vendors) / sizeof(vendors[0]); i++) {
		bool intel = vendors[i] == VENDOR_INTEL;

		caps->vendor = vendors[i];
		raw[0] = raw[1] = 0;

		struct intp_ctx *ctx = open_self(&force_raw);

		if (!ctx)
			break;

		const struct intp_core_backend *b = llcmr(ctx)->active;

		INTP_EXPECT_STREQ(b ? b->id : NULL,
				  intel ? "perf_raw" : "perf_hwcache");
		INTP_EXPECT_EQ(raw[0], intel ? 0x4F2E : 0);
		INTP_EXPECT_EQ(raw[1], intel ? 0x412E : 0);
		intp_close(ctx);
	}
	return INTP_TEST_END();
}
