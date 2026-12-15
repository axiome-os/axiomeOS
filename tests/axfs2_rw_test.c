#include "test_util.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "checksum.h"
#include "layout.h"
#include "block_io.h"
#include "superblock.h"
#include "inode.h"
#include "volume.h"
#include "transaction.h"
#include "dir_tree.h"
#include "file.h"
#include "extent_tree.h"

#define VOL_BLOCKS 64

/* Minimal RAM disk backing the volume I/O ops. */
struct ramdisk {
    uint8_t *data;
    size_t size;
};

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
    return 0;
}

/* Reopen helper: fresh volume handle on the same disk image. */
static int reopen(struct axfs2_volume *v, struct axfs2_block_ops *ops,
                  struct ramdisk *disk)
{
    return axfs2_volume_open(v, ops, disk);
}

static int test_axfs2_rw(void)
{
    static uint8_t data[(size_t)VOL_BLOCKS * AXFS2_BLOCK_SIZE];
    struct ramdisk disk = { data, sizeof(data) };
    struct axfs2_block_ops ops = { ram_read, ram_write, ram_flush };

    /* Format with a small inode_count: the remaining slots in the
       single inode table block are free for reuse/append. */
    struct axfs2_volume v;
    CHECK(axfs2_volume_create(&v, &ops, &disk, VOL_BLOCKS, 4) == 0);

    /* Root inode 0 is marker-allocated by format (record zeroed but
       slot 0 reads as allocated); the first allocs reuse slots
       1, 2, 3 without growing inode_count. */
    uint32_t ino = 0, ino1 = 0, ino2 = 0, ino3 = 0;
    CHECK(axfs2_transaction_begin(&v) == 0);
    CHECK(axfs2_volume_alloc_inode(&v, AXFS2_INODE_FILE, &ino1) == 0);
    CHECK(axfs2_volume_alloc_inode(&v, AXFS2_INODE_FILE, &ino2) == 0);
    CHECK(axfs2_volume_alloc_inode(&v, AXFS2_INODE_FILE, &ino3) == 0);
    CHECK_EQ(ino1, 1);
    CHECK_EQ(ino2, 2);
    CHECK_EQ(ino3, 3);
    CHECK_EQ(v.inode_count, 4);
    /* Next alloc appends past the formatted count. */
    CHECK(axfs2_volume_alloc_inode(&v, AXFS2_INODE_FILE, &ino) == 0);
    CHECK_EQ(ino, 4);
    CHECK_EQ(v.inode_count, 5);
    CHECK(axfs2_transaction_commit(&v) == 0);

    /* The committed superblock persists the grown inode_count. */
    struct axfs2_volume v2;
    CHECK(reopen(&v2, &ops, &disk) == 0);
    CHECK_EQ(v2.inode_count, 5);
    uint8_t blk[AXFS2_BLOCK_SIZE];
    struct axfs2_superblock sb;
    memset(&sb, 0, sizeof(sb));
    CHECK(axfs2_blk_read(&ops, &disk, 0, blk, AXFS2_BLOCK_SIZE) == 0);
    CHECK(axfs2_superblock_check(blk, &sb) == 0);
    CHECK_EQ(sb.inode_count, 5);
    /* free_block_count was refreshed at commit (bitmap scan);
       free_inode_count is advisory and intentionally not
       recomputed per commit. */
    CHECK(sb.free_block_count < VOL_BLOCKS);

    /* Freeing a slot makes the next alloc reuse it (lowest first). */
    CHECK(axfs2_volume_free_inode(&v2, ino2) == 0);
    CHECK(axfs2_volume_free_inode(&v2, ino2) == -1);  /* double free */
    CHECK(axfs2_volume_free_inode(&v2, 0) == -1);     /* root inode */
    struct axfs2_inode rec;
    CHECK(axfs2_inode_load(&v2, ino2, &rec) == -1);   /* slot is free */
    uint32_t reused = 0;
    CHECK(axfs2_volume_alloc_inode(&v2, AXFS2_INODE_DIR, &reused) == 0);
    CHECK_EQ(reused, ino2);
    CHECK(axfs2_inode_load(&v2, reused, &rec) == 0);
    CHECK_EQ(rec.in_type, AXFS2_INODE_DIR);

    /* Transactional create: directory + file, names inserted,
       commit, reopen, lookups resolve. */
    uint64_t dir_root = 0;
    uint32_t dir_ino = 0, file_ino = 0;
    CHECK(axfs2_transaction_begin(&v2) == 0);
    CHECK(axfs2_volume_alloc_inode(&v2, AXFS2_INODE_DIR, &dir_ino) == 0);
    CHECK(axfs2_volume_alloc_inode(&v2, AXFS2_INODE_FILE, &file_ino) == 0);
    CHECK(axfs2_dir_init(&v2, &dir_root) == 0);
    struct axfs2_inode din;
    CHECK(axfs2_inode_load(&v2, dir_ino, &din) == 0);
    din.extent_root = dir_root;
    din.mode = 0755;
    CHECK(axfs2_inode_put(&v2, dir_ino, &din) == 0);
    CHECK(axfs2_dir_insert(&v2, dir_root, (const uint8_t *)"f",
                           1, file_ino, AXFS2_INODE_FILE) == 0);
    CHECK(axfs2_transaction_commit(&v2) == 0);

    struct axfs2_volume v3;
    CHECK(reopen(&v3, &ops, &disk) == 0);
    {
        struct axfs2_inode droot;
        CHECK(axfs2_inode_load(&v3, dir_ino, &droot) == 0);
        uint32_t found = 0;
        uint8_t ftype = 0;
        CHECK(axfs2_dir_lookup(&v3, droot.extent_root,
                               (const uint8_t *)"f", 1,
                               &found, &ftype) == 0);
        CHECK_EQ(found, file_ino);
        CHECK_EQ(ftype, AXFS2_INODE_FILE);
    }

    /* Transactional file write of two blocks, then read back after
       reopen. Data blocks are written direct (core file.c design);
       extents/inode are published by the commit. */
    uint8_t wbuf[AXFS2_BLOCK_SIZE];
    uint8_t rbuf[AXFS2_BLOCK_SIZE];
    memset(wbuf, 'A', sizeof(wbuf));
    struct axfs2_file f;
    CHECK(axfs2_transaction_begin(&v3) == 0);
    CHECK(axfs2_file_open(&v3, file_ino, &f) == 0);
    CHECK(axfs2_file_write_block(&f, 0, wbuf) == 0);
    memset(wbuf, 'B', sizeof(wbuf));
    CHECK(axfs2_file_write_block(&f, 1, wbuf) == 0);
    CHECK(axfs2_transaction_commit(&v3) == 0);

    struct axfs2_volume v4;
    CHECK(reopen(&v4, &ops, &disk) == 0);
    CHECK(axfs2_file_open(&v4, file_ino, &f) == 0);
    CHECK_EQ(f.in.size, 2 * AXFS2_BLOCK_SIZE);
    CHECK(axfs2_file_read_block(&f, 0, rbuf) == 0);
    CHECK(rbuf[0] == 'A' && rbuf[AXFS2_BLOCK_SIZE - 1] == 'A');
    CHECK(axfs2_file_read_block(&f, 1, rbuf) == 0);
    CHECK(rbuf[0] == 'B' && rbuf[AXFS2_BLOCK_SIZE - 1] == 'B');

    /* Abort rolls metadata back: a block written in an aborted
       transaction is not reachable (its extent never committed). */
    CHECK(axfs2_transaction_begin(&v4) == 0);
    CHECK(axfs2_file_open(&v4, file_ino, &f) == 0);
    memset(wbuf, 'C', sizeof(wbuf));
    CHECK(axfs2_file_write_block(&f, 2, wbuf) == 0);
    CHECK(axfs2_transaction_abort(&v4) == 0);
    struct axfs2_volume v5;
    CHECK(reopen(&v5, &ops, &disk) == 0);
    CHECK(axfs2_file_open(&v5, file_ino, &f) == 0);
    CHECK_EQ(f.in.size, 2 * AXFS2_BLOCK_SIZE);

    /* Transactional truncate to 100 bytes. */
    CHECK(axfs2_transaction_begin(&v5) == 0);
    CHECK(axfs2_file_open(&v5, file_ino, &f) == 0);
    CHECK(axfs2_file_truncate(&f, 100) == 0);
    CHECK(axfs2_transaction_commit(&v5) == 0);
    struct axfs2_volume v6;
    CHECK(reopen(&v6, &ops, &disk) == 0);
    CHECK(axfs2_file_open(&v6, file_ino, &f) == 0);
    CHECK_EQ(f.in.size, 100);

    /* Grow to 6 blocks, then truncate across several extents in a
       single transaction (regression: extent_tree_remove used to
       zero the shifted slot instead of the vacated last slot,
       corrupting every entry after the first removed one). */
    CHECK(axfs2_transaction_begin(&v6) == 0);
    CHECK(axfs2_file_open(&v6, file_ino, &f) == 0);
    for (uint64_t L = 1; L < 6; L++) {
        memset(wbuf, (int)('0' + L), sizeof(wbuf));
        CHECK(axfs2_file_write_block(&f, L, wbuf) == 0);
    }
    CHECK(axfs2_transaction_commit(&v6) == 0);
    CHECK(axfs2_transaction_begin(&v6) == 0);
    CHECK(axfs2_file_open(&v6, file_ino, &f) == 0);
    CHECK_EQ(f.in.size, 6 * AXFS2_BLOCK_SIZE);
    CHECK(axfs2_file_truncate(&f, 100) == 0);
    CHECK(axfs2_transaction_commit(&v6) == 0);
    CHECK(reopen(&v6, &ops, &disk) == 0);
    CHECK(axfs2_file_open(&v6, file_ino, &f) == 0);
    CHECK_EQ(f.in.size, 100);
    CHECK(axfs2_file_read_block(&f, 0, rbuf) == 0);
    CHECK(rbuf[0] == 'A' && rbuf[99] == 'A');
    CHECK(axfs2_file_read_block(&f, 0, rbuf) == 0);
    CHECK(rbuf[0] == 'A' && rbuf[100] == 'A');

    /* Remove pattern: dir entry removed, inode freed, slot reused
       by the next create after reopen. */
    struct axfs2_inode droot2;
    CHECK(axfs2_inode_load(&v6, dir_ino, &droot2) == 0);
    CHECK(axfs2_transaction_begin(&v6) == 0);
    CHECK(axfs2_dir_remove(&v6, droot2.extent_root,
                           (const uint8_t *)"f", 1) == 0);
    CHECK(axfs2_volume_free_inode(&v6, file_ino) == 0);
    CHECK(axfs2_transaction_commit(&v6) == 0);
    struct axfs2_volume v7;
    CHECK(reopen(&v7, &ops, &disk) == 0);
    {
        /* Reload the dir inode: the remove transaction CoW'd the
           index block, so the pre-remove root is stale. */
        struct axfs2_inode droot3;
        CHECK(axfs2_inode_load(&v7, dir_ino, &droot3) == 0);
        uint32_t found = 0;
        uint8_t ftype = 0;
        CHECK(axfs2_dir_lookup(&v7, droot3.extent_root,
                               (const uint8_t *)"f", 1,
                               &found, &ftype) == -1);
    }
    CHECK(axfs2_inode_load(&v7, file_ino, &rec) == -1);
    uint32_t again = 0;
    CHECK(axfs2_volume_alloc_inode(&v7, AXFS2_INODE_FILE, &again) == 0);
    CHECK_EQ(again, file_ino);

    TEST_REPORT("axfs2/rw");
}

int main(void)
{
    return test_axfs2_rw();
}
