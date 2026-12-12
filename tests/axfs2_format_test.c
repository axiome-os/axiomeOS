#include "test_util.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "checksum.h"
#include "layout.h"
#include "superblock.h"
#include "inode.h"
#include "extent.h"

/* AXFS2 format layout: fixed on-disk structures, CRC-64, superblock
   validation, and a formatted volume image. */

#define VOL_BLOCKS 8

/* Build a formatted volume image in `vol`: blocks 0/1 are the
   superblocks, block 2 the GDT, block 3 the inode table (one
   directory inode), block 4 the group bitmap; blocks 5..7 are
   free data blocks. */
static void build_volume(uint8_t *vol)
{
    memset(vol, 0, (size_t)VOL_BLOCKS * AXFS2_BLOCK_SIZE);

    struct axfs2_superblock *s = (struct axfs2_superblock *)vol;
    memcpy(s->magic, "AXFS2", 6);
    s->format_version = AXFS2_FORMAT_VERSION;
    s->block_size = AXFS2_BLOCK_SIZE;
    s->total_blocks = VOL_BLOCKS;
    s->blocks_per_group = AXFS2_BLOCKS_PER_GROUP;
    s->group_count = (s->total_blocks + AXFS2_BLOCKS_PER_GROUP - 1) /
                      s->blocks_per_group;
    s->gdt_block = 2;
    s->inode_table_block = 3;
    s->inode_count = 1;
    s->root_inode = 0;
    s->transaction_id = 1;
    s->free_block_count = 3;   /* blocks 5, 6, 7 */
    s->free_inode_count = 0;
    axfs2_superblock_set_checksum(vol);

    /* Backup superblock: identical copy at block 1. */
    memcpy(vol + AXFS2_BLOCK_SIZE, vol, AXFS2_BLOCK_SIZE);

    /* GDT at block 2: one group descriptor. */
    struct axfs2_group_desc gd;
    memset(&gd, 0, sizeof(gd));
    gd.group_index = 0;
    gd.bitmap_block = 4;
    gd.free_block_count = 3;
    struct axfs2_group_desc *g = (struct axfs2_group_desc *)
        (vol + 2 * AXFS2_BLOCK_SIZE);
    *g = gd;
    axfs2_block_set_checksum(vol + 2 * AXFS2_BLOCK_SIZE);

    /* Inode table at block 3: one directory inode (number 0). */
    struct axfs2_inode *in = (struct axfs2_inode *)
        (vol + 3 * AXFS2_BLOCK_SIZE);
    memset(in, 0, sizeof(*in));
    in->inode_number = 0;
    in->in_type = AXFS2_INODE_DIR;
    in->mode = 0755;
    in->link_count = 2;   /* self + ".." */
    axfs2_inode_set_checksum((uint8_t *)in);

    /* Group bitmap at block 4: blocks 5,6,7 free (bits 5..7 set). */
    vol[4 * AXFS2_BLOCK_SIZE + 0] = 0xE0;
    axfs2_block_set_checksum(vol + 4 * AXFS2_BLOCK_SIZE);
}

