#include "volume.h"
#include "checksum.h"
#include "extent_index.h"
#include "extent.h"
#include "extent_leaf.h"

/* Volume creation, opening, and block allocation.
   The on-disk layout follows axiomefs2.md:
   block 0     primary superblock
   block 1     backup superblock (copy of block 0)
   block 2..   group descriptor table (gdt_block)
   then        inode table blocks
   then        one bitmap block per group
   the rest    free data blocks */

/* Forward declarations of the block-count helpers below. */
static uint64_t inode_table_block_count(uint64_t inode_count);
static uint64_t gdt_block_count(uint64_t group_count);

static int read_block(struct axfs2_volume *v, uint64_t block,
                      void *buf)
{
    return axfs2_volume_read_block(v, block, buf);
}

static int write_block(struct axfs2_volume *v, uint64_t block,
                       const void *buf)
{
    return axfs2_volume_write_block(v, block, buf);
}

void axfs2_volume_note_parent(struct axfs2_volume *v, uint64_t index_block)
{
    if (!v || !index_block)
        return;
    for (uint32_t i = 0; i < v->tx_parent_count; i++)
        if (v->tx_parents[i] == index_block)
            return;
    if (v->tx_parent_count >=
        sizeof(v->tx_parents) / sizeof(v->tx_parents[0])) {
        v->tx_parents_overflow = 1;
        return;
    }
    v->tx_parents[v->tx_parent_count++] = index_block;
}

/* Resolve block through the copy-on-write remap.
   Returns the block that block currently maps to. */
uint64_t axfs2_volume_resolve(const struct axfs2_volume *v,
                               uint64_t block)
{
    if (!v)
        return block;
    for (uint32_t i = 0; i < v->cow_count; i++) {
        if (v->cow_old[i] == block)
            return v->cow_new[i];
    }
    return block;
}

static int block_is_remapped(const struct axfs2_volume *v, uint64_t block)
{
    if (!v)
        return 0;
    for (uint32_t i = 0; i < v->cow_count; i++) {
        if (v->cow_old[i] == block)
            return 1;
    }
    return 0;
}

/* Is `block` currently allocated (bitmap bit set)? */
static int block_is_allocated(const struct axfs2_volume *v,
                               uint64_t block)
{
    if (!v || block >= v->total_blocks)
        return 0;
    uint64_t g = block / v->blocks_per_group;
    uint64_t i = block % v->blocks_per_group;
    uint64_t bb = axfs2_volume_bitmap_block(v, g);
    uint8_t blk[AXFS2_BLOCK_SIZE];
    if (axfs2_blk_read(v->ops, v->ctx, bb, blk, AXFS2_BLOCK_SIZE) != 0)
        return 0;
    return (blk[i / 8] & (1u << (i % 8))) != 0;
}

/* Is `block` one of the group bitmap blocks? */
static int block_is_bitmap(const struct axfs2_volume *v,
                           uint64_t block)
{
    if (!v)
        return 0;
    for (uint64_t g = 0; g < v->group_count; g++) {
        if (block == axfs2_volume_bitmap_block(v, g))
            return 1;
    }
    return 0;
}

/* A block is copy-on-write eligible when it is allocated,
   is not a bitmap block and is not a superblock block. */
static int block_is_cow_eligible(const struct axfs2_volume *v,
                                  uint64_t block)
{
    if (block == 0 || block == 1)
        return 0;
    if (block_is_bitmap(v, block))
        return 0;
    /* The inode table is excluded too: it is fixed-layout metadata
       whose location anchors the bitmap derivation
       (bitmap = inode_table_block + table blocks + group), so a
       CoW move would misdirect every bitmap access. Inode records
       are still staged until commit, so aborts discard them. */
    uint64_t it_blocks = inode_table_block_count(v->inode_count);
    if (block >= v->inode_table_block &&
        block < v->inode_table_block + it_blocks)
        return 0;
    return block_is_allocated(v, block);
}

int axfs2_volume_cow_block(struct axfs2_volume *v, uint64_t block,
                           uint64_t *out)
{
    if (!v || !out || !v->transaction_active)
        return -1;
    uint64_t resolved = axfs2_volume_resolve(v, block);
    if (resolved != block) {
        *out = resolved;
        return 0;
    }
    if (v->cow_count >= AXFS2_COW_MAX)
        return -1;
    uint64_t new_block = 0;
    if (axfs2_volume_alloc_block(v, &new_block) != 0)
        return -1;
    /* Copy the current content of the block into the new
       block so that the new block carries the
       pre-transaction content. */
    uint8_t blk[AXFS2_BLOCK_SIZE];
    if (read_block(v, block, blk) != 0)
        return -1;
    if (write_block(v, new_block, blk) != 0)
        return -1;
    v->cow_old[v->cow_count] = block;
    v->cow_new[v->cow_count] = new_block;
    v->cow_count++;
    *out = new_block;
    return 0;
}

