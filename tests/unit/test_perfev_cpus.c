/* SPDX-License-Identifier: MIT */
/*
 * test_perfev_cpus.c — CPU lists for system-wide perf events.
 *
 * A system-wide perf event (pid -1) counts one CPU, so the LL-cache
 * backends open one pair per online CPU. These cases cover the CPU-list
 * parser, the online-CPU list, and the opener's refusal of a pid -1,
 * cpu -1 pair, which the kernel does not accept either.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "../../src/backends/common/perfev.h"
#include "intp_test.h"

static void test_parse_cpulist(void)
{
	int cpus[16];

	/* One range, as /sys/devices/system/cpu/online prints it. */
	INTP_EXPECT_EQ(perfev_parse_cpulist("0-15\n", cpus, 16), 16);
	INTP_EXPECT_EQ(cpus[0], 0);
	INTP_EXPECT_EQ(cpus[15], 15);

	/* Ranges and singletons; CPU 3 offline. Counting 0..n-1 would open
	 * CPU 3 and miss CPU 7. */
	INTP_EXPECT_EQ(perfev_parse_cpulist("0-2,4-7", cpus, 16), 7);
	INTP_EXPECT_EQ(cpus[2], 2);
	INTP_EXPECT_EQ(cpus[3], 4);
	INTP_EXPECT_EQ(cpus[6], 7);
	INTP_EXPECT_EQ(perfev_parse_cpulist("0,2,8-9", cpus, 16), 4);
	INTP_EXPECT_EQ(cpus[1], 2);
	INTP_EXPECT_EQ(cpus[2], 8);
	INTP_EXPECT_EQ(cpus[3], 9);
	INTP_EXPECT_EQ(perfev_parse_cpulist("5", cpus, 16), 1);
	INTP_EXPECT_EQ(cpus[0], 5);

	/* Count only, and a short array: the full count is returned and
	 * nothing past max is written. */
	INTP_EXPECT_EQ(perfev_parse_cpulist("0-127", NULL, 0), 128);
	cpus[3] = -7;
	INTP_EXPECT_EQ(perfev_parse_cpulist("10-20", cpus, 3), 11);
	INTP_EXPECT_EQ(cpus[0], 10);
	INTP_EXPECT_EQ(cpus[2], 12);
	INTP_EXPECT_EQ(cpus[3], -7);

	/* Empty lists name no CPU. */
	INTP_EXPECT_EQ(perfev_parse_cpulist("", cpus, 16), 0);
	INTP_EXPECT_EQ(perfev_parse_cpulist("\n", cpus, 16), 0);

	/* Malformed lists and arguments. */
	INTP_EXPECT_EQ(perfev_parse_cpulist("3-1", cpus, 16), -1);
	INTP_EXPECT_EQ(perfev_parse_cpulist("-1", cpus, 16), -1);
	INTP_EXPECT_EQ(perfev_parse_cpulist("0-", cpus, 16), -1);
	INTP_EXPECT_EQ(perfev_parse_cpulist("0,,1", cpus, 16), -1);
	INTP_EXPECT_EQ(perfev_parse_cpulist("0,", cpus, 16), -1);
	INTP_EXPECT_EQ(perfev_parse_cpulist("1-2x", cpus, 16), -1);
	INTP_EXPECT_EQ(perfev_parse_cpulist("cpu0", cpus, 16), -1);
	INTP_EXPECT_EQ(perfev_parse_cpulist("0-99999999", NULL, 0), -1);
	INTP_EXPECT_EQ(perfev_parse_cpulist(NULL, cpus, 16), -1);
	INTP_EXPECT_EQ(perfev_parse_cpulist("0-3", NULL, 4), -1);
}

static void test_online_cpus(void)
{
	int *cpus = NULL;
	int n = perfev_online_cpus(&cpus);
	long onln = sysconf(_SC_NPROCESSORS_ONLN);

	INTP_EXPECT(n >= 1);
	INTP_EXPECT(cpus != NULL);
	if (onln > 0)
		INTP_EXPECT_EQ(n, onln);
	for (int i = 1; cpus && i < n; i++)
		INTP_EXPECT(cpus[i] > cpus[i - 1]);
	if (cpus)
		INTP_EXPECT(cpus[0] >= 0);
	free(cpus);

	INTP_EXPECT_EQ(perfev_online_cpus(NULL), -1);
}

static void test_open_needs_cpu(void)
{
	int loads = 123, misses = 456;

	/* System-wide needs a CPU: pid -1 on every CPU is not one event. */
	errno = 0;
	INTP_EXPECT_EQ(perfev_open_llc_cache(-1, -1, &loads, &misses), -1);
	INTP_EXPECT_EQ(errno, EINVAL);
	INTP_EXPECT_EQ(loads, -1);
	INTP_EXPECT_EQ(misses, -1);
}

int main(void)
{
	INTP_TEST_BEGIN("backends/perfev-cpus");
	test_parse_cpulist();
	test_online_cpus();
	test_open_needs_cpu();
	return INTP_TEST_END();
}
