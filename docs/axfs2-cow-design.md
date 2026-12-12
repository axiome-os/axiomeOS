# AXFS2 metadata copy-on-write design (final)

This document specifies the AXFS2 metadata copy-on-write
architecture: when a transaction modifies a block that is
already referenced by the committed state, the block is
copied to a fresh block, the reference to the old block is
rewritten to the new block, and the old block is freed.
File data blocks are never copy-on-write.

## 1. Physical block reference map

Every on-disk structure that stores a physical block number:

| Structure | Field(s) | Meaning |
|-----------|----------|---------|
| superblock (blocks 0 and 1) | `gdt_block`, `inode_table_block` | layout pointers |
| GDT blocks | `bitmap_block` (per group descriptor) | bitmap block pointer |
| inode records | `extent_root`, `xattr_root` | tree root block pointers |
| dir tree | index entries' `child` | leaf block pointers |
| xattr tree | index entries' `child` | leaf block pointers |
| extent tree | index entries' `child` | leaf block pointers |
| group bitmap blocks | bitmap bits | allocation state |
| extent leaf records | extent `phys` | file data block pointers (not CoW'd) |

Notes:

* A directory tree root is an index node; its index entries
  point at leaf blocks. A file extent tree root is an index
  node; its index entries point at extent leaf blocks.
* The dir tree root is referenced by the owning inode's
  `extent_root`; the xattr tree root by the inode's
  `xattr_root`. File extent trees likewise use
  `extent_root`.
* The superblock and the GDT are stored in blocks 0/1 and the
  GDT block(s); they are never re-pointed by a tree operation
  (their `gdt_block`/`inode_table_block`/`bitmap_block`
  values never change on a transaction unless the volume
  geometry changes, which is out of scope).

## 2. Invariants

* I1 (isolation): while a transaction is active, no block
  that is referenced by the committed state is modified.
  Modifying such a block triggers copy-on-write first.
* I2 (bitmap exemption): group bitmap blocks are never
  copy-on-write. Allocation and de-allocation change the
  bitmap through staged writes only.
* I3 (superblock exemption): blocks 0 and 1 (the
  superblock copies) are never copy-on-write. They are
  rewritten only at commit (transaction id) or by the
  repoint pass for `gdt_block`/`inode_table_block`.
* I4 (data exemption): file data blocks are never
  copy-on-write; data writes go directly to the device.
* I5 (resolve): every volume block read/write first
  resolves the block number through the transaction remap.
* I6 (staging): writes that do not trigger copy-on-write
  while a transaction is active are staged in memory and
  keyed by the resolved block number.
* I7 (abort): abort discards staged writes, the remap, and
  the allocation bits that were staged with the new blocks.
* I8 (commit): commit repoints all references to the CoW
  copies, frees the old blocks, then publishes the new
  transaction id.

## 3. CoW trigger

A write to block B while a transaction is active:

1. Resolve B through the remap.
2. If B is not already remapped, B is allocated (bitmap
   bit set), B is not a bitmap block, and B is not block
   0 or 1, then B is copy-on-write:
   * allocate a fresh block N (this stages the bitmap
     bit for N; N is not allocated on disk yet because
     the bitmap write is staged),
   * record the remap B -> N,
   * redirect the write to N.
   The new block N is not itself copy-on-write: blocks
   that were allocated during this transaction have no
   bitmap bit on disk, so they are not "allocated" and
   never trigger a copy.
3. Otherwise the write is staged under the (resolved)
   block number.

Benefit of the bitmap check: allocation during a
transaction does not mark blocks as allocated on disk
(the bitmap write is staged), so a write to a block that
was just allocated during the transaction does not
trigger a second copy (no recursion).

## 4. Remap and block I/O

`axfs2_volume_resolve(v, B)` returns the block that B
currently maps to: the remap target if B has a remap,
otherwise B.

`axfs2_volume_read_block(v, B, buf)`:

1. `B = axfs2_volume_resolve(v, B)`.
2. If a staged write exists for B, serve the staged
   content.
3. Otherwise read the device block B.

`axfs2_volume_write_block(v, B, buf)`:

1. If a transaction is active:
   a. `B = axfs2_volume_resolve(v, B)`.
   b. If B is not remapped and B is copy-on-write
      eligible, call `axfs2_volume_cow_block(v, B, &N)`;
      set B = N.
   c. Update (or create) the stage for B with buf.
2. Otherwise write directly to the device.

`axfs2_volume_cow_block(v, B, *out)`:

* Requires an active transaction.
* If B is remapped, *out = the remap target and 0 is
  returned.
* Otherwise allocate N via `axfs2_volume_alloc_block`,
  copy B's current content into N (so that N carries the
  pre-transaction content), record the remap B -> N, and
  set *out = N.