int axfs2_volume_read_block(struct axfs2_volume *v, uint64_t block,
                            void *buf)
{
    block = axfs2_volume_resolve(v, block);
    if (v->transaction_active) {
        for (uint32_t i = 0; i < v->tx_stage_count; i++) {
            if (v->tx_stages[i].block == block) {
                __builtin_memcpy(buf, v->tx_stages[i].buf,
                                 AXFS2_BLOCK_SIZE);
                return 0;
            }
        }
    }
    return axfs2_blk_read(v->ops, v->ctx, block, buf, AXFS2_BLOCK_SIZE);
}

int axfs2_volume_write_block(struct axfs2_volume *v, uint64_t block,
                             const void *buf)
{
    block = axfs2_volume_resolve(v, block);
    if (v->transaction_active) {
        if (!block_is_remapped(v, block) &&
            block_is_cow_eligible(v, block)) {
            uint64_t new_block = 0;
            if (axfs2_volume_cow_block(v, block, &new_block) != 0)
                return -1;
            block = new_block;
        }
    }
    if (v->transaction_active) {
        for (uint32_t i = 0; i < v->tx_stage_count; i++) {
            if (v->tx_stages[i].block == block) {
                __builtin_memcpy(v->tx_stages[i].buf, buf,
                                 AXFS2_BLOCK_SIZE);
                return 0;
            }
        }
        if (v->tx_stage_count >= AXFS2_TX_STAGE_MAX)
            return -1;
        v->tx_stages[v->tx_stage_count].block = block;
        __builtin_memcpy(v->tx_stages[v->tx_stage_count].buf, buf,
                         AXFS2_BLOCK_SIZE);
        v->tx_stage_count++;
        return 0;
    }
    return axfs2_blk_write(v->ops, v->ctx, block, buf, AXFS2_BLOCK_SIZE);
}

int axfs2_volume_tx_flush(struct axfs2_volume *v)
{
    for (uint32_t i = 0; i < v->tx_stage_count; i++) {
        if (axfs2_blk_write(v->ops, v->ctx, v->tx_stages[i].block,
                            v->tx_stages[i].buf,
                            AXFS2_BLOCK_SIZE) != 0)
            return -1;
    }
    v->tx_stage_count = 0;
    return 0;
}

void axfs2_volume_tx_discard(struct axfs2_volume *v)
{
    v->tx_stage_count = 0;
}

/* Stage a block write under `block` without triggering
   copy-on-write. Used by the repoint pass, which fixes
   references in already-resolved blocks. */
static int stage_block_nocow(struct axfs2_volume *v, uint64_t block,
                              const void *buf)
{
    if (v->transaction_active) {
        for (uint32_t i = 0; i < v->tx_stage_count; i++) {
            if (v->tx_stages[i].block == block) {
                __builtin_memcpy(v->tx_stages[i].buf, buf,
                                 AXFS2_BLOCK_SIZE);
                return 0;
            }
        }
        if (v->tx_stage_count >= AXFS2_TX_STAGE_MAX)
            return -1;
        v->tx_stages[v->tx_stage_count].block = block;
        __builtin_memcpy(v->tx_stages[v->tx_stage_count].buf, buf,
                         AXFS2_BLOCK_SIZE);
        v->tx_stage_count++;
        return 0;
    }
    return axfs2_blk_write(v->ops, v->ctx, block, buf,
                           AXFS2_BLOCK_SIZE);
}

/* Repoint all references from the old block numbers to
   the CoW copies using the remap, and free the old
   blocks (clear their bitmap bits). Block writes made
   here stage without copy-on-write: the repoint fixes
   references in already-resolved blocks. */
