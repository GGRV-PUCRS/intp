/* SPDX-License-Identifier: MIT */
/*
 * many.c — a plugin of the tests that finds out in init() which metrics it has:
 * a hundred, one that ends like a core metric, one that is 0/0, and one that it
 * then gives in another unit. It also gives two that it does not declare.
 */

#include <intp/plugin.h>

#include <stdio.h>

#define N 100

static char names[N][16];
static struct intp_metric_schema metrics[N + 4];

static int many_init(struct intp_plugin_ctx *ctx)
{
	static const struct intp_metric_schema more[] = {
		{.name = "app.many.none", .unit = INTP_UNIT_RATIO},
		{.name = "app.many.time", .unit = INTP_UNIT_SECONDS},
		{.name = "app.many.cpu", .unit = INTP_UNIT_RATIO},
	};

	(void)ctx;
	for (int i = 0; i < N; i++) {
		snprintf(names[i], sizeof(names[i]), "app.many.m%02d", i);
		metrics[i].name = names[i];
		metrics[i].unit = INTP_UNIT_RATIO;
	}
	for (int i = 0; i < 3; i++)
		metrics[N + i] = more[i];
	return 0;
}

static int many_sample(struct intp_plugin_ctx *ctx,
		       struct intp_sample_buffer *out)
{
	const volatile double zero = 0;
	int rc = 0;

	(void)ctx;
	for (int i = 0; i < N; i++) {
		char name[32]; /* gone when intp writes the sample */

		snprintf(name, sizeof(name), "app.many.m%02d", i);
		rc |= intp_sample_append_double(out, name, INTP_UNIT_RATIO,
						i / 128.0);
	}
	rc |= intp_sample_append_double(out, "app.many.none", INTP_UNIT_RATIO,
					zero / zero);
	rc |= intp_sample_append_double(out, "app.many.time",
					INTP_UNIT_MILLISECONDS, 250);
	rc |= intp_sample_append_double(out, INTP_METRIC_CPU, INTP_UNIT_RATIO,
					123);
	rc |= intp_sample_append_double(out, "app.many.other", INTP_UNIT_RATIO,
					1);
	rc |= intp_sample_append_double(out, "app.many.cpu", INTP_UNIT_RATIO,
					0.5);
	return rc;
}

INTP_PLUGIN_DEFINE(.name = "many", .vendor = "intp tests", .license = "MIT",
		   .version = "0.1.0", .kind = INTP_PLUGIN_KIND_METRIC_PROVIDER,
		   .metrics = metrics,
		   .vt.metric_provider = {.init = many_init,
					  .sample = many_sample}, );
