#include "transaction.h"
#include "superblock.h"

/* Transaction begin/commit/abort (axiomefs2.md, section 10).
   The commit protocol for a metadata change:

   1. Allocate new metadata blocks; never modify a block that is
      referenced by the currently committed state.
   2. Write the new metadata into the new blocks; set the block
      CRC-64 on each.
   3. Ensure ordering: flush the block device so that all new
      data and metadata blocks are persisted.
   4. Update the superblock (primary and backup) with the new
      transaction id, and flush.
   5. The change is now visible: the committed state is the set
      of metadata blocks referenced by the committed superblock.

   Block writes that happen while a transaction is active are
   staged in memory (see axfs2_volume_write_block); the block
   on disk is unchanged until commit flushes the staged
   writes. Abort discards the staged writes. */

int axfs2_transaction_begin(struct axfs2_volume *v)
{
    if (!v)
        return -1;
    if (v->transaction_active)
        return -1;
    v->transaction_active = 1;
    return 0;
}

int axfs2_transaction_abort(struct axfs2_volume *v)
{
    if (!v || !v->transaction_active)
        return -1;
    axfs2_volume_tx_discard(v);
    /* Discard the copy-on-write remap: the old blocks are
       untouched on disk and the new blocks were never
       marked allocated (their bitmap bits were staged). */
    v->cow_count = 0;
    v->transaction_active = 0;
    return 0;
}

int axfs2_transaction_active(const struct axfs2_volume *v)
{
    if (!v)
        return 0;
    return v->transaction_active ? 1 : 0;
}

int axfs2_transaction_commit(struct axfs2_volume *v)
{
    if (!v || !v->ops || !v->ops->flush || !v->transaction_active)
        return -1;
    /* Step 1: repoint all stored references from the old
       block numbers to the CoW copies, and free the old
       blocks. The repoint writes are staged (the
       transaction is still active). */
    if (axfs2_volume_repoint(v) != 0)
        return -1;
    /* Step 2: publish the staged block writes to the device. */
    if (axfs2_volume_tx_flush(v) != 0)
        return -1;
    /* Step 3: ordering — flush the block device so that all
       blocks written during the transaction are persisted. */
    if (v->ops->flush(v->ctx) != 0)
        return -1;
    /* Step 4: update the superblock (primary and backup) with
       the new transaction id. The superblock checksum covers
       the whole block, so recompute it after the change. */
    uint8_t blk[AXFS2_BLOCK_SIZE];
    if (axfs2_blk_read(v->ops, v->ctx, 0, blk, AXFS2_BLOCK_SIZE) != 0)
        return -1;
    struct axfs2_superblock *sb = (struct axfs2_superblock *)blk;
    if (axfs2_superblock_check(blk, NULL) != 0)
        return -1;
    uint64_t new_id = v->transaction_id + 1;
    sb->transaction_id = new_id;
    axfs2_superblock_set_checksum(blk);
    if (axfs2_blk_write(v->ops, v->ctx, 0, blk, AXFS2_BLOCK_SIZE) != 0)
        return -1;
    if (axfs2_blk_write(v->ops, v->ctx, 1, blk, AXFS2_BLOCK_SIZE) != 0)
        return -1;
    /* Flush again so the superblock update is persisted. */
    if (v->ops->flush(v->ctx) != 0)
        return -1;
    v->transaction_id = new_id;
    v->transaction_active = 0;
    return 0;
}
