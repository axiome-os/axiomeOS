#ifndef AXFS2_FORMAT_DIR_H
#define AXFS2_FORMAT_DIR_H

#include <stdint.h>
#include <stddef.h>

#include "layout.h"
#include "endian.h"

/* Directory record (axiomefs2.md, section 7):
   offset 0: u16 name_len (1..255)
   offset 2: name_len name bytes
   offset 2 + name_len: u32 inode_number
   offset 6 + name_len: u8 type
   total size: 7 + name_len */
#define AXFS2_DIR_ENTRY_FIXED 7

/* Max directory records in a leaf block: the smallest record
   is 7 + 1 = 8 bytes and the node header is 8 bytes. */
#define AXFS2_DIR_LEAF_MAX \
    ((AXFS2_BLOCK_SIZE - 8) / (AXFS2_DIR_ENTRY_FIXED + 1))

/* Name length of directory entry i (records start at
   offset 8 within the block). */
static inline uint16_t axfs2_dir_entry_name_len(const uint8_t *blk,
                                                 uint32_t i)
{
    /* Clamp the walk to the block: on-disk name_len values are
       untrusted and an unchecked advance walks off the 4 KiB block. */
    const uint32_t limit = AXFS2_BLOCK_SIZE - 8;
    uint32_t off = 8;
    for (uint32_t j = 0; j < i; j++) {
        if (off >= limit)
            return axfs2_load_le16(blk + limit - 2);
        uint16_t nl = axfs2_load_le16(blk + off);
        if (nl > 255)
            nl = 255;
        off += AXFS2_DIR_ENTRY_FIXED + nl;
    }
    if (off > limit - 2)
        off = limit - 2;
    return axfs2_load_le16(blk + off);
}

/* Pointer to the record of directory entry i. */
static inline uint8_t *axfs2_dir_entry_at(uint8_t *blk, uint32_t i)
{
    const uint32_t limit = AXFS2_BLOCK_SIZE - 8;
    uint32_t off = 8;
    for (uint32_t j = 0; j < i; j++) {
        if (off >= limit)
            return blk + limit;
        uint16_t nl = axfs2_load_le16(blk + off);
        if (nl > 255)
            nl = 255;
        off += AXFS2_DIR_ENTRY_FIXED + nl;
    }
    if (off > limit)
        off = limit;
    return blk + off;
}

/* Name length of a directory record. */
static inline uint16_t axfs2_dir_name_len(const uint8_t *rec)
{
    /* Valid records have name_len in [1,255]; clamp corrupt values so
       rec+2+nl consumers stay inside the block. */
    uint16_t nl = axfs2_load_le16(rec);
    return nl > 255 ? 255 : nl;
}

/* inode_number of a directory record. */
static inline uint32_t axfs2_dir_inode_number(const uint8_t *rec)
{
    uint16_t nl = axfs2_dir_name_len(rec);
    return axfs2_load_le32(rec + 2 + nl);
}

/* type of a directory record. */
static inline uint8_t axfs2_dir_entry_type(const uint8_t *rec)
{
    uint16_t nl = axfs2_dir_name_len(rec);
    return rec[6 + nl];
}

/* Entry count of a directory leaf block (offset 0). */
static inline uint32_t axfs2_dir_leaf_entry_count(const uint8_t *blk)
{
    uint32_t n = axfs2_load_le32(blk);
    return n > AXFS2_DIR_LEAF_MAX ? AXFS2_DIR_LEAF_MAX : n;
}

/* Set the entry count of a directory leaf block (offset 0). */
static inline void axfs2_dir_leaf_set_entry_count(uint8_t *blk, uint32_t n)
{
    axfs2_store_le32(blk, n);
}

/* Validate a filename: length in [1, 255], no NUL, no '/'. */
static inline int axfs2_dir_name_valid(const uint8_t *name, uint16_t len)
{
    if (len < 1 || len > 255)
        return 0;
    for (uint16_t i = 0; i < len; i++) {
        if (name[i] == 0 || name[i] == '/')
            return 0;
    }
    return 1;
}

#endif
