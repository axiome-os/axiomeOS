#include "test_util.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "checksum.h"
#include "layout.h"
#include "block_io.h"
#include "superblock.h"
#include "volume.h"
#include "transaction.h"
#include "dir.h"
#include "dir_tree.h"
#include "inode.h"
#include "extent_index.h"

#define VOL_BLOCKS 12

/* Minimal RAM disk backing the volume I/O ops. */
struct ramdisk {
    uint8_t *data;
    size_t size;
};

static int g_flush_count = 0;

static int ram_read(void *ctx, uint64_t block, void *buf, size_t len)
{
    struct ramdisk *d = (struct ramdisk *)ctx;
    if (block * AXFS2_BLOCK_SIZE + len > d->size)
        return -1;
    __builtin_memcpy(buf, d->data + block * AXFS2_BLOCK_SIZE, len);
    return 0;
}

static int ram_write(void *ctx, uint64_t block, const void *buf, size_t len)
{
    struct ramdisk *d = (struct ramdisk *)ctx;
    if (block * AXFS2_BLOCK_SIZE + len > d->size)
        return -1;
    __builtin_memcpy(d->data + block * AXFS2_BLOCK_SIZE, buf, len);
    return 0;
}

static int ram_flush(void *ctx)
{
    (void)ctx;
    g_flush_count++;
    return 0;
}

/* Transaction begin/commit/abort: commit publishes the new
   transaction id in the superblock (primary and backup), and
   abort discards the transaction. */
