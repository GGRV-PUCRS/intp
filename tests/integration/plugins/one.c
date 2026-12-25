/* SPDX-License-Identifier: MIT */
/*
 * one.c — a plugin of the tests: NAME, with the metric METRIC. Every sample of
 * it fails.
 */

#include <intp/plugin.h>

static const struct intp_metric_schema metrics[] = {
	{.name = METRIC, .unit = UNIT},
	{0},
};

static int one_sample(struct intp_plugin_ctx *ctx,
		      struct intp_sample_buffer *out)
{
	(void)ctx;
	(void)out;
	return -1;
}

INTP_PLUGIN_DEFINE(.name = NAME, .vendor = "intp tests", .license = "MIT",
		   .version = "0.1.0", .kind = INTP_PLUGIN_KIND_METRIC_PROVIDER,
		   .metrics = metrics,
		   .vt.metric_provider = {.sample = one_sample}, );
