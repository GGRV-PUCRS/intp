/* SPDX-License-Identifier: MIT */
/*
 * test_llcocc_proxy.c — the llcocc proxy repeats the llcmr value of the
 * same sample (ADR-0019).
 *
 * Through 0.10.0 the proxy read the stable llcmr counters a second time,
 * after llcmr had consumed their deltas, so it measured only the
 * microseconds between the two reads. Here a fake llcmr backend is read
 * through intp_core_read_metric, as the dispatcher does, and the real
 * proxy (found in the linker section) must report that value: twice in
 * a row, clamped at 99, and unavailable when llcmr is.
 */

#include <math.h>
#include <string.h>

#include "../../src/core/core.h"
#include "intp_test.h"

static double fake_value;
static int fake_rc;

static int fake_read(struct intp_core_sample *out, double interval_sec)
{
	(void)interval_sec;
	out->value = fake_value;
	out->status = INTP_CORE_OK;
	out->backend_id = "fake_llcmr";
	out->note = NULL;
	return fake_rc;
}

/* Not registered: driven through a selection of its own. */
static const struct intp_core_backend fake_llcmr = {
	.metric = "llcmr",
	.id = "fake_llcmr",
	.read = fake_read,
};

static int near(double a, double b)
{
	return fabs(a - b) < 1e-9;
}

int main(void)
{
	INTP_TEST_BEGIN("backends/llcocc-proxy");

	static struct intp_ctx ctx;

	INTP_EXPECT_EQ(intp_core_registry_build(&ctx), 0);

	const struct intp_core_backend *proxy = NULL;

	for (size_t m = 0; m < INTP_CORE_METRICS_COUNT; m++) {
		struct intp_core_selection *sel = &ctx.sel[m];

		if (strcmp(sel->metric, "llcocc") != 0)
			continue;
		for (int i = 0; i < sel->n_candidates; i++)
			if (strcmp(sel->candidates[i]->id,
				   "proxy_from_miss_ratio") == 0)
				proxy = sel->candidates[i];
	}
	INTP_EXPECT_NOT_NULL(proxy);
	if (!proxy)
		return INTP_TEST_END();

	/* No llcmr counters: the proxy refuses to init. */
	intp_core_set_llcmr_family(NULL);
	INTP_EXPECT(proxy->init() != 0);
	intp_core_set_llcmr_family("arch_cache_refs");
	INTP_EXPECT_EQ(proxy->init(), 0);

	struct intp_core_selection mr = {
		.metric = "llcmr",
		.active = &fake_llcmr,
	};
	struct intp_core_sample s, o;

	/* llcmr not read yet: nothing to repeat. */
	INTP_EXPECT(proxy->read(&o, 1.0) != 0);

	fake_value = 37.5;
	intp_core_read_metric(&mr, &s, 1.0);
	INTP_EXPECT_EQ(proxy->read(&o, 1.0), 0);
	INTP_EXPECT(near(o.value, 37.5));
	INTP_EXPECT_EQ(o.status, INTP_CORE_PROXY);
	/* Reading does not consume anything: a second read repeats it. */
	INTP_EXPECT_EQ(proxy->read(&o, 1.0), 0);
	INTP_EXPECT(near(o.value, 37.5));

	fake_value = 120.0;
	intp_core_read_metric(&mr, &s, 1.0);
	INTP_EXPECT_EQ(proxy->read(&o, 1.0), 0);
	INTP_EXPECT(near(o.value, 99.0));

	/* llcmr unavailable this sample: so is the proxy. */
	fake_rc = -1;
	intp_core_read_metric(&mr, &s, 1.0);
	INTP_EXPECT(proxy->read(&o, 1.0) != 0);

	intp_core_set_llcmr_family(NULL);
	return INTP_TEST_END();
}
