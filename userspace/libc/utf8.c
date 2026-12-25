#include "utf8.h"

/* Stateless UTF-8 helpers for freestanding userspace. No libc calls;
   input is assumed to be well-formed UTF-8 unless noted. Invalid bytes are
   treated as sequence boundaries (one cell each) so utilities never miscount
   on user input. */

uint32_t ax_utf8_next(const uint8_t **p, const uint8_t *end)
{
    const uint8_t *q = *p;
    if (q >= end)
        return 0;

    uint8_t lead = *q;
    uint32_t cp;
    int need;

    if (lead < 0x80)
    {
        cp = lead;
        need = 0;
    }
    else if (lead >= 0xC2 && lead <= 0xDF)
    {
        cp = lead & 0x1F;
        need = 1;
    }
    else if (lead >= 0xE0 && lead <= 0xEF)
    {
        cp = lead & 0x0F;
        need = 2;
    }
    else if (lead >= 0xF0 && lead <= 0xF4)
    {
        cp = lead & 0x07;
        need = 3;
    }
    else
    {
        /* Stray continuation (0x80-0xBF) or invalid lead (0xC0-0xC1,
           0xF5-0xFF): consume one byte as a standalone codepoint. */
        *p = q + 1;
        return lead;
    }

    if ((size_t)(end - q) < (size_t)(need + 1))
        return 0; /* truncated sequence */

    for (int i = 0; i < need; i++)
    {
        uint8_t b = q[1 + i];
        if (b < 0x80 || b > 0xBF)
            return 0; /* bad continuation */
        cp = (cp << 6) | (uint32_t)(b & 0x3F);
    }

    /* Reject overlong, out-of-range, and surrogate encodings. */
    if (need == 1 && cp < 0x80)
        return 0;
    if (need == 2 && cp < 0x800)
        return 0;
    if (need == 3 && cp < 0x10000)
        return 0;
    if (cp > 0x10FFFF)
        return 0;
    if ((cp & 0xFFFF) >= 0xD800 && (cp & 0xFFFF) <= 0xDFFF)
        return 0;

    *p = q + 1 + need;
    return cp;
}

const uint8_t *ax_utf8_prev_start(const uint8_t *base, const uint8_t *p)
{
    const uint8_t *q = p;
    while (q > base)
    {
        uint8_t b = q[-1];
        if (b < 0x80 || (b >= 0xC2 && b <= 0xF4))
            return q - 1; /* lead byte (ASCII or start of multibyte) */
        q--;              /* continuation byte (0x80-0xC1): keep walking */
    }
    return base;
}

size_t ax_utf8_chars(const char *s)
{
    const uint8_t *p = (const uint8_t *)s;
    size_t n = 0;
    while (*p)
    {
        /* Count lead bytes: ASCII (<0x80) or a valid multibyte lead
           (>=0xC2). Continuation bytes (0x80-0xC1) are not leads. */
        if (*p < 0x80 || *p >= 0xC2)
            n++;
        p++;
    }
    return n;
}

size_t ax_utf8_width(const char *s)
{
    /* Phase 1: fixed-width font, one cell per codepoint. */
    return ax_utf8_chars(s);
}

int ax_utf8_seq_len(uint8_t lead)
{
    if (lead < 0x80)
        return 1;
    if (lead >= 0xC2 && lead <= 0xDF)
        return 2;
    if (lead >= 0xE0 && lead <= 0xEF)
        return 3;
    if (lead >= 0xF0 && lead <= 0xF4)
        return 4;
    return 0;
}