int axfs2_volume_repoint(struct axfs2_volume *v)
{
    if (!v)
        return -1;

    /* 1. Volume geometry fields. */
    v->gdt_block = axfs2_volume_resolve(v, v->gdt_block);
    v->inode_table_block = axfs2_volume_resolve(v, v->inode_table_block);

    uint8_t blk[AXFS2_BLOCK_SIZE];

    /* 2. Superblock (blocks 0 and 1). */
    for (int b = 0; b < 2; b++) {
        if (read_block(v, (uint64_t)b, blk) != 0)
            return -1;
        struct axfs2_superblock *sb = (struct axfs2_superblock *)blk;
        uint64_t gd = axfs2_volume_resolve(v, sb->gdt_block);
        uint64_t it = axfs2_volume_resolve(v, sb->inode_table_block);
        int changed = 0;
        if (sb->gdt_block != gd) {
            sb->gdt_block = gd;
            changed = 1;
        }
        if (sb->inode_table_block != it) {
            sb->inode_table_block = it;
            changed = 1;
        }
        if (changed) {
            axfs2_superblock_set_checksum(blk);
            if (stage_block_nocow(v, (uint64_t)b, blk) != 0)
                return -1;
        }
    }

    /* 3. GDT: bitmap_block per group. */
    uint64_t gdt_blocks = gdt_block_count(v->group_count);
    for (uint64_t b = v->gdt_block; b < v->gdt_block + gdt_blocks; b++) {
        if (read_block(v, b, blk) != 0)
            return -1;
        int changed = 0;
        for (uint32_t g = 0; g < v->group_count; g++) {
            uint32_t off =
                (uint32_t)((g * sizeof(struct axfs2_group_desc)) %
                           AXFS2_BLOCK_SIZE);
            if (off + sizeof(struct axfs2_group_desc) > AXFS2_BLOCK_SIZE)
                continue;
            struct axfs2_group_desc *gd =
                (struct axfs2_group_desc *)(blk + off);
            uint64_t bb = axfs2_volume_resolve(v, gd->bitmap_block);
            if (gd->bitmap_block != bb) {
                gd->bitmap_block = bb;
                changed = 1;
            }
        }
        if (changed) {
            axfs2_block_set_checksum(blk);
            if (stage_block_nocow(v, b, blk) != 0)
                return -1;
        }
    }

    /* 4. Inode records: extent_root, xattr_root. Store
       the updated records without copy-on-write. The table is
       scanned block by block (one device read per table block,
       not per inode); free slots (record inode_number != index)
       are skipped. */
    {
        uint64_t nblocks = inode_table_block_count(v->inode_count);
        uint64_t per_block = AXFS2_BLOCK_SIZE / sizeof(struct axfs2_inode);
        for (uint64_t b = 0; b < nblocks; b++) {
            uint64_t block = v->inode_table_block + b;
            if (read_block(v, block, blk) != 0)
                return -1;
            int changed = 0;
            for (uint64_t s = 0; s < per_block; s++) {
                uint64_t ino = b * per_block + s;
                if (ino >= v->inode_count)
                    break;
                struct axfs2_inode *in =
                    (struct axfs2_inode *)(blk + s * sizeof(*in));
                if (in->inode_number != ino)
                    continue;   /* free slot */
                uint64_t er = axfs2_volume_resolve(v, in->extent_root);
                uint64_t xr = axfs2_volume_resolve(v, in->xattr_root);
                if (er != in->extent_root || xr != in->xattr_root) {
                    in->extent_root = er;
                    in->xattr_root = xr;
                    axfs2_inode_set_checksum((uint8_t *)in);
                    changed = 1;
                }
            }
            if (changed) {
                if (stage_block_nocow(v, block, blk) != 0)
                    return -1;
            }
        }
    }

    /* 5. Index entries: child (dir, xattr and extent
       tree index blocks). Fast path: patch only the index blocks
       noted by the tree ops this transaction (tx_parents) — with
       full-scan fallback when nothing was noted or the note list
       overflowed. */
    if (!v->tx_parents_overflow && v->tx_parent_count > 0) {
        for (uint32_t pi = 0; pi < v->tx_parent_count; pi++) {
            uint64_t root = axfs2_volume_resolve(v, v->tx_parents[pi]);
            if (read_block(v, root, blk) != 0)
                return -1;
            uint32_t n = axfs2_index_entry_count(blk);
            int changed = 0;
            for (uint32_t i = 0; i < n; i++) {
                struct axfs2_index_entry *e =
                    (struct axfs2_index_entry *)
                    (blk + 8 + i * sizeof(struct axfs2_index_entry));
                uint64_t child = axfs2_volume_resolve(v, e->child);
                if (child != e->child) {
                    e->child = (uint32_t)child;
                    changed = 1;
                }
            }
            if (changed) {
                axfs2_index_set_entry_count(blk, n);
                axfs2_block_set_checksum(blk);
                if (stage_block_nocow(v, root, blk) != 0)
                    return -1;
            }
        }
    } else {
        /* Full scan (fallback): read the roots from the step-4
           staged records and patch every index block. */
        uint64_t nblocks = inode_table_block_count(v->inode_count);
        uint64_t per_block = AXFS2_BLOCK_SIZE / sizeof(struct axfs2_inode);
        for (uint64_t b = 0; b < nblocks; b++) {
            if (read_block(v, v->inode_table_block + b, blk) != 0)
                return -1;
            for (uint64_t s = 0; s < per_block; s++) {
                uint64_t ino = b * per_block + s;
                if (ino >= v->inode_count)
                    break;
                struct axfs2_inode *in =
                    (struct axfs2_inode *)(blk + s * sizeof(*in));
                if (in->inode_number != ino)
                    continue;   /* free slot */
                uint64_t roots[2] = { in->extent_root, in->xattr_root };
                for (int r = 0; r < 2; r++) {
                    uint64_t root = roots[r];
                    if (root == 0)
                        continue;
                    /* Re-read the index block into a scratch
                       buffer: `blk` holds the inode table block. */
                    uint8_t iblk[AXFS2_BLOCK_SIZE];
                    if (read_block(v, root, iblk) != 0)
                        return -1;
                    uint32_t n = axfs2_index_entry_count(iblk);
                    int changed = 0;
                    for (uint32_t i = 0; i < n; i++) {
                        struct axfs2_index_entry *e =
                            (struct axfs2_index_entry *)
                            (iblk + 8 + i * sizeof(struct axfs2_index_entry));
                        uint64_t child = axfs2_volume_resolve(v, e->child);
                        if (child != e->child) {
                            e->child = (uint32_t)child;
                            changed = 1;
                        }
                    }
                    if (changed) {
                        axfs2_index_set_entry_count(iblk, n);
                        axfs2_block_set_checksum(iblk);
                        if (stage_block_nocow(v, root, iblk) != 0)
                            return -1;
                    }
                }
            }
        }
    }

    /* 6. Free the old blocks: clear their bitmap bits. */
    for (uint32_t i = 0; i < v->cow_count; i++) {
        if (axfs2_volume_free_block(v, v->cow_old[i]) != 0)
            return -1;
    }
    return 0;
}

