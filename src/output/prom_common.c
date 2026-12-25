/* SPDX-License-Identifier: MIT */
/*
 * prom_common.c — shared Prometheus exposition helpers (see prom_common.h).
 */

#include "prom_common.h"

#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../core/core.h"
#include "output.h"

char *intp_prom_short_name(char *dst, size_t cap, const char *full)
{
	const char *own = intp_core_own_name(full);

	snprintf(dst, cap, "%s", own ? own : full);
	for (char *c = dst; *c; c++)
		if (!isascii((unsigned char)*c) || !isalnum((unsigned char)*c))
			*c = '_';
	return dst;
}

const char *intp_prom_unit_suffix(enum intp_unit u)
{
	switch (u) {
	case INTP_UNIT_RATIO:
		return "ratio";
	case INTP_UNIT_PERCENT:
		return "percent";
	case INTP_UNIT_BYTES:
		return "bytes";
	case INTP_UNIT_BYTES_PER_SECOND:
		return "bytes_per_second";
	case INTP_UNIT_OPS_PER_SECOND:
		return "ops_per_second";
	case INTP_UNIT_NANOSECONDS:
		return "nanoseconds";
	case INTP_UNIT_MICROSECONDS:
		return "microseconds";
	case INTP_UNIT_MILLISECONDS:
		return "milliseconds";
	case INTP_UNIT_SECONDS:
		return "seconds";
	case INTP_UNIT_COUNT:
		return "total"; /* OpenMetrics counter convention */
	case INTP_UNIT_UNSPECIFIED:
	default:
		return "info";
	}
}

const char *intp_prom_type_for(enum intp_unit u, enum intp_value_kind k)
{
	(void)k;
	/* All seven core metrics are RATIO gauges; only COUNT-unit
	 * portable/plugin metrics are monotonic counters. */
	return u == INTP_UNIT_COUNT ? "counter" : "gauge";
}

static char *escape(char *dst, size_t cap, const char *src, bool quote)
{
	size_t o = 0;

	if (cap == 0)
		return dst;
	while (src && *src) {
		/* U+FFFD in the place of a byte that is not UTF-8. */
		int n = intp_utf8_len(src);
		const char *c = n ? src : "\xef\xbf\xbd";
		size_t len = n ? (size_t)n : 3;

		if (*src == '\\' || *src == '\n' || (quote && *src == '"')) {
			c = *src == '\\'  ? "\\\\"
			    : *src == '"' ? "\\\""
					  : "\\n";
			len = 2;
		}
		if (o + len >= cap)
			break;
		memcpy(dst + o, c, len);
		o += len;
		src += n ? n : 1;
	}
	dst[o] = '\0';
	return dst;
}

char *intp_prom_escape_label(char *dst, size_t cap, const char *src)
{
	return escape(dst, cap, src, true);
}

char *intp_prom_escape_help(char *dst, size_t cap, const char *src)
{
	return escape(dst, cap, src, false);
}

static size_t append(char *dst, size_t cap, size_t n, const char *fmt,
		     const char *arg)
{
	int w = snprintf(dst + n, n < cap ? cap - n : 0, fmt, arg);

	return w > 0 ? n + (size_t)w : n;
}

size_t intp_prom_labels(char *dst, size_t cap, const char *host,
			const char *target_kind, const char *cgroup, long pid)
{
	char esc[1024];
	size_t n = 0;

	n = append(dst, cap, n, "{instance=\"%s\"",
		   intp_prom_escape_label(esc, sizeof(esc), host ? host : ""));
	if (target_kind)
		n = append(dst, cap, n, ",target_kind=\"%s\"",
			   intp_prom_escape_label(esc, sizeof(esc),
						  target_kind));
	if (cgroup)
		n = append(dst, cap, n, ",cgroup=\"%s\"",
			   intp_prom_escape_label(esc, sizeof(esc), cgroup));
	if (pid > 0) {
		char pbuf[24];

		snprintf(pbuf, sizeof(pbuf), "%ld", pid);
		n = append(dst, cap, n, ",pid=\"%s\"", pbuf);
	}
	n = append(dst, cap, n, "%s", "}");
	return n;
}

char *intp_prom_metric_info(const char *labels)
{
	struct intp_core_origin o;
	char *text = NULL;
	size_t len = 0;
	FILE *f = open_memstream(&text, &len);
	int rc;

	if (!f)
		return NULL;
	fprintf(f,
		"# HELP intp_metric_info What measures each core and portable "
		"metric (backend, model), of what (scope), and whether its "
		"100 %% is a guess (ceiling_fallback).\n"
		"# TYPE intp_metric_info gauge\n");
	for (size_t i = 0; (rc = intp_core_origin(i, &o)) >= 0; i++) {
		char name[INTP_PROM_NAME_LEN];

		if (rc == 0)
			continue;
		/* The block without its last brace, and more labels. */
		fprintf(f, "intp_metric_info%.*s,metric=\"%s\",backend=\"%s\"",
			(int)strlen(labels) - 1, labels,
			intp_prom_short_name(name, sizeof(name), o.metric),
			o.backend);
		if (o.model)
			fprintf(f, ",model=\"%s\"", o.model);
		fprintf(f, ",scope=\"%s\"", o.scope);
		if (o.guess >= 0)
			fprintf(f, ",ceiling_fallback=\"%s\"",
				o.guess ? "true" : "false");
		fprintf(f, "} 1\n");
	}
	if (fclose(f) != 0) {
		free(text);
		return NULL;
	}
	return text;
}
