#ifndef AURORA_MAILPROTO_H
#define AURORA_MAILPROTO_H
/* 2.4: the Mail app's protocol helpers without I/O (mailproto.c; also
 * built into tests/host/test_apps24.c). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* RFC 4648 base64; returns the length written (NUL-terminated). */
size_t mail_base64(const uint8_t *in, size_t n, char *out, size_t cap);
/* IMAP quoted string: "..." with \ and " escaped; false if it does not fit
 * or holds CR/LF. */
bool imap_quote(const char *s, char *out, size_t cap);
/* The literal length if line ends with {N} (else -1). */
long imap_literal(const char *line);
/* Copies the value of header `name` (case-insensitive, unfolded) from a
 * header block; false if absent. */
bool mail_header(const char *hdr, size_t len, const char *name, char *out, size_t cap);
/* SMTP DATA: CRLF line ends, leading dots doubled, ends with CRLF.CRLF.
 * Returns the length, or 0 if it does not fit. */
size_t smtp_body(const char *text, char *out, size_t cap);
/* The SMTP reply code of the last line of a reply ("250 ok"), or -1;
 * *more is set for a continuation line ("250-..."). */
int smtp_code(const char *line, bool *more);

#endif