static int test_transaction(void)
{
    static uint8_t data[(size_t)VOL_BLOCKS * AXFS2_BLOCK_SIZE];
    struct ramdisk disk = { data, sizeof(data) };
    struct axfs2_block_ops ops = { ram_read, ram_write, ram_flush };

    struct axfs2_volume v;
    CHECK(axfs2_volume_create(&v, &ops, &disk, VOL_BLOCKS, 1) == 0);

    /* Commit without begin fails. */
    CHECK(axfs2_transaction_commit(&v) == -1);

    /* Abort without begin fails. */
    CHECK(axfs2_transaction_abort(&v) == -1);

    /* Begin, then abort: the transaction is discarded. */
    CHECK(axfs2_transaction_begin(&v) == 0);
    CHECK(axfs2_transaction_active(&v) == 1);
    CHECK(axfs2_transaction_begin(&v) == -1);
    CHECK(axfs2_transaction_abort(&v) == 0);
    CHECK(axfs2_transaction_active(&v) == 0);
    CHECK(axfs2_transaction_abort(&v) == -1);
    CHECK_EQ(v.transaction_id, 0);

    /* Begin, then commit: the transaction id is published. */
    CHECK(axfs2_transaction_begin(&v) == 0);
    CHECK(axfs2_transaction_commit(&v) == 0);
    CHECK(axfs2_transaction_active(&v) == 0);
    CHECK_EQ(v.transaction_id, 1);

    /* The superblock (primary and backup) carries the id. */
    uint8_t blk[AXFS2_BLOCK_SIZE];
    CHECK(axfs2_blk_read(&ops, &disk, 0, blk, AXFS2_BLOCK_SIZE) == 0);
    struct axfs2_superblock sb;
    CHECK(axfs2_superblock_check(blk, &sb) == 0);
    CHECK_EQ(sb.transaction_id, 1);
    CHECK(axfs2_blk_read(&ops, &disk, 1, blk, AXFS2_BLOCK_SIZE) == 0);
    CHECK(axfs2_superblock_check(blk, &sb) == 0);
    CHECK_EQ(sb.transaction_id, 1);

    /* Commit flushed the block device twice (before and
       after the superblock update). */
    CHECK(g_flush_count >= 2);

    /* Reopen the volume: the committed transaction id is
       visible. */
    struct axfs2_volume v2;
    CHECK(axfs2_volume_open(&v2, &ops, &disk) == 0);
    CHECK_EQ(v2.transaction_id, 1);

    /* A block allocated during an aborted transaction stays
       unreferenced: the transaction id is unchanged. */
    CHECK(axfs2_transaction_begin(&v2) == 0);
    uint64_t block = 0;
    CHECK(axfs2_volume_alloc_block(&v2, &block) == 0);
    CHECK(axfs2_transaction_abort(&v2) == 0);
    CHECK_EQ(v2.transaction_id, 1);

    /* A directory tree operation during a transaction is
       staged: abort discards it, commit publishes it. */
    uint64_t root = 0;
    CHECK(axfs2_dir_init(&v2, &root) == 0);
    uint32_t dir_ino = 0;
    CHECK(axfs2_volume_alloc_inode(&v2, AXFS2_INODE_DIR, &dir_ino) == 0);
    struct axfs2_inode din;
    CHECK(axfs2_inode_load(&v2, dir_ino, &din) == 0);
    din.extent_root = root;
    CHECK(axfs2_inode_put(&v2, dir_ino, &din) == 0);
    CHECK(axfs2_dir_insert(&v2, root, (const uint8_t *)"a", 1, 1, 1) == 0);
    CHECK(axfs2_dir_insert(&v2, root, (const uint8_t *)"b", 1, 2, 1) == 0);

    /* Abort: inserting "0" (which forces a new leaf block)
       is discarded. */
    CHECK(axfs2_transaction_begin(&v2) == 0);
    CHECK(axfs2_dir_insert(&v2, root, (const uint8_t *)"0", 1, 9, 1) == 0);
    CHECK(axfs2_transaction_abort(&v2) == 0);
    uint32_t ino = 0;
    uint8_t type = 0;
    CHECK(axfs2_dir_lookup(&v2, root, (const uint8_t *)"0", 1, &ino, &type) == -1);
    CHECK(axfs2_dir_lookup(&v2, root, (const uint8_t *)"a", 1, &ino, &type) == 0);
    /* The staged writes were discarded. */
    CHECK_EQ(v2.tx_stage_count, 0);
    /* The copy-on-write remap was discarded with the
       transaction: old block numbers resolve to
       themselves again. */
    CHECK_EQ(v2.cow_count, 0);
    CHECK(axfs2_volume_resolve(&v2, root) == root);

    /* Commit: the same insert is published. */
    CHECK(axfs2_transaction_begin(&v2) == 0);
    CHECK(axfs2_dir_insert(&v2, root, (const uint8_t *)"0", 1, 9, 1) == 0);
    CHECK(axfs2_transaction_commit(&v2) == 0);
    /* The index block was CoW'd and the dir inode repointed;
       look up through the reloaded record. */
    uint64_t root_old = root;
    CHECK(axfs2_inode_load(&v2, dir_ino, &din) == 0);
    root = din.extent_root;
    CHECK(axfs2_dir_lookup(&v2, root, (const uint8_t *)"0", 1, &ino, &type) == 0);
    CHECK_EQ(ino, 9);
    /* The root index block was copy-on-write'd during the
       transaction: the dir inode's extent_root was repointed to
       the copy, and the remap itself was consumed by the commit
       (it must not leak into the next transaction). */
    CHECK_EQ(v2.cow_count, 0);
    CHECK(root != root_old);
    /* The old root block was freed (reclaimed). */
    CHECK(axfs2_volume_free_block(&v2, root_old) == -1);

    /* CoW of an existing leaf block: create a fresh
       directory, insert "a", then during a transaction
       insert "aa" (same first byte), so the leaf block
       is modified and copy-on-write'd. The root index
       entry child must be repointed to the copy and
       the old leaf block freed. (The dir inode's extent_root
       still names the pre-transaction index block; after the
       earlier commit the index was repointed in the inode
       record, so reload it.) */
    uint64_t root3 = 0;
    CHECK(axfs2_dir_init(&v2, &root3) == 0);
    uint32_t dir_ino3 = 0;
    CHECK(axfs2_volume_alloc_inode(&v2, AXFS2_INODE_DIR, &dir_ino3) == 0);
    struct axfs2_inode din3;
    CHECK(axfs2_inode_load(&v2, dir_ino3, &din3) == 0);
    din3.extent_root = root3;
    CHECK(axfs2_inode_put(&v2, dir_ino3, &din3) == 0);
    CHECK(axfs2_dir_insert(&v2, root3, (const uint8_t *)"a", 1, 1, 1) == 0);
    uint8_t idx_blk[AXFS2_BLOCK_SIZE];
    CHECK(axfs2_volume_read_block(&v2, root3, idx_blk) == 0);
    uint32_t nidx = axfs2_index_entry_count(idx_blk);
    uint64_t leaf_old = 0;
    for (uint32_t i = 0; i < nidx; i++) {
        struct axfs2_index_entry *e =
            (struct axfs2_index_entry *)
            (idx_blk + 8 + i * sizeof(struct axfs2_index_entry));
        if (e->key == 0x61)
            leaf_old = e->child;
    }
    CHECK(leaf_old != 0);
    CHECK(axfs2_transaction_begin(&v2) == 0);
    CHECK(axfs2_dir_insert(&v2, root3, (const uint8_t *)"aa", 2, 2, 1) == 0);
    CHECK(axfs2_transaction_commit(&v2) == 0);
    /* Only the leaf was CoW'd here (no split), so the index block
       number is unchanged; the remap is gone, but reading through
       the inode record is correct either way. */
    CHECK(axfs2_inode_load(&v2, dir_ino3, &din3) == 0);
    CHECK_EQ(din3.extent_root, root3);
    CHECK(axfs2_volume_read_block(&v2, din3.extent_root, idx_blk) == 0);
    nidx = axfs2_index_entry_count(idx_blk);
    uint64_t leaf_new = 0;
    for (uint32_t i = 0; i < nidx; i++) {
        struct axfs2_index_entry *e =
            (struct axfs2_index_entry *)
            (idx_blk + 8 + i * sizeof(struct axfs2_index_entry));
        if (e->key == 0x61)
            leaf_new = e->child;
    }
    CHECK(leaf_new != 0);
    CHECK(leaf_new != leaf_old);
    CHECK(axfs2_volume_free_block(&v2, leaf_old) == -1);
    uint32_t ino3b = 0;
    uint8_t type3b = 0;
    CHECK(axfs2_dir_lookup(&v2, din3.extent_root, (const uint8_t *)"aa", 2,
                           &ino3b, &type3b) == 0);

    /* Orphan reclamation: allocate a block that no
       structure references, then reopen the volume:
       the orphan must be reclaimed. */
    uint64_t stray = 0;
    CHECK(axfs2_volume_alloc_block(&v2, &stray) == 0);
    CHECK(axfs2_volume_open(&v2, &ops, &disk) == 0);
    /* The stray block is now free again. */
    CHECK(axfs2_volume_free_block(&v2, stray) == -1);
    /* Referenced (allocated) blocks were preserved:
       the lowest free block is the stray one. */
    uint64_t nb = 0;
    CHECK(axfs2_volume_alloc_block(&v2, &nb) == 0);
    CHECK_EQ(nb, stray);

    TEST_REPORT("axfs2/transaction");
}

static int test_axfs2_transaction(void)
{
    return test_transaction();
}

int main(void)
{
    return test_axfs2_transaction();
}
