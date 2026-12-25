#ifndef AX_LIBC_UTF8_H
#define AX_LIBC_UTF8_H

#include <stddef.h>
#include <stdint.h>

/* Decode one codepoint beginning at *p within [base...end). On success
   *p is advanced past the codepoint and the codepoint is returned; on a
   malformed/truncated sequence 0 is returned and *p is left unchanged. */
uint32_t ax_utf8_next(const uint8_t **p, const uint8_t *end);

/* Pointer to the start of the UTF-8 sequence that contains byte p[-1] or
   immediately precedes p, searching back within [base, p). Used to delete
   one codepoint on backspace. Returns base if no sequence start is found. */
const uint8_t *ax_utf8_prev_start(const uint8_t *base, const uint8_t *p);

/* Number of codepoints in the NUL-terminated UTF-8 string s. */
size_t ax_utf8_chars(const char *s);

/* Display width of s in terminal cells (phase 1: one cell per codepoint). */
size_t ax_utf8_width(const char *s);

/* Number of bytes the sequence beginning with lead occupies (1 for ASCII,
   2-4 for a valid lead, 0 for a continuation byte / invalid lead). */
int ax_utf8_seq_len(uint8_t lead);

#endif /* AX_LIBC_UTF8_H */
