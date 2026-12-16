#include "extent_tree.h"
#include "extent_leaf.h"
#include "extent_index.h"
#include "block_io.h"
#include "volume.h"

/* Extent tree (axiomefs2.md, section 6.2). The root of the tree
   is an index node; its children are leaf nodes. A full leaf is
   split: its tail entries move to a new leaf, and the root index
   gains an entry for the new leaf. */

static int read_block(struct axfs2_volume *v, uint64_t block,
                      void *buf)
{
    if (axfs2_volume_read_block(v, block, buf) != 0)
        return -1;
    /* Tree blocks are CRC-64 stamped on every write path in this
       layer; refuse corrupt/torn blocks instead of walking them. */
    return axfs2_block_verify((const uint8_t *)buf) ? 0 : -1;
}

static int write_block(struct axfs2_volume *v, uint64_t block,
                       const void *buf)
{
    return axfs2_volume_write_block(v, block, buf);
}

/* Find the index entry with the largest key <= `key`.
   Returns the entry index, or -1 if none. */
static int index_find_le(const uint8_t *idx_blk, uint64_t key)
{
    uint32_t n = axfs2_index_entry_count(idx_blk);
    int best = -1;
    for (uint32_t i = 0; i < n; i++) {
        const struct axfs2_index_entry *e = axfs2_index_entry_at(idx_blk, i);
        if (e->key <= key)
            best = (int)i;
        else
            break;
    }
    return best;
}

/* Insert an index entry (key, child) into the root index,
   keeping entries sorted by key. Returns 0 on success,
   -1 if the index is full or the block I/O fails. */
static int index_insert(struct axfs2_volume *v, uint64_t root_block,
                        uint64_t key, uint64_t child)
{
    uint8_t blk[AXFS2_BLOCK_SIZE];
    if (read_block(v, root_block, blk) != 0)
        return -1;
    uint32_t n = axfs2_index_entry_count(blk);
    if (n >= AXFS2_INDEX_MAX)
        return -1;
    uint32_t pos = n;
    for (uint32_t i = 0; i < n; i++) {
        const struct axfs2_index_entry *e = axfs2_index_entry_at(blk, i);
        if (e->key > key) {
            pos = i;
            break;
        }
    }
    for (uint32_t i = n; i > pos; i--) {
        __builtin_memcpy(blk + 8 + i * sizeof(struct axfs2_index_entry),
                         blk + 8 + (i - 1) * sizeof(struct axfs2_index_entry),
                         sizeof(struct axfs2_index_entry));
    }
    struct axfs2_index_entry ne;
    __builtin_memset(&ne, 0, sizeof(ne));
    ne.key = key;
    ne.child = (uint32_t)child;
    __builtin_memcpy(blk + 8 + pos * sizeof(struct axfs2_index_entry), &ne,
                     sizeof(ne));
    axfs2_index_set_entry_count(blk, n + 1);
    axfs2_block_set_checksum(blk);
    if (write_block(v, root_block, blk) != 0)
        return -1;
    return 0;
}

/* Find the leaf that should hold logical_start: the child of the
   last index entry with key <= logical_start. If none exists,
   create a new leaf under the root index. Returns 0 and sets
   *leaf_block, or -1. */
static int find_leaf_for(struct axfs2_volume *v, uint64_t root_block,
                         uint64_t logical_start, uint64_t *leaf_block)
{
    uint8_t idx_blk[AXFS2_BLOCK_SIZE];
    if (read_block(v, root_block, idx_blk) != 0)
        return -1;
    int best = index_find_le(idx_blk, logical_start);
    if (best >= 0) {
        *leaf_block = axfs2_index_entry_at(idx_blk, (uint32_t)best)->child;
        return 0;
    }
    /* No leaf starts at or before logical_start: create one. */
    uint64_t block = 0;
    if (axfs2_volume_alloc_block(v, &block) != 0)
        return -1;
    uint8_t blk[AXFS2_BLOCK_SIZE];
    __builtin_memset(blk, 0, sizeof(blk));
    axfs2_extent_leaf_set_entry_count(blk, 0);
    axfs2_block_set_checksum(blk);
    if (write_block(v, block, blk) != 0)
        return -1;
    if (index_insert(v, root_block, logical_start, block) != 0)
        return -1;
    *leaf_block = block;
    return 0;
}

