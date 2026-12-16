#ifndef AXFS2_FORMAT_XATTR_H
#define AXFS2_FORMAT_XATTR_H

#include <stdint.h>
#include <stddef.h>

#include "layout.h"
#include "endian.h"

/* Xattr record (design: mirrors the directory record layout,
   axiomefs2.md section 7). Variable size:
   offset 0: u16 name_len (1..255)
   offset 2: name_len name bytes
   offset 2 + name_len: u32 value_len
   offset 6 + name_len: value_len value bytes
   total size: 6 + name_len + value_len */
#define AXFS2_XATTR_FIXED 6

/* Max xattr records in a leaf block: the smallest record
   is 6 + 1 + 0 = 7 bytes and the node header is 8 bytes. */
#define AXFS2_XATTR_LEAF_MAX \
    ((AXFS2_BLOCK_SIZE - 8) / (AXFS2_XATTR_FIXED + 1))

/* Name length of xattr record i (records start at
   offset 8 within the block). */
static inline uint16_t axfs2_xattr_entry_name_len(const uint8_t *blk,
                                                  uint32_t i)
{
    uint32_t off = 8;
    for (uint32_t j = 0; j < i; j++) {
        uint16_t nl = axfs2_load_le16(blk + off);
        uint32_t vl = axfs2_load_le32(blk + off + 2 + nl);
        off += AXFS2_XATTR_FIXED + nl + vl;
    }
    return axfs2_load_le16(blk + off);
}

/* Pointer to the record of xattr entry i. */
static inline uint8_t *axfs2_xattr_entry_at(uint8_t *blk, uint32_t i)
{
    uint32_t off = 8;
    for (uint32_t j = 0; j < i; j++) {
        uint16_t nl = axfs2_load_le16(blk + off);
        uint32_t vl = axfs2_load_le32(blk + off + 2 + nl);
        off += AXFS2_XATTR_FIXED + nl + vl;
    }
    return blk + off;
}

/* Name length of an xattr record. */
static inline uint16_t axfs2_xattr_name_len(const uint8_t *rec)
{
    return axfs2_load_le16(rec);
}

/* Value length of an xattr record. */
static inline uint32_t axfs2_xattr_value_len(const uint8_t *rec)
{
    uint16_t nl = axfs2_xattr_name_len(rec);
    return axfs2_load_le32(rec + 2 + nl);
}

/* Total size in bytes of an xattr record. */
static inline uint32_t axfs2_xattr_record_len(const uint8_t *rec)
{
    uint16_t nl = axfs2_xattr_name_len(rec);
    uint32_t vl = axfs2_xattr_value_len(rec);
    return AXFS2_XATTR_FIXED + nl + vl;
}

/* Validate a name: length in [1, 255], no NUL, no '/'. */
static inline int axfs2_xattr_name_valid(const uint8_t *name, uint16_t len)
{
    if (len < 1 || len > 255)
        return 0;
    for (uint16_t i = 0; i < len; i++) {
        if (name[i] == 0 || name[i] == '/')
            return 0;
    }
    return 1;
}

/* Entry count of an xattr leaf block (offset 0). */
static inline uint32_t axfs2_xattr_leaf_entry_count(const uint8_t *blk)
{
    uint32_t n = axfs2_load_le32(blk);
    return n > AXFS2_XATTR_LEAF_MAX ? AXFS2_XATTR_LEAF_MAX : n;
}

/* Set the entry count of an xattr leaf block (offset 0). */
static inline void axfs2_xattr_leaf_set_entry_count(uint8_t *blk, uint32_t n)
{
    axfs2_store_le32(blk, n);
}

#endif