static int test_axfs2_format(void)
{
    /* CRC-64/XZ check value for "123456789". */
    CHECK_EQ(0x995DC9BBDF1939FAULL,
             axfs2_crc64((const uint8_t *)"123456789", 9));

    /* Fixed structure sizes and offsets (axiomefs2.md). */
    CHECK_EQ(sizeof(struct axfs2_group_desc), 32);
    CHECK_EQ(offsetof(struct axfs2_group_desc, bitmap_block), 8);
    CHECK_EQ(sizeof(struct axfs2_inode), 128);
    CHECK_EQ(offsetof(struct axfs2_inode, checksum), 96);
    CHECK_EQ(sizeof(struct axfs2_extent), 24);
    CHECK_EQ(offsetof(struct axfs2_extent, block_count), 16);

    /* Superblock: build a valid block, then check parse/validate. */
    static uint8_t blk[AXFS2_BLOCK_SIZE];
    memset(blk, 0, sizeof(blk));
    struct axfs2_superblock *s = (struct axfs2_superblock *)blk;
    memcpy(s->magic, "AXFS2", 6);
    s->format_version = AXFS2_FORMAT_VERSION;
    s->block_size = AXFS2_BLOCK_SIZE;
    s->total_blocks = 1000;
    s->blocks_per_group = AXFS2_BLOCKS_PER_GROUP;
    s->group_count = (s->total_blocks + AXFS2_BLOCKS_PER_GROUP - 1) / s->blocks_per_group;
    s->gdt_block = 2;
    s->inode_table_block = 3;
    s->inode_count = 10;
    s->root_inode = 1;
    s->transaction_id = 1;
    s->free_block_count = 999;
    s->free_inode_count = 9;
    axfs2_superblock_set_checksum(blk);
    CHECK(axfs2_superblock_check(blk, 0) == 0);

    /* Bad magic. */
    blk[0] = 'X';
    CHECK(axfs2_superblock_check(blk, 0) == -1);
    blk[0] = 'A';
    /* Bad format version. */
    s->format_version = 3;
    CHECK(axfs2_superblock_check(blk, 0) == -1);
    s->format_version = AXFS2_FORMAT_VERSION;
    /* Bad block size. */
    s->block_size = 512;
    CHECK(axfs2_superblock_check(blk, 0) == -1);
    s->block_size = AXFS2_BLOCK_SIZE;
    /* group_count inconsistent with total_blocks. */
    s->group_count = 2;
    CHECK(axfs2_superblock_check(blk, 0) == -1);
    s->group_count = 1;
    /* Corrupted checksum. */
    blk[AXFS2_CHECKSUM_COVERAGE] ^= 0xFF;
    CHECK(axfs2_superblock_check(blk, 0) == -1);

    /* Inode record: set fields, checksum, verify. */
    static uint8_t rec[128];
    memset(rec, 0, sizeof(rec));
    struct axfs2_inode *in = (struct axfs2_inode *)rec;
    in->inode_number = 7;
    in->in_type = AXFS2_INODE_FILE;
    in->mode = 0644;
    in->uid = 0;
    in->gid = 0;
    in->link_count = 1;
    in->size = 0;
    in->atime = 1;
    in->mtime = 2;
    in->ctime = 3;
    in->btime = 4;
    in->generation = 5;
    in->extent_root = 0;
    in->xattr_root = 0;
    in->flags = 0;
    axfs2_inode_set_checksum(rec);
    CHECK(axfs2_load_le64(rec + 96) == axfs2_crc64(rec, 96));

    /* Formatted volume: superblocks, GDT, inode table, group bitmap. */
    static uint8_t vol[(size_t)VOL_BLOCKS * AXFS2_BLOCK_SIZE];
    build_volume(vol);
    struct axfs2_superblock vs;
    CHECK(axfs2_superblock_check(vol, &vs) == 0);
    if (axfs2_superblock_check(vol, &vs) == 0) {
        CHECK_EQ(vs.total_blocks, VOL_BLOCKS);
        CHECK_EQ(vs.gdt_block, 2);
        CHECK_EQ(vs.inode_table_block, 3);
        CHECK_EQ(vs.free_block_count, 3);
    }
    /* Backup superblock is identical to the primary. */
    CHECK(memcmp(vol, vol + AXFS2_BLOCK_SIZE, AXFS2_BLOCK_SIZE) == 0);
    /* GDT at block 2. */
    struct axfs2_group_desc *vg = (struct axfs2_group_desc *)
        (vol + 2 * AXFS2_BLOCK_SIZE);
    CHECK_EQ(vg->group_index, 0);
    CHECK_EQ(vg->bitmap_block, 4);
    CHECK_EQ(vg->free_block_count, 3);
    /* Inode table at block 3: inode 0 is a directory. */
    struct axfs2_inode *vi = (struct axfs2_inode *)
        (vol + 3 * AXFS2_BLOCK_SIZE);
    CHECK_EQ(vi->inode_number, 0);
    CHECK_EQ(vi->in_type, AXFS2_INODE_DIR);
    /* Group bitmap at block 4: bits 5..7 free. */
    CHECK_EQ(vol[4 * AXFS2_BLOCK_SIZE], 0xE0);

    TEST_REPORT("axfs2/format");
}

int main(void)
{
    return test_axfs2_format();
}
