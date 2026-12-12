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
#include "file.h"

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

static int buf_is_zero(const uint8_t *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (b[i] != 0)
            return 0;
    }
    return 1;
}

/* File mapping: size handling, holes, and extent lookup through
   the file handle. */
static void test_file(void)
{
    static uint8_t data[(size_t)VOL_BLOCKS * AXFS2_BLOCK_SIZE];
    struct ramdisk disk = { data, sizeof(data) };
    struct axfs2_block_ops ops = { ram_read, ram_write, ram_flush };

    struct axfs2_volume v;
    CHECK(axfs2_volume_create(&v, &ops, &disk, VOL_BLOCKS, 1) == 0);

    uint32_t ino = 0;
    CHECK(axfs2_volume_alloc_inode(&v, AXFS2_INODE_FILE, &ino) == 0);
    CHECK_EQ(ino, 1);

    struct axfs2_file f;
    CHECK(axfs2_file_open(&v, ino, &f) == 0);
    CHECK_EQ(f.in.inode_number, ino);
    CHECK_EQ(f.in.size, 0);

    /* An invalid inode number is rejected. */
    CHECK(axfs2_file_open(&v, 99, &f) == -1);

    /* With size 0 every read is zeros. */
    uint8_t buf[AXFS2_BLOCK_SIZE];
    CHECK(axfs2_file_read_block(&f, 0, buf) == 0);
    CHECK(buf_is_zero(buf, sizeof(buf)));

    /* Give the file a size of three blocks; logical blocks 1
       and 2 will be holes. */
    f.in.size = 3 * AXFS2_BLOCK_SIZE;

    /* Initialize the file's extent tree (root at block 5). */
    CHECK(axfs2_file_init_extent_tree(&f) == 0);
    CHECK(f.in.extent_root == 5);

    /* One data block for logical block 0. */
    uint64_t p0 = 0;
    CHECK(axfs2_volume_alloc_block(&v, &p0) == 0);
    CHECK_EQ(p0, 6);
    CHECK(axfs2_extent_tree_insert(&v, f.in.extent_root, 0, p0, 1) == 0);

    /* Block 0 maps to p0; blocks 1 and 2 are holes; block 3 is
       beyond the file size. */
    uint64_t phys = 0;
    CHECK(axfs2_file_block_to_phys(&f, 0, &phys) == 0);
    CHECK_EQ(phys, p0);
    CHECK(axfs2_file_block_to_phys(&f, 1, &phys) == -1);
    CHECK(axfs2_file_block_to_phys(&f, 2, &phys) == -1);
    CHECK(axfs2_file_block_to_phys(&f, 3, &phys) == -1);

    /* Read block 0 from the physical block; holes read zero. */
    uint8_t pat[AXFS2_BLOCK_SIZE];
    __builtin_memset(pat, 0x5A, sizeof(pat));
    pat[0] = 0xA5;
    CHECK(axfs2_blk_write(&ops, &disk, p0, pat, AXFS2_BLOCK_SIZE) == 0);
    CHECK(axfs2_file_read_block(&f, 0, buf) == 0);
    CHECK(test_mem_eq(buf, pat, sizeof(buf)));
    CHECK(axfs2_file_read_block(&f, 1, buf) == 0);
    CHECK(buf_is_zero(buf, sizeof(buf)));
    CHECK(axfs2_file_read_block(&f, 2, buf) == 0);
    CHECK(buf_is_zero(buf, sizeof(buf)));
    CHECK(axfs2_file_read_block(&f, 3, buf) == 0);
    CHECK(buf_is_zero(buf, sizeof(buf)));
}

/* Write path: a write to a hole allocates a data block and an
   extent, a write to a mapped block rewrites it in place, and
   a write beyond the current size grows the file. */