/* Mark `block` as referenced in the seen bitmap.
   Returns -1 when the block is out of range. */
static int ref_mark(uint8_t *seen, uint64_t total, uint64_t block)
{
    if (block >= total)
        return -1;
    seen[block / 8] |= (uint8_t)(1u << (block % 8));
    return 0;
}

static int ref_test(const uint8_t *seen, uint64_t block)
{
    return (seen[block / 8] >> (block % 8)) & 1u;
}

/* Collect the blocks referenced by the index entries of
   the tree rooted at `root`. If `is_extent_tree` is set,
   the leaf blocks are extent leaf blocks and their data
   blocks are collected as well. */
static int collect_tree_refs(struct axfs2_volume *v, uint64_t root,
                             int is_extent_tree, uint8_t *seen,
                             uint64_t total)
{
    uint8_t idx_blk[AXFS2_BLOCK_SIZE];
    if (read_block(v, root, idx_blk) != 0)
        return -1;
    uint32_t n = axfs2_index_entry_count(idx_blk);
    for (uint32_t i = 0; i < n; i++) {
        const struct axfs2_index_entry *e =
            axfs2_index_entry_at(idx_blk, i);
        if (ref_mark(seen, total, e->child) != 0)
            return -1;
        if (is_extent_tree) {
            uint8_t leaf_blk[AXFS2_BLOCK_SIZE];
            if (read_block(v, e->child, leaf_blk) != 0)
                return -1;
            uint32_t nleaf = axfs2_extent_leaf_entry_count(leaf_blk);
            for (uint32_t j = 0; j < nleaf; j++) {
                const struct axfs2_extent *ex =
                    (const struct axfs2_extent *)
                    (leaf_blk + 8 + j * sizeof(struct axfs2_extent));
                for (uint64_t k = 0; k < ex->block_count; k++) {
                    if (ref_mark(seen, total,
                                  ex->physical_start + k) != 0)
                        return -1;
                }
            }
        }
    }
    return 0;
}

/* Collect all block references of inode `ino`'s trees. */
static int collect_inode_refs(struct axfs2_volume *v, uint32_t ino,
                              uint8_t *seen, uint64_t total)
{
    struct axfs2_inode in;
    if (axfs2_inode_load(v, ino, &in) != 0)
        return 0;   /* record not allocated: nothing to add */
    if (in.extent_root) {
        if (ref_mark(seen, total, in.extent_root) != 0)
            return -1;
        /* A file or symlink inode's extent_root is an extent tree
           (symlink targets are stored as extent file data); a
           directory's extent_root is a directory tree. Symlinks must
           descend into leaf data blocks too, or the reclaim pass
           frees live target blocks to the allocator. */
        if (collect_tree_refs(v, in.extent_root,
                              in.in_type == AXFS2_INODE_FILE ||
                              in.in_type == AXFS2_INODE_SYMLINK,
                              seen, total) != 0)
            return -1;
    }
    if (in.xattr_root) {
        if (ref_mark(seen, total, in.xattr_root) != 0)
            return -1;
        if (collect_tree_refs(v, in.xattr_root, 0,
                              seen, total) != 0)
            return -1;
    }
    return 0;
}

/* Reclaim orphaned blocks: clear the bitmap bits of every
   allocated block that no structure references. Called at
   open (recovery) — see axiomefs2-cow-design.md section 8. */