/* Number of extent entries in a leaf block. */
static int leaf_entry_count(struct axfs2_volume *v, uint64_t block,
                            uint32_t *n_out)
{
    uint8_t blk[AXFS2_BLOCK_SIZE];
    if (read_block(v, block, blk) != 0)
        return -1;
    *n_out = axfs2_extent_leaf_entry_count(blk);
    return 0;
}

/* Split a full leaf: move the tail entries (from m to n) into a
   new leaf block, truncate the old leaf to the first m entries,
   and add an index entry for the new leaf to the root index.
   The new leaf's index key is the first logical of the tail. */
static int split_leaf(struct axfs2_volume *v, uint64_t root_block,
                      uint64_t leaf_block)
{
    uint8_t blk[AXFS2_BLOCK_SIZE];
    if (read_block(v, leaf_block, blk) != 0)
        return -1;
    uint32_t n = axfs2_extent_leaf_entry_count(blk);
    if (n < 2 || n > AXFS2_EXTENT_LEAF_MAX)
        return -1;
    /* The root index needs room for one more entry. */
    uint8_t idx_blk[AXFS2_BLOCK_SIZE];
    if (read_block(v, root_block, idx_blk) != 0)
        return -1;
    if (axfs2_index_entry_count(idx_blk) >= AXFS2_INDEX_MAX)
        return -1;
    uint32_t m = n / 2;
    struct axfs2_extent *first_tail =
        (struct axfs2_extent *)(blk + 8 + m * sizeof(struct axfs2_extent));
    uint64_t key = first_tail->logical_start;

    uint64_t new_block = 0;
    if (axfs2_volume_alloc_block(v, &new_block) != 0)
        return -1;
    uint8_t nb[AXFS2_BLOCK_SIZE];
    __builtin_memset(nb, 0, sizeof(nb));
    for (uint32_t i = m; i < n; i++) {
        __builtin_memcpy(nb + 8 + (i - m) * sizeof(struct axfs2_extent),
                         blk + 8 + i * sizeof(struct axfs2_extent),
                         sizeof(struct axfs2_extent));
    }
    axfs2_extent_leaf_set_entry_count(nb, n - m);
    axfs2_block_set_checksum(nb);
    if (write_block(v, new_block, nb) != 0)
        return -1;

    for (uint32_t i = m; i < n; i++) {
        __builtin_memset(blk + 8 + i * sizeof(struct axfs2_extent), 0,
                         sizeof(struct axfs2_extent));
    }
    axfs2_extent_leaf_set_entry_count(blk, m);
    axfs2_block_set_checksum(blk);
    if (write_block(v, leaf_block, blk) != 0)
        return -1;

    if (index_insert(v, root_block, key, new_block) != 0)
        return -1;
    return 0;
}

/* Insert an extent into a leaf that is known to have room.
   The extent must not overlap an existing extent. Returns 0 on
   success, -1 on invalid input or overlap. */