static void test_write(void)
{
    static uint8_t data[(size_t)VOL_BLOCKS * AXFS2_BLOCK_SIZE];
    struct ramdisk disk = { data, sizeof(data) };
    struct axfs2_block_ops ops = { ram_read, ram_write, ram_flush };

    struct axfs2_volume v;
    CHECK(axfs2_volume_create(&v, &ops, &disk, VOL_BLOCKS, 1) == 0);

    uint32_t ino = 0;
    CHECK(axfs2_volume_alloc_inode(&v, AXFS2_INODE_FILE, &ino) == 0);
    struct axfs2_file f;
    CHECK(axfs2_file_open(&v, ino, &f) == 0);
    f.in.size = AXFS2_BLOCK_SIZE;

    uint8_t buf[AXFS2_BLOCK_SIZE];

    /* Writing block 0 (a hole) allocates a block and an extent. */
    uint8_t pat1[AXFS2_BLOCK_SIZE];
    __builtin_memset(pat1, 0x3C, sizeof(pat1));
    pat1[0] = 0x5A;
    CHECK(axfs2_file_write_block(&f, 0, pat1) == 0);
    CHECK_EQ(f.in.size, AXFS2_BLOCK_SIZE);

    uint64_t phys = 0;
    CHECK(axfs2_file_block_to_phys(&f, 0, &phys) == 0);
    CHECK(axfs2_file_block_to_phys(&f, 1, &phys) == -1);
    CHECK(axfs2_file_read_block(&f, 0, buf) == 0);
    CHECK(test_mem_eq(buf, pat1, sizeof(buf)));

    /* Writing block 2 grows the file to three blocks; block 1
       stays a hole. */
    uint8_t pat2[AXFS2_BLOCK_SIZE];
    __builtin_memset(pat2, 0xC3, sizeof(pat2));
    pat2[0] = 0x3C;
    CHECK(axfs2_file_write_block(&f, 2, pat2) == 0);
    CHECK_EQ(f.in.size, 3 * AXFS2_BLOCK_SIZE);

    CHECK(axfs2_file_block_to_phys(&f, 0, &phys) == 0);
    CHECK(axfs2_file_block_to_phys(&f, 1, &phys) == -1);
    CHECK(axfs2_file_block_to_phys(&f, 2, &phys) == 0);
    CHECK(axfs2_file_read_block(&f, 1, buf) == 0);
    CHECK(buf_is_zero(buf, sizeof(buf)));
    CHECK(axfs2_file_read_block(&f, 2, buf) == 0);
    CHECK(test_mem_eq(buf, pat2, sizeof(buf)));

    /* Overwriting mapped block 0 rewrites the same physical
       block and does not change the file size. */
    uint8_t pat1b[AXFS2_BLOCK_SIZE];
    __builtin_memset(pat1b, 0x11, sizeof(pat1b));
    pat1b[0] = 0x22;
    CHECK(axfs2_file_write_block(&f, 0, pat1b) == 0);
    CHECK_EQ(f.in.size, 3 * AXFS2_BLOCK_SIZE);
    CHECK(axfs2_file_read_block(&f, 0, buf) == 0);
    CHECK(test_mem_eq(buf, pat1b, sizeof(buf)));

    /* Writing hole block 1 allocates a block for it. */
    uint8_t pat3[AXFS2_BLOCK_SIZE];
    __builtin_memset(pat3, 0x77, sizeof(pat3));
    pat3[0] = 0x88;
    CHECK(axfs2_file_write_block(&f, 1, pat3) == 0);
    CHECK(axfs2_file_block_to_phys(&f, 1, &phys) == 0);
    CHECK(axfs2_file_read_block(&f, 1, buf) == 0);
    CHECK(test_mem_eq(buf, pat3, sizeof(buf)));

    /* Truncate: shrink to two blocks; block 2 becomes a
       hole (reads as zeroes). Growth is rejected. */
    CHECK(axfs2_file_truncate(&f, 4 * AXFS2_BLOCK_SIZE) == -1);
    CHECK(axfs2_file_truncate(&f, 2 * AXFS2_BLOCK_SIZE) == 0);
    CHECK_EQ(f.in.size, 2 * AXFS2_BLOCK_SIZE);
    CHECK(axfs2_file_block_to_phys(&f, 2, &phys) == -1);
    CHECK(axfs2_file_read_block(&f, 2, buf) == 0);
    CHECK(buf_is_zero(buf, sizeof(buf)));

    /* The truncated inode record was persisted: re-open. */
    struct axfs2_file f2;
    CHECK(axfs2_file_open(&v, ino, &f2) == 0);
    CHECK_EQ(f2.in.size, 2 * AXFS2_BLOCK_SIZE);
    uint64_t p0 = 0, p1 = 0;
    CHECK(axfs2_file_block_to_phys(&f2, 0, &p0) == 0);
    CHECK(axfs2_file_block_to_phys(&f2, 1, &p1) == 0);
    CHECK(axfs2_file_block_to_phys(&f2, 2, &p1) == -1);
    CHECK(axfs2_file_read_block(&f2, 2, buf) == 0);
    CHECK(buf_is_zero(buf, sizeof(buf)));
}

