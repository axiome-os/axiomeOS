#include "file.h"
#include "extent_tree.h"
#include "block_io.h"

int axfs2_file_open(struct axfs2_volume *v, uint32_t ino,
                     struct axfs2_file *f)
{
    if (!v || !f || ino >= v->inode_count)
        return -1;
    f->v = v;
    f->ino = ino;
    /* The inode table holds 128-byte records; they never cross a
       block boundary. */
    uint64_t off = (uint64_t)ino * sizeof(struct axfs2_inode);
    uint64_t block = v->inode_table_block + off / AXFS2_BLOCK_SIZE;
    uint64_t in_off = off % AXFS2_BLOCK_SIZE;
    uint8_t blk[AXFS2_BLOCK_SIZE];
    if (axfs2_blk_read(v->ops, v->ctx, block, blk, AXFS2_BLOCK_SIZE) != 0)
        return -1;
    __builtin_memcpy(&f->in, blk + in_off, sizeof(struct axfs2_inode));
    if (f->in.inode_number != ino)
        return -1;
    return 0;
}

uint64_t axfs2_file_block_count(const struct axfs2_file *f)
{
    if (!f)
        return 0;
    return (f->in.size + AXFS2_BLOCK_SIZE - 1) / AXFS2_BLOCK_SIZE;
}

int axfs2_file_init_extent_tree(struct axfs2_file *f)
{
    if (!f || !f->v)
        return -1;
    if (f->in.extent_root != 0)
        return 0;
    uint64_t root = 0;
    if (axfs2_extent_tree_init(f->v, &root) != 0)
        return -1;
    f->in.extent_root = root;
    return 0;
}

int axfs2_file_block_to_phys(const struct axfs2_file *f, uint64_t L,
                              uint64_t *phys)
{
    if (!f || !phys || L >= axfs2_file_block_count(f))
        return -1;
    uint32_t cnt = 0;
    if (axfs2_extent_tree_lookup(f->v, f->in.extent_root, L, phys,
                                 &cnt) != 0)
        return -1;
    return 0;
}

int axfs2_file_read_block(const struct axfs2_file *f, uint64_t L,
                          uint8_t *buf)
{
    if (!f || !buf)
        return -1;
    if (L * AXFS2_BLOCK_SIZE >= f->in.size) {
        __builtin_memset(buf, 0, AXFS2_BLOCK_SIZE);
        return 0;
    }
    uint64_t phys = 0;
    if (axfs2_file_block_to_phys(f, L, &phys) != 0) {
        /* Hole within the file size: read zeroes. */
        __builtin_memset(buf, 0, AXFS2_BLOCK_SIZE);
        return 0;
    }
    if (axfs2_blk_read(f->v->ops, f->v->ctx, phys, buf,
                          AXFS2_BLOCK_SIZE) != 0)
        return -1;
    return 0;
}

int axfs2_file_write_block(struct axfs2_file *f, uint64_t L,
                           const uint8_t *buf)
{
    if (!f || !buf)
        return -1;
    /* Grow the file size to cover L when needed. */
    if ((L + 1) * AXFS2_BLOCK_SIZE > f->in.size)
        f->in.size = (L + 1) * AXFS2_BLOCK_SIZE;

    uint64_t phys = 0;
    if (axfs2_file_block_to_phys(f, L, &phys) != 0) {
        /* L is a hole: allocate a block and add an extent. */
        if (axfs2_file_init_extent_tree(f) != 0)
            return -1;
        uint64_t block = 0;
        if (axfs2_volume_alloc_block(f->v, &block) != 0)
            return -1;
        if (axfs2_extent_tree_insert(f->v, f->in.extent_root,
                                     L, block, 1) != 0)
            return -1;
        phys = block;
    }
    if (axfs2_blk_write(f->v->ops, f->v->ctx, phys, buf,
                          AXFS2_BLOCK_SIZE) != 0)
        return -1;
    return axfs2_inode_put(f->v, f->ino, &f->in);
}

/* Maximum number of extents the truncate path can process;
   larger trees are rejected. */
#define AXFS2_FILE_TRUNCATE_MAX 256

int axfs2_file_truncate(struct axfs2_file *f, uint64_t size)
{
    if (!f || size > f->in.size)
        return -1;
    uint64_t new_blocks = (size + AXFS2_BLOCK_SIZE - 1) / AXFS2_BLOCK_SIZE;
    if (f->in.extent_root == 0) {
        /* No extents: nothing to remove. */
        f->in.size = size;
        return axfs2_inode_put(f->v, f->ino, &f->in);
    }

    /* Snapshot the extents, then drop the ones at or beyond
       new_blocks and trim the straddling one. */
    struct axfs2_extent ext[AXFS2_FILE_TRUNCATE_MAX];
    int n = axfs2_extent_tree_collect(f->v, f->in.extent_root, ext,
                                       AXFS2_FILE_TRUNCATE_MAX);
    if (n < 0)
        return -1;

    for (int i = 0; i < n; i++) {
        if (ext[i].logical_start >= new_blocks) {
            /* Drop the extent and free its blocks. */
            if (axfs2_extent_tree_remove(f->v, f->in.extent_root,
                                         ext[i].logical_start) != 0)
                return -1;
            for (uint64_t b = 0; b < ext[i].block_count; b++) {
                if (axfs2_volume_free_block(f->v,
                                              ext[i].physical_start + b) != 0)
                    return -1;
            }
        } else if (ext[i].logical_start + ext[i].block_count > new_blocks) {
            /* Trim the straddling extent to new_blocks. */
            uint64_t ls = ext[i].logical_start;
            uint64_t start = ext[i].physical_start;
            uint32_t old_count = ext[i].block_count;
            uint32_t new_count = (uint32_t)(new_blocks - ls);
            if (axfs2_extent_tree_remove(f->v, f->in.extent_root,
                                         ls) != 0)
                return -1;
            struct axfs2_extent ne;
            __builtin_memset(&ne, 0, sizeof(ne));
            ne.logical_start = ls;
            ne.physical_start = start;
            ne.block_count = new_count;
            if (axfs2_extent_tree_insert(f->v, f->in.extent_root,
                                         ls, start, new_count) != 0)
                return -1;
            for (uint32_t b = new_count; b < old_count; b++) {
                if (axfs2_volume_free_block(f->v, start + b) != 0)
                    return -1;
            }
        }
    }
    f->in.size = size;
    return axfs2_inode_put(f->v, f->ino, &f->in);
}