int axfs2_volume_reclaim_orphans(struct axfs2_volume *v)
{
    if (!v || !v->ops || !v->total_blocks)
        return -1;
    uint64_t total = v->total_blocks;
    /* One bit per block. Kept in a static buffer, not a stack VLA: at
       mount time this runs on the kernel bootstrap stack under several
       4 KiB block-buffer frames, and a volume-sized VLA overflows it,
       silently corrupting whatever lives below the stack. The cap is
       1M blocks (4 GiB); larger volumes fail the open cleanly instead.
       Not re-entrant: opens are serialized by callers. */
    static uint8_t seen_buf[128 * 1024];
    uint64_t seen_bytes = (total + 7) / 8;
    if (seen_bytes > sizeof(seen_buf))
        return -1;
    uint8_t *seen = seen_buf;
    __builtin_memset(seen, 0, seen_bytes);

    /* Superblock blocks 0 and 1. */
    if (ref_mark(seen, total, 0) != 0 ||
        ref_mark(seen, total, 1) != 0)
        return -1;
    /* GDT blocks. */
    uint64_t gdt_blocks = gdt_block_count(v->group_count);
    for (uint64_t b = v->gdt_block; b < v->gdt_block + gdt_blocks; b++) {
        if (ref_mark(seen, total, b) != 0)
            return -1;
    }
    /* Inode table blocks. */
    uint64_t it_blocks = inode_table_block_count(v->inode_count);
    for (uint64_t b = v->inode_table_block;
         b < v->inode_table_block + it_blocks; b++) {
        if (ref_mark(seen, total, b) != 0)
            return -1;
    }
    /* Bitmap blocks. */
    for (uint64_t g = 0; g < v->group_count; g++) {
        if (ref_mark(seen, total,
                      axfs2_volume_bitmap_block(v, g)) != 0)
            return -1;
    }
    /* Inode trees (extent roots, xattr roots and their
       index children, plus extent data blocks). */
    for (uint32_t ino = 0; ino < v->inode_count; ino++) {
        if (collect_inode_refs(v, ino, seen, total) != 0)
            return -1;
    }

    /* Rebuild bitmap marks from the committed reference set BEFORE
       freeing anything: bitmap blocks are updated in place ahead of
       the superblock commit point, so a power loss mid-update can
       leave live blocks marked free - the allocator would then hand
       a live block to a new file. Union `seen` into the on-disk
       bitmaps (CRC-stamped like alloc/free paths) so the allocator
       can never reuse a referenced block after such a tear. */
    for (uint64_t g = 0; g < v->group_count; g++) {
        uint64_t bb = axfs2_volume_bitmap_block(v, g);
        uint8_t bm[AXFS2_BLOCK_SIZE];
        if (axfs2_blk_read(v->ops, v->ctx, bb,
                           bm, AXFS2_BLOCK_SIZE) != 0)
            return -1;
        uint64_t start = g * v->blocks_per_group;
        uint64_t limit = total - start;
        if (limit > v->blocks_per_group)
            limit = v->blocks_per_group;
        int changed = 0;
        for (uint64_t i = 0; i < limit; i++) {
            uint64_t bit = 1u << (i % 8);
            if (ref_test(seen, start + i) && !(bm[i / 8] & bit)) {
                bm[i / 8] |= (uint8_t)bit;
                changed = 1;
            }
        }
        if (changed) {
            axfs2_block_set_checksum(bm);
            if (write_block(v, bb, bm) != 0)
                return -1;
        }
    }

    /* Free every allocated block that is not referenced.
       Each group bitmap is read once (block_is_allocated
       would re-read it per block). */
    for (uint64_t g = 0; g < v->group_count; g++) {
        uint64_t bb = axfs2_volume_bitmap_block(v, g);
        uint8_t bm[AXFS2_BLOCK_SIZE];
        if (axfs2_blk_read(v->ops, v->ctx, bb,
                           bm, AXFS2_BLOCK_SIZE) != 0)
            return -1;
        uint64_t start = g * v->blocks_per_group;
        uint64_t limit = total - start;
        if (limit > v->blocks_per_group)
            limit = v->blocks_per_group;
        for (uint64_t i = 0; i < limit; i++) {
            if (!(bm[i / 8] & (1u << (i % 8))))
                continue;
            uint64_t b = start + i;
            if (!ref_test(seen, b)) {
                if (axfs2_volume_free_block(v, b) != 0)
                    return -1;
            }
        }
    }
    return 0;
}

static uint64_t inode_table_block_count(uint64_t inode_count)
{
    return (inode_count * sizeof(struct axfs2_inode) + AXFS2_BLOCK_SIZE - 1) /
           AXFS2_BLOCK_SIZE;
}

static uint64_t gdt_block_count(uint64_t group_count)
{
    return (group_count * sizeof(struct axfs2_group_desc) + AXFS2_BLOCK_SIZE - 1) /
           AXFS2_BLOCK_SIZE;
}