static int leaf_insert(struct axfs2_volume *v, uint64_t leaf_block,
                       uint64_t logical_start, uint64_t physical_start,
                       uint32_t block_count)
{
    uint8_t blk[AXFS2_BLOCK_SIZE];
    if (read_block(v, leaf_block, blk) != 0)
        return -1;
    uint32_t n = axfs2_extent_leaf_entry_count(blk);
    if (n >= AXFS2_EXTENT_LEAF_MAX)
        return -1;

    /* Locate the insertion position and reject overlaps. */
    uint32_t pos = n;
    for (uint32_t i = 0; i < n; i++) {
        struct axfs2_extent *e = (struct axfs2_extent *)
            (blk + 8 + i * sizeof(struct axfs2_extent));
        if (e->logical_start > logical_start) {
            pos = i;
            break;
        }
    }
    if (pos > 0) {
        struct axfs2_extent *e = (struct axfs2_extent *)
            (blk + 8 + (pos - 1) * sizeof(struct axfs2_extent));
        if (logical_start < e->logical_start + e->block_count)
            return -1;
    }
    if (pos < n) {
        struct axfs2_extent *e = (struct axfs2_extent *)
            (blk + 8 + pos * sizeof(struct axfs2_extent));
        if (logical_start + block_count > e->logical_start)
            return -1;
    }

    /* Make room: shift the tail one slot up. */
    for (uint32_t i = n; i > pos; i--) {
        __builtin_memcpy(blk + 8 + i * sizeof(struct axfs2_extent),
                         blk + 8 + (i - 1) * sizeof(struct axfs2_extent),
                         sizeof(struct axfs2_extent));
    }
    struct axfs2_extent ne;
    __builtin_memset(&ne, 0, sizeof(ne));
    ne.logical_start = logical_start;
    ne.physical_start = physical_start;
    ne.block_count = block_count;
    __builtin_memcpy(blk + 8 + pos * sizeof(struct axfs2_extent), &ne,
                     sizeof(ne));
    axfs2_extent_leaf_set_entry_count(blk, n + 1);
    axfs2_block_set_checksum(blk);
    if (write_block(v, leaf_block, blk) != 0)
        return -1;
    return 0;
}

int axfs2_extent_tree_init(struct axfs2_volume *v, uint64_t *root_block)
{
    if (!v || !root_block)
        return -1;
    uint64_t block = 0;
    if (axfs2_volume_alloc_block(v, &block) != 0)
        return -1;
    uint8_t blk[AXFS2_BLOCK_SIZE];
    __builtin_memset(blk, 0, sizeof(blk));
    axfs2_index_set_entry_count(blk, 0);
    axfs2_block_set_checksum(blk);
    if (write_block(v, block, blk) != 0)
        return -1;
    *root_block = block;
    return 0;
}

/* Insert an extent (logical_start, physical_start, block_count).
   The extent must not overlap an existing extent. Returns 0 on
   success, -1 on invalid input, overlap, or a full index. */
int axfs2_extent_tree_insert(struct axfs2_volume *v, uint64_t root_block,
                             uint64_t logical_start, uint64_t physical_start,
                             uint32_t block_count)
{
    if (!v || block_count == 0)
        return -1;
    axfs2_volume_note_parent(v, root_block);
    uint64_t leaf_block = 0;
    if (find_leaf_for(v, root_block, logical_start, &leaf_block) != 0)
        return -1;
    /* If the target leaf is full, split it; the new extent may
       then belong to the tail leaf. */
    for (;;) {
        uint32_t n = 0;
        if (leaf_entry_count(v, leaf_block, &n) != 0)
            return -1;
        if (n < AXFS2_EXTENT_LEAF_MAX)
            break;
        if (split_leaf(v, root_block, leaf_block) != 0)
            return -1;
        /* Re-select the leaf for logical_start. */
        if (find_leaf_for(v, root_block, logical_start, &leaf_block) != 0)
            return -1;
    }
    return leaf_insert(v, leaf_block, logical_start, physical_start,
                       block_count);
}

/* Find the extent containing logical block `logical`.
   Returns 0 and fills *phys_start / *block_count when found,
   -1 when logical is a hole. */
