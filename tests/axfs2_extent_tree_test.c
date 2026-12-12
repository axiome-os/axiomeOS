#include "test_util.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "checksum.h"
#include "layout.h"
#include "block_io.h"
#include "extent.h"
#include "extent_leaf.h"
#include "extent_index.h"
#include "superblock.h"
#include "volume.h"
#include "extent_tree.h"

#define VOL_BLOCKS 12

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

/* Basic tree: one index root, one leaf, three extents plus a
   hole filled by a fourth extent. */
static void test_basic(void)
{
    static uint8_t data[(size_t)VOL_BLOCKS * AXFS2_BLOCK_SIZE];
    struct ramdisk disk = { data, sizeof(data) };
    struct axfs2_block_ops ops = { ram_read, ram_write, ram_flush };

    struct axfs2_volume v;
    CHECK(axfs2_volume_create(&v, &ops, &disk, VOL_BLOCKS, 1) == 0);

    /* Data blocks 5, 6, 7; the root index node takes block 8. */
    uint64_t p1 = 0, p2 = 0, p3 = 0;
    CHECK(axfs2_volume_alloc_block(&v, &p1) == 0);
    CHECK_EQ(p1, 5);
    CHECK(axfs2_volume_alloc_block(&v, &p2) == 0);
    CHECK_EQ(p2, 6);
    CHECK(axfs2_volume_alloc_block(&v, &p3) == 0);
    CHECK_EQ(p3, 7);

    uint64_t root = 0;
    CHECK(axfs2_extent_tree_init(&v, &root) == 0);
    CHECK_EQ(root, 8);

    /* The root is an index node with no entries yet. */
    uint8_t idx_blk[AXFS2_BLOCK_SIZE];
    CHECK(axfs2_blk_read(&ops, &disk, root, idx_blk, AXFS2_BLOCK_SIZE) == 0);
    CHECK_EQ(axfs2_index_entry_count(idx_blk), 0);

    CHECK(axfs2_extent_tree_insert(&v, root, 0, p1, 1) == 0);
    CHECK(axfs2_extent_tree_insert(&v, root, 1, p2, 2) == 0);
    CHECK(axfs2_extent_tree_insert(&v, root, 3, p3, 1) == 0);

    /* Overlapping extents are rejected. */
    CHECK(axfs2_extent_tree_insert(&v, root, 0, 9, 1) == -1);
    CHECK(axfs2_extent_tree_insert(&v, root, 2, 9, 1) == -1);

    /* Logical block 5 is a hole; adding it allocates a block
       (10 is the lowest free block at this point). */
    CHECK(axfs2_extent_tree_insert(&v, root, 5, 10, 1) == 0);

    /* The root index has one entry: key 0 -> leaf block 9. */
    CHECK(axfs2_blk_read(&ops, &disk, root, idx_blk, AXFS2_BLOCK_SIZE) == 0);
    CHECK_EQ(axfs2_index_entry_count(idx_blk), 1);
    CHECK_EQ(axfs2_index_entry_at(idx_blk, 0)->key, 0);
    CHECK_EQ(axfs2_index_entry_at(idx_blk, 0)->child, 9);

    /* The leaf block 9 holds four extent records. */
    uint8_t leaf_blk[AXFS2_BLOCK_SIZE];
    CHECK(axfs2_blk_read(&ops, &disk, 9, leaf_blk, AXFS2_BLOCK_SIZE) == 0);
    CHECK_EQ(axfs2_extent_leaf_entry_count(leaf_blk), 4);

    /* Lookups: 0 -> (p1,1), 1 and 2 -> (p2,2), 3 -> (p3,1),
       5 -> (10,1), 4 is a hole. */
    uint64_t phys = 0;
    uint32_t cnt = 0;
    CHECK(axfs2_extent_tree_lookup(&v, root, 0, &phys, &cnt) == 0);
    CHECK_EQ(phys, p1);
    CHECK_EQ(cnt, 1);
    CHECK(axfs2_extent_tree_lookup(&v, root, 1, &phys, &cnt) == 0);
    CHECK_EQ(phys, p2);
    CHECK_EQ(cnt, 2);
    CHECK(axfs2_extent_tree_lookup(&v, root, 2, &phys, &cnt) == 0);
    CHECK_EQ(phys, p2 + 1);
    CHECK_EQ(cnt, 2);
    CHECK(axfs2_extent_tree_lookup(&v, root, 3, &phys, &cnt) == 0);
    CHECK_EQ(phys, p3);
    CHECK_EQ(cnt, 1);
    CHECK(axfs2_extent_tree_lookup(&v, root, 5, &phys, &cnt) == 0);
    CHECK_EQ(phys, 10);
    CHECK_EQ(cnt, 1);
    CHECK(axfs2_extent_tree_lookup(&v, root, 4, &phys, &cnt) == -1);
}

