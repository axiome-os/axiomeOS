#ifndef AXFS2_FORMAT_INODE_H
#define AXFS2_FORMAT_INODE_H

#include <stdint.h>
#include <stddef.h>

#include "checksum.h"
#include "layout.h"

/* Inode record on disk (axiomefs2.md, section 5). 128 bytes total:
   fields up to offset 96, the record CRC-64 at offset 96, and a
   24-byte reserved tail. */

#define AXFS2_INODE_FILE 1
#define AXFS2_INODE_DIR 2
#define AXFS2_INODE_SYMLINK 3

struct axfs2_inode {
    uint32_t inode_number;   /* offset 0 */
    uint32_t in_type;        /* offset 4 */
    uint16_t mode;           /* offset 8 */
    uint16_t reserved;       /* offset 10 */
    uint32_t uid;            /* offset 12 */
    uint32_t gid;            /* offset 16 */
    uint32_t link_count;     /* offset 20 */
    uint64_t size;           /* offset 24 */
    uint64_t atime;          /* offset 32 */
    uint64_t mtime;          /* offset 40 */
    uint64_t ctime;          /* offset 48 */
    uint64_t btime;          /* offset 56 */
    uint64_t generation;     /* offset 64 */
    uint64_t extent_root;    /* offset 72 */
    uint64_t xattr_root;     /* offset 80 */
    uint64_t flags;          /* offset 88 */
    uint64_t checksum;       /* offset 96 */
    uint8_t reserved_tail[24]; /* offset 104 */
} __attribute__((packed));

/* The inode record checksum covers the first 96 bytes. */
#define AXFS2_INODE_CHECKSUM_COVERAGE 96

/* Set the checksum of a raw 128-byte inode record. */
static inline void axfs2_inode_set_checksum(uint8_t *rec)
{
    uint64_t c = axfs2_crc64(rec, AXFS2_INODE_CHECKSUM_COVERAGE);
    axfs2_store_le64(rec + 96, c);
}

/* Compile-time layout checks for the inode record. */
_Static_assert(sizeof(struct axfs2_inode) == 128,
               "inode record must be 128 bytes");
_Static_assert(offsetof(struct axfs2_inode, checksum) == 96,
               "inode checksum must be at offset 96");

#endif