The copy into N is done by staging N with the current
content of B; a later write to B (redirected to N) then
overwrites the stage for N.

## 5. Repoint pass

The repoint pass rewrites every stored reference from
an old block number to the remap target, and frees the
old blocks. It runs at commit, after the transaction's
operations and before the staged writes are flushed.

Order:

1. Volume geometry fields:
   `v->gdt_block = resolve(v->gdt_block)`,
   `v->inode_table_block = resolve(v->inode_table_block)`.
2. Superblock (blocks 0 and 1): set
   `gdt_block = resolve(gdt_block)` and
   `inode_table_block = resolve(inode_table_block)`;
   recompute the block checksum.
3. GDT blocks: for each group descriptor set
   `bitmap_block = resolve(bitmap_block)`.
4. Inode records: for each inode, set
   `extent_root = resolve(extent_root)` and
   `xattr_root = resolve(xattr_root)`; write the record
   back if it changed.
5. Tree index entries: for each inode, for each nonzero
   root (after resolution), read the root index block and
   for each index entry set `child = resolve(child)`;
   write the block back if any child changed.
6. Free the old blocks: for each remap entry (old B),
   clear B's bitmap bit (the block is no longer
   referenced). This uses the volume's block free
   path, so the bitmap change is staged.

All writes in steps 2-5 go through the no-copy-on-write
staging path (stage_block_nocow): the repoint fixes
references in already-resolved blocks and must not
trigger new copy-on-write copies.

## 6. Commit ordering

`axfs2_transaction_commit`:

1. (transaction still active) run the repoint pass.
2. `axfs2_volume_tx_flush` — persist all staged writes
   (new CoW block contents, bitmap updates, repoint
   reference updates).
3. flush the block device.
4. update the superblock transaction id (blocks 0 and
   1) and flush again.
5. clear `transaction_active`; keep the remap in the
   volume so that stale block numbers held by callers
   still resolve (see section 9).

## 7. Abort

`axfs2_transaction_abort`:

* discard staged writes (`axfs2_volume_tx_discard`),
* clear the remap (the old blocks are untouched on
  disk; the new blocks allocated during the
  transaction have no bitmap bit on disk because
  their allocation was staged).

## 8. Crash recovery and orphan reclamation

The commit point is the superblock transaction id.
A crash before the id update leaves the volume in the
pre-transaction state on disk (staged writes are only
flushed by commit). Blocks that were allocated during
an interrupted transaction have no bitmap bit on disk.

If a crash happens after the flush but before the id
update, the on-disk state may contain blocks that no
structure references (the old CoW copies were freed,
the new copies exist but the references may still be
old). Recovery at open: `axfs2_volume_open` runs
`axfs2_volume_reclaim_orphans`, which walks all
structures (superblock, GDT, inode records, tree index
entries and extent data blocks) to collect the
referenced blocks, then clears the bitmap bits of every
allocated block that is not referenced. This makes the
volume self-consistent regardless of where the crash
occurred.

## 9. Stale caller block numbers

Tree APIs take block numbers as parameters (for example
the dir root). After a commit, those numbers may be
old. The volume keeps the remap after commit, so
`axfs2_volume_resolve` still maps old numbers to the
current ones and all volume block I/O resolves through
the remap. Callers that re-read block numbers from the
volume (inode records, index entries) see the new
numbers because the repoint pass rewrote the stored
references.

## 10. Data blocks

File data blocks are referenced only by extent leaf
records and are written directly. They are never
copy-on-write and never re-pointed.