int axfs2_volume_create(struct axfs2_volume *v,
                        const struct axfs2_block_ops *ops, void *ctx,
                        uint64_t total_blocks, uint64_t inode_count)
{
    if (!v || !ops || total_blocks < 5)
        return -1;
    __builtin_memset(v, 0, sizeof(*v));
    v->ops = ops;
    v->ctx = ctx;
    v->total_blocks = total_blocks;
    v->blocks_per_group = AXFS2_BLOCKS_PER_GROUP;
    v->group_count = (total_blocks + v->blocks_per_group - 1) / v->blocks_per_group;
    v->inode_count = inode_count;
    v->root_inode = 0;
    v->transaction_id = 0;

    v->gdt_block = 2;
    uint64_t gdt_blocks = gdt_block_count(v->group_count);
    v->inode_table_block = v->gdt_block + gdt_blocks;
    uint64_t n_inode_blocks = inode_table_block_count(inode_count);
    if (n_inode_blocks == 0)
        n_inode_blocks = 1;   /* the inode table starts with one block */
    /* First block that is not used by metadata. */
    uint64_t first_free = v->inode_table_block + n_inode_blocks + v->group_count;
    if (first_free > total_blocks)
        return -1;

    /* Superblock at block 0, backup copy at block 1. */
    struct axfs2_superblock sb;
    __builtin_memset(&sb, 0, sizeof(sb));
    __builtin_memcpy(sb.magic, AXFS2_MAGIC, 6);
    sb.format_version = AXFS2_FORMAT_VERSION;
    sb.block_size = AXFS2_BLOCK_SIZE;
    sb.total_blocks = total_blocks;
    sb.blocks_per_group = v->blocks_per_group;
    sb.group_count = v->group_count;
    sb.gdt_block = v->gdt_block;
    sb.inode_table_block = v->inode_table_block;
    sb.inode_count = inode_count;
    sb.root_inode = 0;
    sb.transaction_id = 0;
    sb.free_block_count = total_blocks - first_free;
    sb.free_inode_count = 0;
    axfs2_superblock_set_checksum((uint8_t *)&sb);
    uint8_t blk[AXFS2_BLOCK_SIZE];
    __builtin_memcpy(blk, &sb, sizeof(sb));
    if (write_block(v, 0, blk) != 0)
        return -1;
    if (write_block(v, 1, blk) != 0)
        return -1;

    /* GDT. */
    for (uint64_t b = v->gdt_block; b < v->gdt_block + gdt_blocks; b++) {
        __builtin_memset(blk, 0, sizeof(blk));
        for (uint64_t g = 0; g < v->group_count; g++) {
            uint64_t abs_off = g * sizeof(struct axfs2_group_desc);
            if (abs_off / AXFS2_BLOCK_SIZE != b - v->gdt_block)
                continue;
            struct axfs2_group_desc gd;
            __builtin_memset(&gd, 0, sizeof(gd));
            gd.group_index = g;
            gd.bitmap_block = axfs2_volume_bitmap_block(v, g);
            gd.free_block_count = total_blocks - first_free;
            __builtin_memcpy(blk + (abs_off % AXFS2_BLOCK_SIZE), &gd,
                             sizeof(gd));
        }
        axfs2_block_set_checksum(blk);
        if (write_block(v, b, blk) != 0)
            return -1;
    }

    /* Inode table: zeroed blocks. */
    for (uint64_t b = v->inode_table_block;
         b < v->inode_table_block + n_inode_blocks; b++) {
        __builtin_memset(blk, 0, sizeof(blk));
        if (write_block(v, b, blk) != 0)
            return -1;
    }

    /* Group bitmaps: blocks below `first_free` are allocated. */
    for (uint64_t g = 0; g < v->group_count; g++) {
        uint64_t bb = axfs2_volume_bitmap_block(v, g);
        __builtin_memset(blk, 0, sizeof(blk));
        uint64_t group_start = g * v->blocks_per_group;
        uint64_t limit = total_blocks - group_start;
        if (limit > v->blocks_per_group)
            limit = v->blocks_per_group;
        for (uint64_t i = 0; i < limit; i++) {
            if (group_start + i < first_free)
                blk[i / 8] |= (uint8_t)(1u << (i % 8));
        }
        axfs2_block_set_checksum(blk);
        if (write_block(v, bb, blk) != 0)
            return -1;
    }
    return 0;
}

