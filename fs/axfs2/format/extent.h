#ifndef AXFS2_FORMAT_EXTENT_H
#define AXFS2_FORMAT_EXTENT_H

#include <stdint.h>
#include <stddef.h>

/* Extent record on disk (axiomefs2.md, section 6). 24 bytes. */
struct axfs2_extent {
    uint64_t logical_start;   /* offset 0 */
    uint64_t physical_start;  /* offset 8 */
    uint32_t block_count;     /* offset 16 */
    uint32_t reserved;        /* offset 20 */
} __attribute__((packed));

_Static_assert(sizeof(struct axfs2_extent) == 24,
               "extent record must be 24 bytes");

#endif
