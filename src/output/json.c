/* SPDX-License-Identifier: MIT */
/*
 * json.c — text in the JSON and Prometheus formats, which are UTF-8. What
 * intp writes there may not be: a path, or the text of a plugin.
 */

#include <stdio.h>

#include "output.h"

int intp_utf8_len(const char *text)
{
	const unsigned char *s = (const unsigned char *)text;
	int n = s[0] < 0x80 ? 1 : s[0] < 0xe0 ? 2 : s[0] < 0xf0 ? 3 : 4;

	/* A byte that starts none, a character written with more bytes than
	 * it needs, half of a UTF-16 pair, or one above the last. */
	if ((s[0] >= 0x80 && s[0] < 0xc2) || s[0] > 0xf4 ||
	    (s[0] == 0xe0 && s[1] < 0xa0) || (s[0] == 0xed && s[1] > 0x9f) ||
	    (s[0] == 0xf0 && s[1] < 0x90) || (s[0] == 0xf4 && s[1] > 0x8f))
		return 0;
	for (int i = 1; i < n; i++)
		if ((s[i] & 0xc0) != 0x80)
			return 0;
	return n;
}

int intp_json_char(const char *s, char out[INTP_JSON_CHAR_LEN])
{
	int n = intp_utf8_len(s);

	if (n == 0) {
		snprintf(out, INTP_JSON_CHAR_LEN, "\\ufffd");
		return 1;
	}
	if ((unsigned char)*s < 0x20)
		snprintf(out, INTP_JSON_CHAR_LEN, "\\u%04x", (unsigned)*s);
	else
		snprintf(out, INTP_JSON_CHAR_LEN, "%s%.*s",
			 *s == '"' || *s == '\\' ? "\\" : "", n, s);
	return n;
}

void intp_json_text(FILE *f, const char *s)
{
	char c[INTP_JSON_CHAR_LEN];

	while (s && *s) {
		s += intp_json_char(s, c);
		fputs(c, f);
	}
}