int axfs2_volume_open(struct axfs2_volume *v,
                       const struct axfs2_block_ops *ops, void *ctx)
{
    if (!v || !ops)
        return -1;
    uint8_t blk[AXFS2_BLOCK_SIZE];
    struct axfs2_superblock sb;
    /* The superblock read+validate is retried, then the backup
       superblock (block 1) is tried: a single transient device error
       or a torn primary write must not brick the mount (observed in
       the field as intermittent "volume_open failed" boots where the
       very next boot mounted fine). */
    int sb_ok = 0;
    for (int attempt = 0; attempt < 3 && !sb_ok; attempt++)
    {
        if (axfs2_blk_read(ops, ctx, 0, blk, AXFS2_BLOCK_SIZE) == 0 &&
            axfs2_superblock_check(blk, &sb) == 0)
            sb_ok = 1;
    }
    for (int attempt = 0; attempt < 3 && !sb_ok; attempt++)
    {
        if (axfs2_blk_read(ops, ctx, 1, blk, AXFS2_BLOCK_SIZE) == 0 &&
            axfs2_superblock_check(blk, &sb) == 0)
            sb_ok = 1;
    }
    if (!sb_ok)
        return -1;
    __builtin_memset(v, 0, sizeof(*v));
    v->ops = ops;
    v->ctx = ctx;
    v->total_blocks = sb.total_blocks;
    v->blocks_per_group = sb.blocks_per_group;
    v->group_count = sb.group_count;
    v->gdt_block = sb.gdt_block;
    v->inode_table_block = sb.inode_table_block;
    v->inode_count = sb.inode_count;
    v->root_inode = sb.root_inode;
    v->transaction_id = sb.transaction_id;
    /* Geometry validation: superblock_check verifies the CRC and
       group math, but gdt/inode-table/root fields were copied
       verbatim - a crafted SB pointed table reads/writes at
       attacker-chosen LBAs. Require every region inside the volume
       and the inode table fully contained. */
    {
        uint64_t it_blocks = inode_table_block_count(v->inode_count);
        if (v->inode_count == 0 || v->root_inode >= v->inode_count ||
            v->gdt_block < 2 || v->gdt_block >= v->total_blocks ||
            v->inode_table_block < 2 ||
            v->inode_table_block >= v->total_blocks ||
            it_blocks > v->total_blocks - v->inode_table_block ||
            gdt_block_count(v->group_count) >
                v->total_blocks - v->gdt_block)
            return -1;
    }
    /* Recovery: reclaim blocks that no structure
       references (orphans from an interrupted
       transaction). Best-effort: reclaim scans every inode and tree
       (hundreds of device reads); one transient read error must not
       fail the whole mount — unreclaimed orphans merely stay
       allocated for this session, which is harmless read-only. */
    (void)axfs2_volume_reclaim_orphans(v);
    return 0;
}

int axfs2_volume_alloc_block(struct axfs2_volume *v, uint64_t *out)
{
    if (!v || !out)
        return -1;
    for (uint64_t g = 0; g < v->group_count; g++) {
        uint64_t bb = axfs2_volume_bitmap_block(v, g);
        uint8_t blk[AXFS2_BLOCK_SIZE];
        if (read_block(v, bb, blk) != 0)
            return -1;
        uint64_t group_start = g * v->blocks_per_group;
        uint64_t limit = v->total_blocks - group_start;
        if (limit > v->blocks_per_group)
            limit = v->blocks_per_group;
        for (uint64_t i = 0; i < limit; i++) {
            if (!(blk[i / 8] & (1u << (i % 8)))) {
                blk[i / 8] |= (uint8_t)(1u << (i % 8));
                axfs2_block_set_checksum(blk);
                if (write_block(v, bb, blk) != 0)
                    return -1;
                *out = group_start + i;
                return 0;
            }
        }
    }
    return -1;
}

int axfs2_volume_free_block(struct axfs2_volume *v, uint64_t block)
{
    if (!v || block >= v->total_blocks)
        return -1;
    uint64_t g = block / v->blocks_per_group;
    uint64_t i = block % v->blocks_per_group;
    uint64_t bb = axfs2_volume_bitmap_block(v, g);
    uint8_t blk[AXFS2_BLOCK_SIZE];
    if (read_block(v, bb, blk) != 0)
        return -1;
    if (!(blk[i / 8] & (1u << (i % 8))))
        return -1;   /* already free */
    blk[i / 8] &= (uint8_t)~(1u << (i % 8));
    axfs2_block_set_checksum(blk);
    if (write_block(v, bb, blk) != 0)
        return -1;
    return 0;
}

/* Write a fresh inode record of `in_type` into slot `ino` of the
   inode table block already in `blk` (updated in place). */
static void alloc_inode_record(uint8_t *blk, uint64_t in_off, uint32_t ino,
                               uint32_t in_type)
{
    struct axfs2_inode *in = (struct axfs2_inode *)(blk + in_off);
    /* Preserve monotonic generation across slot reuse: a stale open
       fd must not silently alias the new file in this slot (ABA).
       The freed marker record (free_inode) also bumps it. */
    uint64_t gen = in->generation + 1;
    __builtin_memset(in, 0, sizeof(*in));
    in->generation = gen;
    in->inode_number = ino;
    in->in_type = in_type;
    in->mode = 0644;
    in->uid = 0;
    in->gid = 0;
    in->link_count = 1;
    axfs2_inode_set_checksum((uint8_t *)in);
}

