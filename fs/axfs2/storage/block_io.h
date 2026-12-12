#ifndef AXFS2_STORAGE_BLOCK_IO_H
#define AXFS2_STORAGE_BLOCK_IO_H

#include <stdint.h>
#include <stddef.h>

#include "layout.h"

/* Block I/O abstraction for the AXFS2 core.
   The core only sees whole blocks (AXFS2_BLOCK_SIZE bytes); callers
   must not read or write a partial block unless the operation is
   explicitly partial. */

struct axfs2_block_ops {
    int (*read)(void *ctx, uint64_t block, void *buf, size_t len);
    int (*write)(void *ctx, uint64_t block, const void *buf, size_t len);
    int (*flush)(void *ctx);
};

/* Read up to `len` bytes of block `block`. Returns 0 on success,
   -1 on error. */
static inline int axfs2_blk_read(const struct axfs2_block_ops *ops,
                                 void *ctx, uint64_t block,
                                 void *buf, size_t len)
{
    if (!ops || !ops->read || !buf || len > AXFS2_BLOCK_SIZE)
        return -1;
    return ops->read(ctx, block, buf, len);
}

/* Write `len` bytes of block `block`. Returns 0 on success,
   -1 on error. */
static inline int axfs2_blk_write(const struct axfs2_block_ops *ops,
                                  void *ctx, uint64_t block,
                                  const void *buf, size_t len)
{
    if (!ops || !ops->write || !buf || len > AXFS2_BLOCK_SIZE)
        return -1;
    return ops->write(ctx, block, buf, len);
}

#endif
