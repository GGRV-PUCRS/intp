/* SPDX-License-Identifier: MIT */
/*
 * output.h — internal registry of in-tree output sinks.
 *
 * Every in-tree sink implements struct intp_output_vtable from the
 * public plugin ABI (ADR-0004): in-tree formats and out-of-tree
 * format plugins share one contract, so the dispatcher cannot grow a
 * privileged path that plugins can't use.
 */

#ifndef INTP_OUTPUT_H
#define INTP_OUTPUT_H

#include <intp/plugin.h>

#include <stdio.h>

/* Look up an in-tree sink by --format name; NULL if unknown. */
const struct intp_output_vtable *intp_output_find(const char *format_name);

/* NULL-terminated list of the in-tree sinks, for help/usage text. */
const struct intp_output_vtable *const *intp_output_list(void);

/* How emit() ends: 0, or -1 with errno set when what was written to f did not
 * reach the file, as on a full disk. */
int intp_output_flush(FILE *f);

/* The length in bytes of the UTF-8 character at s, or 0 when it is not one. */
int intp_utf8_len(const char *s);

/* The character at s as it stands in a JSON string: U+FFFD for a byte that is
 * not UTF-8. Returns how many bytes of s it took. */
#define INTP_JSON_CHAR_LEN 8
int intp_json_char(const char *s, char out[INTP_JSON_CHAR_LEN]);

/* Write a whole string that way, without the quotes. NULL is empty. */
void intp_json_text(FILE *f, const char *s);

#endif /* INTP_OUTPUT_H */
