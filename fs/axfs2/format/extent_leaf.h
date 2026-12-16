#ifndef AXFS2_FORMAT_EXTENT_TREE_H
#define AXFS2_FORMAT_EXTENT_TREE_H

#include <stdint.h>
#include <stddef.h>

#include "layout.h"
#include "checksum.h"
#include "endian.h"
#include "extent.h"

/* Extent tree leaf node layout (axiomefs2.md, section 6.2):
   offset 0: u32 entry_count
   offset 4: u32 reserved (0)
   offset 8: entry_count extent records (24 bytes each)
   offset 4088: CRC-64 of bytes [0, 4088) */
#define AXFS2_EXTENT_LEAF_MAX \
    ((AXFS2_BLOCK_SIZE - 8) / sizeof(struct axfs2_extent))

static inline uint32_t axfs2_extent_leaf_entry_count(const uint8_t *blk)
{
    uint32_t n = axfs2_load_le32(blk);
    return n > AXFS2_EXTENT_LEAF_MAX ? AXFS2_EXTENT_LEAF_MAX : n;
}

static inline void axfs2_extent_leaf_set_entry_count(uint8_t *blk, uint32_t n)
{
    axfs2_store_le32(blk, n);
}

#endif
