/* SPDX-License-Identifier: MIT */
/*
 * test_nets_share.c — nets of a cgroup from the BPF programs: the softirq time
 * of the host by the share of the cgroup in the bytes. The counters of the
 * programs are those of the test.
 */

#include <math.h>
#include <stdbool.h>
#include <string.h>

#include "../../src/backends/ebpf/ebpf_loader.h"
#include "../../src/core/core.h"
#include "../../src/core/detect.h"
#include "intp_test.h"

extern const struct intp_core_backend *const __start_intp_backends[];

static const struct intp_core_target target = {
	.cgroup_path = "/sys/fs/cgroup/x",
};
static struct intp_counters counted; /* in a second */

const struct intp_core_target *intp_core_target_get(void)
{
	return &target;
}

enum intp_probe_result intp_probe_ebpf(void)
{
	return INTP_PROBE_OK;
}

int intp_ebpf_acquire(void)
{
	return 0;
}

void intp_ebpf_release(bool held)
{
	(void)held;
}

int intp_ebpf_program_ok(int bits)
{
	(void)bits;
	return 1;
}

int intp_ebpf_have_cgroup(void)
{
	return 1;
}

int intp_ebpf_read(double *sec, struct intp_counters *cgroup,
		   struct intp_counters *host)
{
	*sec = 1;
	memset(cgroup, 0, sizeof(*cgroup));
	*host = counted;
	return 0;
}

static double nets(void)
{
	const struct intp_core_backend *b = __start_intp_backends[0];
	struct intp_core_sample s = {.value = NAN};

	INTP_EXPECT_EQ(b->read(&s, 1), 0);
	INTP_EXPECT_EQ(s.status, INTP_CORE_PROXY);
	return s.value;
}

int main(void)
{
	INTP_TEST_BEGIN("backends/nets-share");

	const struct intp_core_backend *b = __start_intp_backends[0];

	INTP_EXPECT_STREQ(b->id, "ebpf_softirq");
	INTP_EXPECT_EQ(b->probe(), 0);
	INTP_EXPECT_EQ(b->init(), 0);
	INTP_EXPECT_STREQ(b->model, "softirq_byteshare_proxy");

	/* The softirqs take 40 % of the time, for packets of others. */
	counted.nets_tx_lat_ns_sum = 100000000;
	counted.nets_rx_lat_ns_sum = 300000000;
	INTP_EXPECT(nets() == 0);
	counted.netp_dev_tx_bytes = 1000;
	counted.netp_lo_bytes = 3000;
	INTP_EXPECT(nets() == 0);

	/* The cgroup has a quarter, then all of them. */
	counted.netp_tx_bytes = 300;
	counted.netp_rx_bytes = 300;
	counted.netp_cg_lo_bytes = 400;
	INTP_EXPECT(nets() == 10);
	counted.netp_tx_bytes = 700;
	counted.netp_cg_lo_bytes = 3000;
	INTP_EXPECT(nets() == 40);

	/* More of others, on lo and elsewhere. */
	counted.netp_lo_bytes = 6000;
	counted.netp_dev_rx_bytes = 1000;
	INTP_EXPECT(nets() == 20);

	/* A quarter of 160 % of the time is not one of 100 %. */
	counted.nets_rx_lat_ns_sum = 1500000000;
	counted.netp_lo_bytes = 14000;
	INTP_EXPECT(nets() == 40);

	/* A packet that the device has not sent yet is one of the cgroup. */
	counted.netp_tx_bytes = 19000;
	INTP_EXPECT(nets() == 100);
	b->cleanup();
	return INTP_TEST_END();
}
