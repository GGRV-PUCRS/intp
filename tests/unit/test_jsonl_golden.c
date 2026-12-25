/* SPDX-License-Identifier: MIT */
/*
 * test_jsonl_golden.c — structural golden test for the JSONL sink (the
 * default --format). Pins: the "target" object, host escaping, NONE
 * omission, NaN→null, the decimal point of a double, and INT64/UINT64
 * rendering. The timestamp is
 * non-deterministic, so we assert on substrings rather than byte-equal.
 * Also which bytes are UTF-8, for every output that is JSON or Prometheus.
 */

#include <intp/metrics.h>
#include <intp/plugin.h>

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "../../src/output/output.h"
#include "intp_test.h"

#define HAS(hay, needle)   INTP_EXPECT(strstr((hay), (needle)) != NULL)
#define HASNT(hay, needle) INTP_EXPECT(strstr((hay), (needle)) == NULL)

static int emit_to_string(const char *fmt, const struct intp_sample *s,
			  char *out, size_t outsz)
{
	const struct intp_output_vtable *sink = intp_output_find(fmt);

	if (!sink)
		return -1;

	int fds[2];

	if (pipe(fds) != 0)
		return -1;
	if (sink->open(NULL, fds[1]) != 0) {
		close(fds[0]);
		close(fds[1]);
		return -1;
	}
	sink->emit(NULL, s);
	sink->close(NULL);
	close(fds[1]);

	ssize_t n = read(fds[0], out, outsz - 1);

	close(fds[0]);
	if (n < 0)
		return -1;
	out[n] = '\0';
	return 0;
}

static void test_utf8(void)
{
	/* A text, and how many bytes its first character has: 0 for a byte
	 * that is none (the examples of the Unicode standard, table 3-7). */
	static const struct {
		const char *text;
		int len;
	} chars[] = {
		{"a", 1},
		{"\x01", 1},
		{"\x7f", 1},
		{"\x80", 0},
		{"\xbf\xbf", 0},
		{"\xc1\xbf", 0},
		{"\xc2\x80", 2},
		{"\xc3\xa9", 2},
		{"\xc3", 0},
		{"\xc3z", 0},
		{"\xdf\xbf", 2},
		{"\xe0\x9f\xbf", 0},
		{"\xe0\xa0\x80", 3},
		{"\xe2\x82", 0},
		{"\xe2\x82\xac", 3},
		{"\xed\x9f\xbf", 3},
		{"\xed\xa0\x80", 0},
		{"\xef\xbf\xbd", 3},
		{"\xf0\x8f\xbf\xbf", 0},
		{"\xf0\x9f\x98\x80", 4},
		{"\xf0\x9f\x98", 0},
		{"\xf4\x8f\xbf\xbf", 4},
		{"\xf4\x90\x80\x80", 0},
		{"\xf5\x80\x80\x80", 0},
		{"\xff", 0},
	};

	for (size_t i = 0; i < sizeof(chars) / sizeof(chars[0]); i++)
		INTP_EXPECT_EQ(intp_utf8_len(chars[i].text), chars[i].len);
}

int main(void)
{
	INTP_TEST_BEGIN("output/jsonl-golden");
	test_utf8();

	struct intp_metric_value vals[5] = {0};

	vals[0].name = INTP_METRIC_CPU;
	vals[0].unit = INTP_UNIT_RATIO;
	vals[0].kind = INTP_VALUE_DOUBLE;
	vals[0].d = 0.66;

	vals[1].name = INTP_METRIC_BLK; /* unavailable -> omitted */
	vals[1].unit = INTP_UNIT_RATIO;
	vals[1].kind = INTP_VALUE_NONE;

	vals[2].name = "system.portable.psp"; /* uint64 counter */
	vals[2].unit = INTP_UNIT_COUNT;
	vals[2].kind = INTP_VALUE_UINT64;
	vals[2].u64 = 42;

	vals[3].name = INTP_METRIC_MBW; /* NaN -> null */
	vals[3].unit = INTP_UNIT_RATIO;
	vals[3].kind = INTP_VALUE_DOUBLE;
	vals[3].d = NAN;

	vals[4].name = "system.portable.steal"; /* int64 */
	vals[4].unit = INTP_UNIT_PERCENT;
	vals[4].kind = INTP_VALUE_INT64;
	vals[4].i64 = -7;

	struct intp_sample s = {
		.host = "ho\"st", /* the literal host is  ho"st  */
		.values = vals,
		.values_len = 5,
	};
	char out[1024];

	INTP_EXPECT_EQ(emit_to_string("jsonl", &s, out, sizeof(out)), 0);

	/* No ctx open in the unit test -> target is the system default. */
	HAS(out, "\"target\":{\"kind\":\"system\"}");
	HAS(out, "\"host\":\"ho\\\"st\""); /* host escaped */
	HAS(out, "\"system.interference.cpu\":0.66");
	HAS(out, "\"system.portable.psp\":42");
	HAS(out, "\"system.portable.steal\":-7");
	HAS(out, "\"system.interference.mbw\":null"); /* NaN -> null */
	HASNT(out, "system.interference.blk");	      /* NONE omitted */

	/* What a path can have in it: a control character, a byte that is not
	 * UTF-8, and characters that are. */
	s.host = "\x01\t\n\\ \xe9t\xe9 \xc3\xa9t\xc3\xa9 \xf0\x9f\x98";
	vals[3].d = INFINITY;
	INTP_EXPECT_EQ(emit_to_string("jsonl", &s, out, sizeof(out)), 0);
	HAS(out, "\"system.interference.mbw\":null");
	HAS(out, "\"host\":\"\\u0001\\u0009\\u000a\\\\ \\ufffdt\\ufffd "
		 "\xc3\xa9t\xc3\xa9 \\ufffd\\ufffd\\ufffd\"");

	/* A double looks like one whatever its value is. */
	static const struct {
		double d;
		const char *text;
	} doubles[] = {
		{0, "0.0"},	     {1, "1.0"},      {-0.0, "-0.0"},
		{0.5, "0.5"},	     {1e-5, "1e-05"}, {123456, "123456.0"},
		{2.5e10, "2.5e+10"}, {1e6, "1e+06"},
	};

	for (size_t i = 0; i < sizeof(doubles) / sizeof(doubles[0]); i++) {
		char want[64];

		vals[3].d = doubles[i].d;
		snprintf(want, sizeof(want), "\"system.interference.mbw\":%s,",
			 doubles[i].text);
		INTP_EXPECT_EQ(emit_to_string("jsonl", &s, out, sizeof(out)),
			       0);
		HAS(out, want);
	}

	return INTP_TEST_END();
}
