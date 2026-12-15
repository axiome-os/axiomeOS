#ifndef AXFS2_CORE_VOLUME_H
#define AXFS2_CORE_VOLUME_H

#include <stdint.h>
#include <stddef.h>

#include "block_io.h"
#include "layout.h"
#include "superblock.h"
#include "inode.h"

/* Max blocks staged by the transaction overlay. Sized for a
   multi-block file write chunk (data is written direct, so the
   stages are metadata: bitmaps, CoW'd leaves/index, inode table). */
#define AXFS2_TX_STAGE_MAX 48

/* Max copy-on-write remap entries. */
#define AXFS2_COW_MAX 128

/* One staged block write from the active transaction. */
struct axfs2_tx_stage {
    uint64_t block;
    uint8_t buf[AXFS2_BLOCK_SIZE];
};

/* Runtime state of an AXFS2 volume. The on-disk layout is
   axiomefs2.md; this struct only mirrors the fields the core
   needs after open. */
struct axfs2_volume {
    const struct axfs2_block_ops *ops;
    void *ctx;
    uint64_t total_blocks;
    uint64_t blocks_per_group;
    uint64_t group_count;
    uint64_t gdt_block;
    uint64_t inode_table_block;
    uint64_t inode_count;
    uint64_t root_inode;
    uint64_t transaction_id;
    int transaction_active;

    /* Staged block writes from the active transaction. */
    struct axfs2_tx_stage tx_stages[AXFS2_TX_STAGE_MAX];
    uint32_t tx_stage_count;

    /* Copy-on-write remap: old block -> new block. */
    uint64_t cow_old[AXFS2_COW_MAX];
    uint64_t cow_new[AXFS2_COW_MAX];
    uint32_t cow_count;

    /* Index blocks that parent leaves written during the active
       transaction (noted by the dir/extent/xattr tree ops). The
       commit repoint patches child pointers in exactly these
       index blocks instead of scanning every inode's tree;
       tx_parents_overflow forces the full-scan fallback. */
    uint64_t tx_parents[32];
    uint32_t tx_parent_count;
    int tx_parents_overflow;
};

/* Record `index_block` as a parent index written this transaction
   (see tx_parents). Tree mutation entry points call this with
   their root block. */
void axfs2_volume_note_parent(struct axfs2_volume *v,
                              uint64_t index_block);

/* Block number of the group bitmap for group `g`.
   Layout: block 0 primary superblock, block 1 backup superblock,
   the GDT at `gdt_block`, the inode table, then one bitmap block
   per group. */
static inline uint64_t axfs2_volume_bitmap_block(const struct axfs2_volume *v,
                                                  uint64_t g)
{
    uint64_t n_inode_blocks =
        (v->inode_count * sizeof(struct axfs2_inode) + AXFS2_BLOCK_SIZE - 1) /
        AXFS2_BLOCK_SIZE;
    return v->inode_table_block + n_inode_blocks + g;
}

/* Create (format) a volume with `total_blocks` blocks and an inode
   table holding `inode_count` records. Returns 0 on success,
   -1 on invalid arguments or if the metadata does not fit. */
int axfs2_volume_create(struct axfs2_volume *v,
                        const struct axfs2_block_ops *ops, void *ctx,
                        uint64_t total_blocks, uint64_t inode_count);

/* Open an existing volume: read and validate the superblock.
   Returns 0 on success, -1 if the block is not a valid AXFS2
   superblock. */
int axfs2_volume_open(struct axfs2_volume *v,
                       const struct axfs2_block_ops *ops, void *ctx);

/* Allocate the lowest free block. Returns 0 and sets *out on
   success, -1 if the volume is full. */
int axfs2_volume_alloc_block(struct axfs2_volume *v, uint64_t *out);

/* Free a block previously allocated with axfs2_volume_alloc_block.
   Returns 0 on success, -1 if the block is invalid or not
   currently allocated. */
int axfs2_volume_free_block(struct axfs2_volume *v, uint64_t block);

/* Allocate an inode record from the inode table with the given
   type (AXFS2_INODE_FILE, AXFS2_INODE_DIR or AXFS2_INODE_SYMLINK):
   the lowest free slot (a slot whose record does not carry its own
   index as inode_number) is reused first; otherwise the table is
   appended to by one record (`v->inode_count` grows and is
   persisted to the superblock on transaction commit). Returns 0
   and sets *out to the new inode number on success, -1 if the
   inode table is full. */
int axfs2_volume_alloc_inode(struct axfs2_volume *v, uint32_t in_type,
                             uint32_t *out);

/* Release inode record `ino`: the record is cleared (marked free
   for reuse by axfs2_volume_alloc_inode). The caller must already
   have freed every block the inode referenced. Returns 0 on
   success, -1 on invalid arguments (including the root inode). */
int axfs2_volume_free_inode(struct axfs2_volume *v, uint32_t ino);

/* Load inode record `ino`. Returns 0 on success, -1 on invalid
   arguments or I/O error. */
int axfs2_inode_load(struct axfs2_volume *v, uint32_t ino,
                      struct axfs2_inode *out);

/* Write inode record `ino` back to the inode table, refreshing
   its checksum. Returns 0 on success, -1 on invalid arguments
   or I/O error. */
int axfs2_inode_put(struct axfs2_volume *v, uint32_t ino,
                     const struct axfs2_inode *in);

/* Read a whole block, applying staged transaction writes
   if a transaction is active. Outside a transaction this is
   a plain device read. */
int axfs2_volume_read_block(struct axfs2_volume *v, uint64_t block,
                            void *buf);

/* Write a whole block. During a transaction the write is
   staged in memory: the block on disk is unchanged until
   the transaction is committed (axfs2_volume_tx_flush).
   Outside a transaction the write goes to the device.
   While a transaction is active, a write to an already
   allocated metadata block triggers copy-on-write first
   (see axfs2_volume_cow_block). */
int axfs2_volume_write_block(struct axfs2_volume *v, uint64_t block,
                             const void *buf);

/* Flush all staged block writes to the device. */
int axfs2_volume_tx_flush(struct axfs2_volume *v);

/* Discard staged block writes (transaction abort). */
void axfs2_volume_tx_discard(struct axfs2_volume *v);

/* Resolve block through the copy-on-write remap.
   Returns the block that block currently maps to. */
uint64_t axfs2_volume_resolve(const struct axfs2_volume *v,
                               uint64_t block);

/* Copy-on-write: ensure a new version of block exists.
   Allocates a fresh block, copies the current content of
   block into it, records the remap old -> new, and sets
   *out to the new block number. Only valid during a
   transaction. */
int axfs2_volume_cow_block(struct axfs2_volume *v, uint64_t block,
                           uint64_t *out);

/* Repoint all stored references from the old block
   numbers to the CoW copies using the remap, and free
   the old blocks (clear their bitmap bits). */
int axfs2_volume_repoint(struct axfs2_volume *v);

/* Reclaim orphaned blocks: clear the bitmap bits of every
   allocated block that no structure references. */
int axfs2_volume_reclaim_orphans(struct axfs2_volume *v);

#endif