int axfs2_extent_tree_lookup(struct axfs2_volume *v, uint64_t root_block,
                             uint64_t logical, uint64_t *phys_start,
                             uint32_t *block_count)
{
    if (!v || !phys_start || !block_count)
        return -1;
    uint8_t idx_blk[AXFS2_BLOCK_SIZE];
    if (read_block(v, root_block, idx_blk) != 0)
        return -1;
    int best = index_find_le(idx_blk, logical);
    if (best < 0)
        return -1;
    uint64_t leaf_block = axfs2_index_entry_at(idx_blk, (uint32_t)best)->child;
    uint8_t leaf_blk[AXFS2_BLOCK_SIZE];
    if (read_block(v, leaf_block, leaf_blk) != 0)
        return -1;
    uint32_t n = axfs2_extent_leaf_entry_count(leaf_blk);
    for (uint32_t i = 0; i < n; i++) {
        struct axfs2_extent *e = (struct axfs2_extent *)
            (leaf_blk + 8 + i * sizeof(struct axfs2_extent));
        if (logical >= e->logical_start &&
            logical < e->logical_start + e->block_count) {
            /* Validate the on-disk extent range against the volume
               before handing out a physical block: a crafted extent
               pointed reads/writes at arbitrary device blocks. */
            uint64_t off = logical - e->logical_start;
            if (e->physical_start >= v->total_blocks ||
                off >= v->total_blocks - e->physical_start ||
                e->block_count > v->total_blocks - e->physical_start)
                return -1;
            *phys_start = e->physical_start + off;
            *block_count = e->block_count;
            return 0;
        }
        if (logical < e->logical_start)
            break;
    }
    return -1;
}

/* Copy all extent records of the tree into out, in key
   order. Returns the number of extents copied, or -1 if
   there are more than max. */
int axfs2_extent_tree_collect(struct axfs2_volume *v, uint64_t root_block,
                              struct axfs2_extent *out, uint32_t max)
{
    if (!v || !out || max == 0)
        return -1;
    uint32_t n = 0;
    uint8_t idx_blk[AXFS2_BLOCK_SIZE];
    if (read_block(v, root_block, idx_blk) != 0)
        return -1;
    uint32_t n_idx = axfs2_index_entry_count(idx_blk);
    for (uint32_t i = 0; i < n_idx; i++) {
        const struct axfs2_index_entry *ie = axfs2_index_entry_at(idx_blk, i);
        uint64_t leaf_block = ie->child;
        uint8_t leaf_blk[AXFS2_BLOCK_SIZE];
        if (read_block(v, leaf_block, leaf_blk) != 0)
            return -1;
        uint32_t n_leaf = axfs2_extent_leaf_entry_count(leaf_blk);
        for (uint32_t j = 0; j < n_leaf; j++) {
            if (n >= max)
                return -1;
            struct axfs2_extent *e = (struct axfs2_extent *)
                (leaf_blk + 8 + j * sizeof(struct axfs2_extent));
            out[n++] = *e;
        }
    }
    return (int)n;
}

/* Remove the extent whose logical_start is `logical_start`.
   Returns 0 on success, -1 if no such extent exists. */
int axfs2_extent_tree_remove(struct axfs2_volume *v, uint64_t root_block,
                             uint64_t logical_start)
{
    if (!v)
        return -1;
    axfs2_volume_note_parent(v, root_block);
    uint64_t leaf_block = 0;
    if (find_leaf_for(v, root_block, logical_start, &leaf_block) != 0)
        return -1;
    uint8_t blk[AXFS2_BLOCK_SIZE];
    if (read_block(v, leaf_block, blk) != 0)
        return -1;
    uint32_t n = axfs2_extent_leaf_entry_count(blk);
    uint32_t pos = n;
    for (uint32_t i = 0; i < n; i++) {
        struct axfs2_extent *e = (struct axfs2_extent *)
            (blk + 8 + i * sizeof(struct axfs2_extent));
        if (e->logical_start == logical_start) {
            pos = i;
            break;
        }
        if (e->logical_start > logical_start)
            break;
    }
    if (pos == n)
        return -1;
    for (uint32_t i = pos; i + 1 < n; i++) {
        __builtin_memcpy(blk + 8 + i * sizeof(struct axfs2_extent),
                         blk + 8 + (i + 1) * sizeof(struct axfs2_extent),
                         sizeof(struct axfs2_extent));
    }
    /* Zero the vacated slot (the last one, now past the count). */
    __builtin_memset(blk + 8 + (n - 1) * sizeof(struct axfs2_extent), 0,
                     sizeof(struct axfs2_extent));
    axfs2_extent_leaf_set_entry_count(blk, n - 1);
    axfs2_block_set_checksum(blk);
    if (write_block(v, leaf_block, blk) != 0)
        return -1;
    return 0;
}
