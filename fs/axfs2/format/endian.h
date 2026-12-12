#ifndef AXFS2_FORMAT_ENDIAN_H
#define AXFS2_FORMAT_ENDIAN_H

#include <stdint.h>

/* On-disk integers are little-endian. These helpers avoid any
   alignment or host-endian assumptions. */

/* Store a u32 little-endian at p (4 bytes). */
static inline void axfs2_store_le32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

/* Load a u32 little-endian from p (4 bytes). */
static inline uint32_t axfs2_load_le32(const uint8_t *p)
{
    uint32_t v = 0;
    for (int i = 3; i >= 0; i--)
        v = (v << 8) | p[i];
    return v;
}

/* Store a u16 little-endian at p (2 bytes). */
static inline void axfs2_store_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xff);
    p[1] = (uint8_t)((v >> 8) & 0xff);
}

/* Load a u16 little-endian from p (2 bytes). */
static inline uint16_t axfs2_load_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

/* Store a u64 little-endian at p (8 bytes). */
static inline void axfs2_store_le64(uint8_t *p, uint64_t v)
{
    for (int i = 0; i < 8; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

/* Load a u64 little-endian from p (8 bytes). */
static inline uint64_t axfs2_load_le64(const uint8_t *p)
{
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--)
        v = (v << 8) | p[i];
    return v;
}

#endif
