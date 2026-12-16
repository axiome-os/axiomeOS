#ifndef AXFS2_FORMAT_EXTENT_INDEX_H
#define AXFS2_FORMAT_EXTENT_INDEX_H

#include <stdint.h>
#include <stddef.h>

#include "layout.h"
#include "endian.h"

/* Index entry (axiomefs2.md, section 6.2). 16 bytes:
   key (u64), child (u32), reserved (u32). */
struct axfs2_index_entry {
    uint64_t key;      /* offset 0 */
    uint32_t child;    /* offset 8 */
    uint32_t reserved; /* offset 12 */
} __attribute__((packed));

_Static_assert(sizeof(struct axfs2_index_entry) == 16,
               "index entry must be 16 bytes");

/* Max index entries per block: the node header is 8 bytes. */
#define AXFS2_INDEX_MAX \
    ((AXFS2_BLOCK_SIZE - 8) / sizeof(struct axfs2_index_entry))

/* Entry count of an index node block (offset 0). */
static inline uint32_t axfs2_index_entry_count(const uint8_t *blk)
{
    /* Clamp to block capacity: the on-disk u32 is untrusted and every
       walker indexes blk+8+i*16 with it. */
    uint32_t n = axfs2_load_le32(blk);
    return n > AXFS2_INDEX_MAX ? AXFS2_INDEX_MAX : n;
}

/* Set the entry count of an index node block (offset 0). */
static inline void axfs2_index_set_entry_count(uint8_t *blk, uint32_t n)
{
    axfs2_store_le32(blk, n);
}

/* Pointer to entry `i` of an index node block (entries start at
   offset 8 within the block). */
static inline const struct axfs2_index_entry *axfs2_index_entry_at(
    const uint8_t *blk, uint32_t i)
{
    return (const struct axfs2_index_entry *)(blk + 8 +
                                               i * sizeof(struct axfs2_index_entry));
}

#endif
