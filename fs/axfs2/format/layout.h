#ifndef AXFS2_FORMAT_LAYOUT_H
#define AXFS2_FORMAT_LAYOUT_H

#include <stdint.h>

#include "checksum.h"

/* AXFS2 on-disk constants and small fixed structures.
   The normative layout is axiomefs2.md; the C definitions below are
   packed and guarded by static asserts so they can be used by the
   host tests and by the kernel without drifting. */

#define AXFS2_BLOCK_SIZE 4096
/* 8-byte magic: "AXFS2" + two NUL bytes (axiomefs2.md, section 1.3). */
#define AXFS2_MAGIC "AXFS2"   /* 6 chars + 2 NUL */
#define AXFS2_MAGIC_LEN 8
#define AXFS2_FORMAT_VERSION 2
#define AXFS2_BLOCKS_PER_GROUP 16384
#define AXFS2_MAX_NAME 255

/* Feature flag bits (see axiomefs2.md, section 11). */
#define AXFS2_FEATURE_DATA_CHECKSUM   0x1u
#define AXFS2_FEATURE_CASE_INSENSITIVE 0x2u
#define AXFS2_FEATURE_INCOMPAT_XATTR 0x4u

/* Group descriptor: 32 bytes (axiomefs2.md, section 4). */
struct axfs2_group_desc {
    uint32_t group_index;
    uint32_t reserved;
    uint64_t bitmap_block;
    uint64_t free_block_count;
    uint64_t reserved2;
} __attribute__((packed));

/* Compile-time layout checks for the fixed on-disk structures. */
_Static_assert(sizeof(struct axfs2_group_desc) == 32, "group desc size");

#endif