int axfs2_volume_alloc_inode(struct axfs2_volume *v, uint32_t in_type,
                             uint32_t *out)
{
    if (!v || !out || (in_type != AXFS2_INODE_FILE &&
                        in_type != AXFS2_INODE_DIR &&
                        in_type != AXFS2_INODE_SYMLINK))
        return -1;
    uint8_t blk[AXFS2_BLOCK_SIZE];

    /* Reuse the lowest free slot: a record whose inode_number does
       not equal its index (zeroed by format, or cleared by
       axfs2_volume_free_inode). Scan table blocks in memory so the
       scan costs one read per table block during a transaction
       (reads are staged-aware). */
    uint64_t nblocks = inode_table_block_count(v->inode_count);
    uint64_t per_block = AXFS2_BLOCK_SIZE / sizeof(struct axfs2_inode);
    for (uint64_t b = 0; b < nblocks; b++) {
        uint64_t block = v->inode_table_block + b;
        if (read_block(v, block, blk) != 0)
            return -1;
        for (uint64_t s = 0; s < per_block; s++) {
            uint64_t ino = b * per_block + s;
            if (ino >= v->inode_count)
                break;
            struct axfs2_inode *in =
                (struct axfs2_inode *)(blk + s * sizeof(*in));
            if (in->inode_number != ino) {
                alloc_inode_record(blk, s * sizeof(*in), (uint32_t)ino,
                                   in_type);
                if (write_block(v, block, blk) != 0)
                    return -1;
                *out = (uint32_t)ino;
                return 0;
            }
        }
    }

    /* No free slot: append. The inode table holds
       n_blocks * (block_size / inode_size) records; refuse once
       the table is full. */
    uint64_t capacity = nblocks * per_block;
    if (v->inode_count >= capacity)
        return -1;
    uint64_t off = v->inode_count * sizeof(struct axfs2_inode);
    uint64_t block = v->inode_table_block + off / AXFS2_BLOCK_SIZE;
    uint64_t in_off = off % AXFS2_BLOCK_SIZE;
    if (read_block(v, block, blk) != 0)
        return -1;
    alloc_inode_record(blk, in_off, (uint32_t)v->inode_count, in_type);
    if (write_block(v, block, blk) != 0)
        return -1;
    *out = (uint32_t)v->inode_count;
    v->inode_count++;
    return 0;
}

int axfs2_volume_free_inode(struct axfs2_volume *v, uint32_t ino)
{
    if (!v || ino >= v->inode_count || ino == v->root_inode)
        return -1;
    uint64_t off = (uint64_t)ino * sizeof(struct axfs2_inode);
    uint64_t block = v->inode_table_block + off / AXFS2_BLOCK_SIZE;
    uint64_t in_off = off % AXFS2_BLOCK_SIZE;
    uint8_t blk[AXFS2_BLOCK_SIZE];
    if (read_block(v, block, blk) != 0)
        return -1;
    struct axfs2_inode *in = (struct axfs2_inode *)(blk + in_off);
    if (in->inode_number != ino)
        return -1;   /* already free */
    uint64_t gen = in->generation + 1;
    __builtin_memset(in, 0, sizeof(*in));
    in->generation = gen;   /* stale open fds fail the gen check */
    /* A free slot is recognised by inode_number != index; use a
       marker no valid index can equal. */
    in->inode_number = 0xFFFFFFFFu;
    axfs2_inode_set_checksum((uint8_t *)in);
    return write_block(v, block, blk);
}

int axfs2_inode_load(struct axfs2_volume *v, uint32_t ino,
                      struct axfs2_inode *out)
{
    if (!v || !out || ino >= v->inode_count)
        return -1;
    /* The inode table holds 128-byte records; they never cross
       a block boundary. */
    uint64_t off = (uint64_t)ino * sizeof(struct axfs2_inode);
    uint64_t block = v->inode_table_block + off / AXFS2_BLOCK_SIZE;
    uint64_t in_off = off % AXFS2_BLOCK_SIZE;
    uint8_t blk[AXFS2_BLOCK_SIZE];
    if (read_block(v, block, blk) != 0)
        return -1;
    __builtin_memcpy(out, blk + in_off, sizeof(*out));
    /* Verify the per-record CRC before trusting any field: a torn
       inode-table write (in-place, pre-commit) must read as a free
       slot, not as a plausible-looking live inode. */
    if (axfs2_crc64((const uint8_t *)out, AXFS2_INODE_CHECKSUM_COVERAGE) !=
        out->checksum)
        return -1;
    if (out->inode_number != ino)
        return -1;
    return 0;
}

int axfs2_inode_put(struct axfs2_volume *v, uint32_t ino,
                     const struct axfs2_inode *in)
{
    if (!v || !in || ino >= v->inode_count)
        return -1;
    struct axfs2_inode rec = *in;
    axfs2_inode_set_checksum((uint8_t *)&rec);
    uint64_t off = (uint64_t)ino * sizeof(struct axfs2_inode);
    uint64_t block = v->inode_table_block + off / AXFS2_BLOCK_SIZE;
    uint64_t in_off = off % AXFS2_BLOCK_SIZE;
    uint8_t blk[AXFS2_BLOCK_SIZE];
    if (read_block(v, block, blk) != 0)
        return -1;
    __builtin_memcpy(blk + in_off, &rec, sizeof(rec));
    if (write_block(v, block, blk) != 0)
        return -1;
    return 0;
}
