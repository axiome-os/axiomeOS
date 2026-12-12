#include "test_util.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "checksum.h"
#include "layout.h"
#include "block_io.h"
#include "xattr.h"
#include "extent_index.h"
#include "inode.h"
#include "superblock.h"
#include "volume.h"
#include "xattr_tree.h"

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

/* Xattr B+ tree: set, get, replace, remove, lookup of
   unknown names, and name validation. */
static int test_xattr(void)
{
    static uint8_t data[(size_t)VOL_BLOCKS * AXFS2_BLOCK_SIZE];
    struct ramdisk disk = { data, sizeof(data) };
    struct axfs2_block_ops ops = { ram_read, ram_write, ram_flush };

    struct axfs2_volume v;
    CHECK(axfs2_volume_create(&v, &ops, &disk, VOL_BLOCKS, 1) == 0);

    uint64_t root = 0;
    CHECK(axfs2_xattr_init(&v, &root) == 0);

    /* An inode's xattr_root holds the xattr tree root. */
    uint32_t ino = 0;
    CHECK(axfs2_volume_alloc_inode(&v, AXFS2_INODE_FILE, &ino) == 0);
    struct axfs2_inode iin;
    CHECK(axfs2_inode_load(&v, ino, &iin) == 0);
    iin.xattr_root = root;
    CHECK(axfs2_inode_put(&v, ino, &iin) == 0);

    const uint8_t *v1 = (const uint8_t *)"hello";
    CHECK(axfs2_xattr_set(&v, root, (const uint8_t *)"user.a", 6, v1, 5) == 0);
    const uint8_t *v2 = (const uint8_t *)"world";
    CHECK(axfs2_xattr_set(&v, root, (const uint8_t *)"user.b", 6, v2, 5) == 0);

    uint8_t buf[AXFS2_BLOCK_SIZE];
    uint32_t vlen = 0;
    CHECK(axfs2_xattr_get(&v, root, (const uint8_t *)"user.a", 6, buf, &vlen) == 0);
    CHECK_EQ(vlen, 5);
    CHECK_MEM(buf, v1, vlen);
    CHECK(axfs2_xattr_get(&v, root, (const uint8_t *)"user.b", 6, buf, &vlen) == 0);
    CHECK_EQ(vlen, 5);
    CHECK_MEM(buf, v2, vlen);

    /* The index is keyed by the first byte of the first
       record's name: both names start with 'u', so there
       is a single leaf. */
    uint8_t idx_blk[AXFS2_BLOCK_SIZE];
    CHECK(axfs2_blk_read(&ops, &disk, root, idx_blk, AXFS2_BLOCK_SIZE) == 0);
    CHECK_EQ(axfs2_index_entry_count(idx_blk), 1);

    /* Replace "user.a". Removing the leaf's first record
       leaves "user.b" first; re-inserting "user.a"
       gives it its own leaf that sorts before. */
    const uint8_t *v3 = (const uint8_t *)"hi";
    CHECK(axfs2_xattr_set(&v, root, (const uint8_t *)"user.a", 6, v3, 2) == 0);
    CHECK(axfs2_xattr_get(&v, root, (const uint8_t *)"user.a", 6, buf, &vlen) == 0);
    CHECK_EQ(vlen, 2);
    CHECK_MEM(buf, v3, vlen);

    /* Unknown name is not found. */
    CHECK(axfs2_xattr_get(&v, root, (const uint8_t *)"user.c", 6, buf, &vlen) == -1);

    /* A failed lookup must not create a leaf for "z". */
    CHECK(axfs2_blk_read(&ops, &disk, root, idx_blk, AXFS2_BLOCK_SIZE) == 0);
    CHECK_EQ(axfs2_index_entry_count(idx_blk), 2);

    /* Remove "user.b". */
    CHECK(axfs2_xattr_remove(&v, root, (const uint8_t *)"user.b", 6) == 0);
    CHECK(axfs2_xattr_get(&v, root, (const uint8_t *)"user.b", 6, buf, &vlen) == -1);

    /* Remove again fails. */
    CHECK(axfs2_xattr_remove(&v, root, (const uint8_t *)"user.b", 6) == -1);

    /* Invalid names are rejected. */
    CHECK(axfs2_xattr_set(&v, root, (const uint8_t *)"a/b", 3, v1, 5) == -1);
    CHECK(axfs2_xattr_get(&v, root, (const uint8_t *)"", 0, buf, &vlen) == -1);

    /* Fill the leaf past capacity to force a split; every
       name must still be found. */
    for (uint32_t i = 0; i < 520; i++) {
        char nm[16];
        sprintf(nm, "k%u", i);
        CHECK(axfs2_xattr_set(&v, root, (const uint8_t *)nm,
                               (uint16_t)strlen(nm), NULL, 0) == 0);
    }
    for (uint32_t i = 0; i < 520; i++) {
        char nm[16];
        sprintf(nm, "k%u", i);
        CHECK(axfs2_xattr_get(&v, root, (const uint8_t *)nm,
                               (uint16_t)strlen(nm), NULL, &vlen) == 0);
    }

    TEST_REPORT("axfs2/xattr");
}

static int test_axfs2_xattr(void)
{
    return test_xattr();
}

int main(void)
{
    return test_axfs2_xattr();
}