/* Split scenario: fill a leaf with 170 single-block extents,
   then insert a 171st, which splits the full leaf. */
#define VOL_BLOCKS2 200

static void test_split(void)
{
    static uint8_t data[(size_t)VOL_BLOCKS2 * AXFS2_BLOCK_SIZE];
    struct ramdisk disk = { data, sizeof(data) };
    struct axfs2_block_ops ops = { ram_read, ram_write, ram_flush };

    struct axfs2_volume v;
    CHECK(axfs2_volume_create(&v, &ops, &disk, VOL_BLOCKS2, 1) == 0);

    /* Data blocks 5..175 (171 blocks). */
    uint64_t phys[171];
    for (uint32_t i = 0; i < 171; i++) {
        CHECK(axfs2_volume_alloc_block(&v, &phys[i]) == 0);
        CHECK_EQ(phys[i], 5 + i);
    }

    uint64_t root = 0;
    CHECK(axfs2_extent_tree_init(&v, &root) == 0);
    CHECK_EQ(root, 176);

    /* Fill the first leaf with extents for logical 0..169. */
    for (uint32_t i = 0; i < 170; i++) {
        CHECK(axfs2_extent_tree_insert(&v, root, i, phys[i], 1) == 0);
    }
    /* The 171st extent (logical 170) forces a split: the tail
       (logical 85..169) moves to a new leaf at block 178. */
    CHECK(axfs2_extent_tree_insert(&v, root, 170, phys[170], 1) == 0);

    /* The root index now has two entries: keys 0 and 85. */
    uint8_t idx_blk[AXFS2_BLOCK_SIZE];
    CHECK(axfs2_blk_read(&ops, &disk, root, idx_blk, AXFS2_BLOCK_SIZE) == 0);
    CHECK_EQ(axfs2_index_entry_count(idx_blk), 2);
    CHECK_EQ(axfs2_index_entry_at(idx_blk, 0)->key, 0);
    CHECK_EQ(axfs2_index_entry_at(idx_blk, 0)->child, 177);
    CHECK_EQ(axfs2_index_entry_at(idx_blk, 1)->key, 85);
    CHECK_EQ(axfs2_index_entry_at(idx_blk, 1)->child, 178);

    /* First leaf keeps 85 entries, the new leaf 86. */
    uint8_t leaf_blk[AXFS2_BLOCK_SIZE];
    CHECK(axfs2_blk_read(&ops, &disk, 177, leaf_blk, AXFS2_BLOCK_SIZE) == 0);
    CHECK_EQ(axfs2_extent_leaf_entry_count(leaf_blk), 85);
    CHECK(axfs2_blk_read(&ops, &disk, 178, leaf_blk, AXFS2_BLOCK_SIZE) == 0);
    CHECK_EQ(axfs2_extent_leaf_entry_count(leaf_blk), 86);

    /* Lookups across the split. */
    uint64_t p = 0;
    uint32_t c = 0;
    CHECK(axfs2_extent_tree_lookup(&v, root, 0, &p, &c) == 0);
    CHECK_EQ(p, phys[0]);
    CHECK_EQ(c, 1);
    CHECK(axfs2_extent_tree_lookup(&v, root, 84, &p, &c) == 0);
    CHECK_EQ(p, phys[84]);
    CHECK_EQ(c, 1);
    CHECK(axfs2_extent_tree_lookup(&v, root, 85, &p, &c) == 0);
    CHECK_EQ(p, phys[85]);
    CHECK_EQ(c, 1);
    CHECK(axfs2_extent_tree_lookup(&v, root, 170, &p, &c) == 0);
    CHECK_EQ(p, phys[170]);
    CHECK_EQ(c, 1);
    CHECK(axfs2_extent_tree_lookup(&v, root, 171, &p, &c) == -1);
}

static int test_axfs2_extent_tree(void)
{
    test_basic();
    test_split();
    TEST_REPORT("axfs2/extent-tree");
}

int main(void)
{
    return test_axfs2_extent_tree();
}
