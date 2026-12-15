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

#define VOL_BLOCKS 8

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

static int test_axfs2_volume(void)
{
    static uint8_t data[(size_t)VOL_BLOCKS * AXFS2_BLOCK_SIZE];
    struct ramdisk disk = { data, sizeof(data) };
    struct axfs2_block_ops ops = { ram_read, ram_write, ram_flush };

    struct axfs2_volume v;
    CHECK(axfs2_volume_create(&v, &ops, &disk, VOL_BLOCKS, 1) == 0);

    /* Superblock at block 0; backup copy at block 1. */
    uint8_t blk[AXFS2_BLOCK_SIZE];
    uint8_t blk2[AXFS2_BLOCK_SIZE];
    CHECK(axfs2_blk_read(&ops, &disk, 0, blk, AXFS2_BLOCK_SIZE) == 0);
    CHECK(axfs2_blk_read(&ops, &disk, 1, blk2, AXFS2_BLOCK_SIZE) == 0);
    struct axfs2_superblock sb;
    CHECK(axfs2_superblock_check(blk, &sb) == 0);
    if (axfs2_superblock_check(blk, &sb) == 0) {
        CHECK_EQ(sb.total_blocks, VOL_BLOCKS);
        CHECK_EQ(sb.gdt_block, 2);
        CHECK_EQ(sb.inode_table_block, 3);
        CHECK_EQ(sb.inode_count, 1);
    }
    CHECK(memcmp(blk, blk2, AXFS2_BLOCK_SIZE) == 0);

    /* GDT at block 2: one descriptor (bitmap block 4, 3 free). */
    CHECK(axfs2_blk_read(&ops, &disk, 2, blk, AXFS2_BLOCK_SIZE) == 0);
    struct axfs2_group_desc *gd = (struct axfs2_group_desc *)blk;
    CHECK_EQ(gd->group_index, 0);
    CHECK_EQ(gd->bitmap_block, 4);
    CHECK_EQ(gd->free_block_count, 3);

    /* Inode table at block 3 is zeroed (inode_count = 1). */
    CHECK(axfs2_blk_read(&ops, &disk, 3, blk, AXFS2_BLOCK_SIZE) == 0);
    int all_zero = 1;
    for (size_t i = 0; i < AXFS2_BLOCK_SIZE; i++)
        if (blk[i]) { all_zero = 0; break; }
    CHECK(all_zero);

    /* Group bitmap at block 4: blocks 0..4 allocated (0x1F), 5..7 free. */
    CHECK(axfs2_blk_read(&ops, &disk, 4, blk, AXFS2_BLOCK_SIZE) == 0);
    CHECK_EQ(blk[0], 0x1F);

    /* Open the volume again. */
    struct axfs2_volume v2;
    CHECK(axfs2_volume_open(&v2, &ops, &disk) == 0);
    if (axfs2_volume_open(&v2, &ops, &disk) == 0) {
        CHECK_EQ(v2.total_blocks, VOL_BLOCKS);
        CHECK_EQ(v2.group_count, 1);
        CHECK_EQ(v2.inode_count, 1);
    }

    /* Allocation returns the lowest free blocks: 5, 6, 7, then full. */
    uint64_t b = 0;
    CHECK(axfs2_volume_alloc_block(&v2, &b) == 0);
    CHECK_EQ(b, 5);
    CHECK(axfs2_volume_alloc_block(&v2, &b) == 0);
    CHECK_EQ(b, 6);
    CHECK(axfs2_volume_alloc_block(&v2, &b) == 0);
    CHECK_EQ(b, 7);
    CHECK(axfs2_volume_alloc_block(&v2, &b) == -1);

    /* Freeing block 5 makes it allocatable again; double free fails. */
    CHECK(axfs2_volume_free_block(&v2, 5) == 0);
    CHECK(axfs2_volume_free_block(&v2, 5) == -1);
    CHECK(axfs2_volume_alloc_block(&v2, &b) == 0);
    CHECK_EQ(b, 5);

    /* Inode allocation: the volume was created with inode_count = 1,
       so records 1..31 are still available in the inode table. */
    uint32_t ino = 0;
    CHECK(axfs2_volume_alloc_inode(&v2, AXFS2_INODE_FILE, &ino) == 0);
    CHECK_EQ(ino, 1);
    CHECK(axfs2_volume_alloc_inode(&v2, AXFS2_INODE_FILE, &ino) == 0);
    CHECK_EQ(ino, 2);
    /* Record 1 lives in the inode table at block 3, offset 128. */
    CHECK(axfs2_blk_read(&ops, &disk, 3, blk, AXFS2_BLOCK_SIZE) == 0);
    struct axfs2_inode *ri = (struct axfs2_inode *)blk;
    CHECK_EQ(ri[1].inode_number, 1);
    CHECK_EQ(ri[1].in_type, AXFS2_INODE_FILE);
    CHECK_EQ(ri[1].mode, 0644);
    CHECK_EQ(ri[1].link_count, 1);

    /* A volume whose inode table holds 32 records: slots 1..31 are
       free for reuse, then allocation fails once the table is full
       (append would exceed the formatted table capacity). */
    struct axfs2_volume v3;
    CHECK(axfs2_volume_create(&v3, &ops, &disk, VOL_BLOCKS, 32) == 0);
    uint32_t ino3 = 0;
    for (int i = 1; i < 32; i++) {
        CHECK(axfs2_volume_alloc_inode(&v3, AXFS2_INODE_FILE, &ino3) == 0);
        CHECK_EQ(ino3, i);
    }
    CHECK(axfs2_volume_alloc_inode(&v3, AXFS2_INODE_FILE, &ino3) == -1);

    TEST_REPORT("axfs2/volume");
}

int main(void)
{
    return test_axfs2_volume();
}
