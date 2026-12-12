#include "test_util.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "checksum.h"
#include "layout.h"
#include "block_io.h"
#include "dir.h"
#include "extent_index.h"
#include "inode.h"
#include "superblock.h"
#include "volume.h"
#include "dir_tree.h"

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

/* Directory B+ tree: insert, lookup, duplicate rejection,
   name validation, and remove. */
static int test_dir(void)
{
    static uint8_t data[(size_t)VOL_BLOCKS * AXFS2_BLOCK_SIZE];
    struct ramdisk disk = { data, sizeof(data) };
    struct axfs2_block_ops ops = { ram_read, ram_write, ram_flush };

    struct axfs2_volume v;
    CHECK(axfs2_volume_create(&v, &ops, &disk, VOL_BLOCKS, 1) == 0);

    uint64_t root = 0;
    CHECK(axfs2_dir_init(&v, &root) == 0);

    /* Allocate a directory inode. For directories the inode's
       extent_root holds the directory B+ tree root. */
    uint32_t dir_ino = 0;
    CHECK(axfs2_volume_alloc_inode(&v, AXFS2_INODE_DIR, &dir_ino) == 0);
    struct axfs2_inode din;
    CHECK(axfs2_inode_load(&v, dir_ino, &din) == 0);
    CHECK_EQ(din.in_type, AXFS2_INODE_DIR);
    din.extent_root = root;
    CHECK(axfs2_inode_put(&v, dir_ino, &din) == 0);

    /* Insert "a", "ab", "b". */
    CHECK(axfs2_dir_insert(&v, root, (const uint8_t *)"a", 1, 1, 1) == 0);
    CHECK(axfs2_dir_insert(&v, root, (const uint8_t *)"ab", 2, 2, 2) == 0);
    CHECK(axfs2_dir_insert(&v, root, (const uint8_t *)"b", 1, 3, 1) == 0);

    /* Under the extent-tree-style keying, later names join
       the last leaf whose first record sorts before them. */
    uint8_t idx_blk[AXFS2_BLOCK_SIZE];
    CHECK(axfs2_blk_read(&ops, &disk, root, idx_blk, AXFS2_BLOCK_SIZE) == 0);
    CHECK_EQ(axfs2_index_entry_count(idx_blk), 1);

    /* Duplicates are rejected. */
    CHECK(axfs2_dir_insert(&v, root, (const uint8_t *)"a", 1, 9, 9) == -1);

    /* Invalid names are rejected. */
    CHECK(axfs2_dir_insert(&v, root, (const uint8_t *)"a/b", 3, 9, 9) == -1);
    CHECK(axfs2_dir_insert(&v, root, (const uint8_t *)"", 0, 9, 9) == -1);

    /* Lookups. */
    uint32_t ino = 0;
    uint8_t type = 0;
    CHECK(axfs2_dir_lookup(&v, root, (const uint8_t *)"a", 1, &ino, &type) == 0);
    CHECK_EQ(ino, 1);
    CHECK_EQ(type, 1);
    CHECK(axfs2_dir_lookup(&v, root, (const uint8_t *)"ab", 2, &ino, &type) == 0);
    CHECK_EQ(ino, 2);
    CHECK_EQ(type, 2);
    CHECK(axfs2_dir_lookup(&v, root, (const uint8_t *)"b", 1, &ino, &type) == 0);
    CHECK_EQ(ino, 3);
    CHECK_EQ(type, 1);
    CHECK(axfs2_dir_lookup(&v, root, (const uint8_t *)"c", 1, &ino, &type) == -1);

    /* A failed lookup must not create a leaf for "c". */
    CHECK(axfs2_blk_read(&ops, &disk, root, idx_blk, AXFS2_BLOCK_SIZE) == 0);
    CHECK_EQ(axfs2_index_entry_count(idx_blk), 1);

    /* A directory entry may point at a directory inode. */
    CHECK(axfs2_dir_insert(&v, root, (const uint8_t *)"sub", 3,
                            dir_ino, AXFS2_INODE_DIR) == 0);
    CHECK(axfs2_dir_lookup(&v, root, (const uint8_t *)"sub", 3, &ino, &type) == 0);
    CHECK_EQ(ino, dir_ino);
    CHECK_EQ(type, AXFS2_INODE_DIR);

    /* Remove "b". */
    CHECK(axfs2_dir_remove(&v, root, (const uint8_t *)"b", 1) == 0);
    CHECK(axfs2_dir_lookup(&v, root, (const uint8_t *)"b", 1, &ino, &type) == -1);
    CHECK(axfs2_dir_remove(&v, root, (const uint8_t *)"b", 1) == -1);

    /* Fill the leaf past capacity to force a split; every
       name must still be found. */
    for (uint32_t i = 0; i < 500; i++) {
        char nm[16];
        sprintf(nm, "f%u", i);
        CHECK(axfs2_dir_insert(&v, root, (const uint8_t *)nm,
                               (uint16_t)strlen(nm),
                               (uint32_t)(i + 100), 1) == 0);
    }
    for (uint32_t i = 0; i < 500; i++) {
        char nm[16];
        sprintf(nm, "f%u", i);
        CHECK(axfs2_dir_lookup(&v, root, (const uint8_t *)nm,
                               (uint16_t)strlen(nm), &ino, &type) == 0);
        CHECK_EQ(ino, (uint32_t)(i + 100));
        CHECK_EQ(type, 1);
    }

    TEST_REPORT("axfs2/dir");
}

static int test_axfs2_dir(void)
{
    return test_dir();
}

int main(void)
{
    return test_axfs2_dir();
}