/* Truncate with extent removal/trim: an extent covering
   two blocks is trimmed to one, and an extent at or beyond
   the new size is removed with its block freed. */
static void test_truncate_extents(void)
{
    static uint8_t data[(size_t)VOL_BLOCKS * AXFS2_BLOCK_SIZE];
    struct ramdisk disk = { data, sizeof(data) };
    struct axfs2_block_ops ops = { ram_read, ram_write, ram_flush };

    struct axfs2_volume v;
    CHECK(axfs2_volume_create(&v, &ops, &disk, VOL_BLOCKS, 1) == 0);

    uint32_t ino = 0;
    CHECK(axfs2_volume_alloc_inode(&v, AXFS2_INODE_FILE, &ino) == 0);
    struct axfs2_file f;
    CHECK(axfs2_file_open(&v, ino, &f) == 0);

    /* File of two blocks with one extent covering both. */
    f.in.size = 2 * AXFS2_BLOCK_SIZE;
    CHECK(axfs2_file_init_extent_tree(&f) == 0);
    uint64_t p0 = 0;
    CHECK(axfs2_volume_alloc_block(&v, &p0) == 0);
    CHECK_EQ(p0, 6);
    CHECK(axfs2_extent_tree_insert(&v, f.in.extent_root, 0, p0, 2) == 0);
    uint64_t phys = 0;
    CHECK(axfs2_file_block_to_phys(&f, 1, &phys) == 0);
    CHECK_EQ(phys, p0 + 1);

    /* Truncate to one block: the extent is trimmed to one
       block and the second physical block is freed. */
    CHECK(axfs2_file_truncate(&f, AXFS2_BLOCK_SIZE) == 0);
    CHECK_EQ(f.in.size, AXFS2_BLOCK_SIZE);
    CHECK(axfs2_file_block_to_phys(&f, 1, &phys) == -1);
    CHECK(axfs2_file_block_to_phys(&f, 0, &phys) == 0);
    CHECK_EQ(phys, p0);
    uint64_t b = 0;
    CHECK(axfs2_volume_alloc_block(&v, &b) == 0);
    CHECK_EQ(b, p0 + 1);

    /* Add an extent at logical 2 and truncate to two blocks:
       that extent is removed and its block is freed again. */
    f.in.size = 3 * AXFS2_BLOCK_SIZE;
    CHECK(axfs2_extent_tree_insert(&v, f.in.extent_root, 2, b, 1) == 0);
    CHECK(axfs2_file_block_to_phys(&f, 2, &phys) == 0);
    CHECK_EQ(phys, b);
    CHECK(axfs2_file_truncate(&f, 2 * AXFS2_BLOCK_SIZE) == 0);
    CHECK(axfs2_file_block_to_phys(&f, 2, &phys) == -1);
    uint64_t b2 = 0;
    CHECK(axfs2_volume_alloc_block(&v, &b2) == 0);
    CHECK_EQ(b2, b);
}

static int test_axfs2_file(void)
{
    test_file();
    test_write();
    test_truncate_extents();
    TEST_REPORT("axfs2/file");
}

int main(void)
{
    return test_axfs2_file();
}
