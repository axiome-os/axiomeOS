#ifndef AXFS2_FORMAT_SUPERBLOCK_H
#define AXFS2_FORMAT_SUPERBLOCK_H

#include <stdint.h>
#include <stddef.h>

#include "checksum.h"
#include "layout.h"

/* AXFS2 superblock on disk (axiomefs2.md, section 3).
   The structure is 4096 bytes: 128 bytes of fields, 3960 bytes of
   reserved space, and the CRC-64 at offset 4088. */

struct axfs2_superblock {
    char magic[8];                 /* offset 0 */
    uint32_t format_version;      /* offset 8 */
    uint32_t feature_compat;      /* offset 12 */
    uint32_t feature_ro_compat;   /* offset 16 */
    uint32_t feature_incompat;    /* offset 20 */
    uint8_t uuid[16];             /* offset 24 */
    uint64_t block_size;          /* offset 40 */
    uint64_t total_blocks;        /* offset 48 */
    uint64_t blocks_per_group;    /* offset 56 */
    uint64_t group_count;         /* offset 64 */
    uint64_t gdt_block;           /* offset 72 */
    uint64_t inode_table_block;   /* offset 80 */
    uint64_t inode_count;         /* offset 88 */
    uint64_t root_inode;          /* offset 96 */
    uint64_t transaction_id;      /* offset 104 */
    uint64_t free_block_count;    /* offset 112 */
    uint64_t free_inode_count;    /* offset 120 */
    uint8_t reserved[3960];       /* offset 128 */
    uint64_t checksum;            /* offset 4088 */
} __attribute__((packed));

/* Check a raw 4096-byte superblock block. Returns 0 when the block
   is a valid AXFS2 superblock; -1 otherwise. When `out` is non-NULL
   it receives a copy of the parsed superblock. */
static inline int axfs2_superblock_check(const uint8_t *blk,
                                          struct axfs2_superblock *out)
{
    if (!blk)
        return -1;
    /* The checksum is verified first: a corrupted block must not
       be trusted even for the field-level checks below. */
    if (!axfs2_block_verify(blk))
        return -1;
    static const uint8_t magic[8] = { 'A', 'X', 'F', 'S', '2', 0, 0, 0 };
    for (int i = 0; i < 8; i++) {
        if (blk[i] != magic[i])
            return -1;
    }
    struct axfs2_superblock *s = (struct axfs2_superblock *)blk;
    if (s->format_version != AXFS2_FORMAT_VERSION)
        return -1;
    if (s->block_size != AXFS2_BLOCK_SIZE)
        return -1;
    if (s->total_blocks == 0)
        return -1;
    if (s->blocks_per_group != AXFS2_BLOCKS_PER_GROUP)
        return -1;
    if (s->group_count !=
        (s->total_blocks + s->blocks_per_group - 1) / s->blocks_per_group)
        return -1;
    if (out)
        *out = *s;
    return 0;
}

/* Set the checksum field of a raw 4096-byte superblock block. */
static inline void axfs2_superblock_set_checksum(uint8_t *blk)
{
    axfs2_block_set_checksum(blk);
}

/* Compile-time layout checks for the superblock structure. */
_Static_assert(sizeof(struct axfs2_superblock) == AXFS2_BLOCK_SIZE,
               "superblock must be one block");
_Static_assert(offsetof(struct axfs2_superblock, checksum) == 4088,
               "superblock checksum must be at offset 4088");

#endif
