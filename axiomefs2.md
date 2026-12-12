# AXFS2 on-disk format specification (version 2)

Status: normative design for AXFS2. This document defines the on-disk
format only; it does not specify kernel runtime behaviour.

Companion document: `docs/axfs2-architecture-report.md`.

---

## 1. General

### 1.1 Scope

AXFS2 is a new native filesystem for AxiomeOS. It is versioned
independently of the existing "axiomefs" format (version 1). The two
formats are not compatible; AXFS2 must not mount an axiomefs volume.

### 1.2 Conventions

* All integers are unsigned and encoded **little-endian**.
* All multi-byte fields have explicitly declared widths; the on-disk
  layout is defined by byte offsets, never by C struct layout.
* Structures are packed at their natural alignment only where the
  table says so; every structure has a reserved tail unless stated
  otherwise.
* Reserved fields MUST be zero when written and are ignored when
  read.
* Every structure that lives in a block (metadata block) stores a
  CRC-64 checksum of its first `CHECKSUM_COVERAGE` bytes at the end
  of the block (see §8).
* No structure may contain pointers or architecture-dependent
  fields. References between structures are by block number or by
  small integer index.

### 1.3 Constants

| Constant | Value | Meaning |
|-----------|-------|---------|
| `AXFS2_BLOCK_SIZE` | 4096 | Logical filesystem block size. |
| `AXFS2_MAGIC` | `"AXFS2\x00\x00"` | Superblock magic (8 bytes). |
| `AXFS2_FORMAT_VERSION` | 2 | Superblock format version. |
| `CHECKSUM_COVERAGE` | 4088 | Bytes covered by the block CRC-64. |
| `MAX_NAME` | 255 | Maximum filename length (matches the VFS name buffer). |

### 1.4 Checksum algorithm

Metadata block checksums use **CRC-64/XZ**:

* poly = 0x42F0E1EBA9EA3693
* init = 0xFFFFFFFFFFFFFFFF
* refin = true, refout = true
* xorout = 0xFFFFFFFFFFFFFFFF

The checksum of a block is the CRC-64 of bytes `[0, CHECKSUM_COVERAGE)`,
stored little-endian at offset `CHECKSUM_COVERAGE` (i.e. at byte
4088 of the block).

### 1.5 Feature flags

The superblock carries three 32-bit feature bitmaps: `feature_compat`,
`feature_ro_compat` and `feature_incompat`. Bits are defined in
§12. A filesystem that sets an incompatible bit MUST be rejected at
mount. Compatible bits are ignored by old drivers; read-only
compatible bits allow old drivers to mount read-only.

---

## 2. Disk layout

### 2.1 Block addressing

* A filesystem block is `AXFS2_BLOCK_SIZE` (4096) bytes.
* Blocks are addressed by a 64-bit block number. Block 0 is the
  first block of the volume (after the partition offset).
* The volume may be a partition of a larger device; the filesystem
  only addresses blocks `[0, total_blocks)`.

### 2.2 Regions

| Block range | Region | Notes |
|-------------|--------|-------|
| 0 | primary superblock | `AXFS2_MAGIC`, version, features, geometry. |
| 1 | backup superblock | Byte-identical copy of block 0. |
| `gdt_block` | group descriptor table (GDT) | One 32-byte descriptor per block group. |
| `inode_table_block` | inode table | Sequence of fixed 128-byte inode records. |
| group bitmaps | one block per block group | Free-block bitmap for that group. |
| metadata blocks | extent tree nodes, directory tree nodes, other metadata | Allocated from the free block set. |
| data blocks | file data | Allocated from the free block set; no checksum unless the data-checksum feature is enabled. |

At format time the GDT is placed at block 2. The inode table follows
the GDT. Group bitmaps and metadata blocks are allocated from the
free block set after the reserved superblock blocks.

### 2.3 Block group

A block group is a contiguous range of `blocks_per_group` (16384)
blocks. The number of groups is `group_count = ceil(total_blocks /
blocks_per_group)`. Group `g` covers blocks
`[g * blocks_per_group, min((g+1) * blocks_per_group, total_blocks))`.

---

## 3. Superblock

The superblock is one block. It is written to block 0 (primary) and
block 1 (backup); the two copies are identical.

Layout (byte offsets within the block):

| Offset | Size | Field |
|--------|------|-------|
| 0 | 8 | magic: `"AXFS2\x00\x00"` |
| 8 | 4 | `format_version` (u32) = 2 |
| 12 | 4 | `feature_compat` (u32) |
| 16 | 4 | `feature_ro_compat` (u32) |
| 20 | 4 | `feature_incompat` (u32) |
| 24 | 16 | filesystem UUID (16 bytes) |
| 40 | 8 | `block_size` (u64) = 4096 |
| 48 | 8 | `total_blocks` (u64) |
| 56 | 8 | `blocks_per_group` (u64) = 16384 |
| 64 | 8 | `group_count` (u64) |
| 72 | 8 | `gdt_block` (u64) |
| 80 | 8 | `inode_table_block` (u64) |
| 88 | 8 | `inode_count` (u64) |
| 96 | 8 | `root_inode` (u64) |
| 104 | 8 | `transaction_id` (u64) |
| 112 | 8 | `free_block_count` (u64) |
| 120 | 8 | `free_inode_count` (u64) |
| 128 | 3960 | reserved (zero) |
| 4088 | 8 | CRC-64 of bytes `[0, 4088)` |

Validation rules:

* magic must match;
* `format_version` must equal 2;
* `block_size` must equal 4096 (AXFS2 has no other block size);
* `total_blocks` must be non-zero;
* `blocks_per_group` must equal 16384 (or a value the feature set
  allows; see §12);
* `group_count` must equal `ceil(total_blocks / blocks_per_group)`;
* the CRC-64 must match.

### 3.1 Filesystem UUID and generation

The UUID is opaque (never interpreted by the filesystem). The
superblock `transaction_id` is the current transaction/generation
counter; it is bumped on every committed metadata transaction.

---

## 4. Group descriptor

One 32-byte descriptor per block group, stored consecutively in the
GDT region (no per-descriptor block).

| Offset | Size | Field |
|--------|------|-------|
| 0 | 4 | `group_index` (u32) |
| 4 | 4 | `reserved` (u32) = 0 |
| 8 | 8 | `bitmap_block` (u64) |
| 16 | 8 | `free_block_count` (u64) |
| 24 | 8 | `reserved` (u64) = 0 |

The group bitmap is one block; bit `i` of the bitmap is set when
block `group_index * blocks_per_group + i` is free, for
`i < blocks_per_group`. Bits beyond the group's real block count
MUST be 1 (free) but are ignored.

---

## 5. Inode

Inode records are fixed 128-byte structures. The inode table is a
sequence of `inode_count` records, starting at block
`inode_table_block`. Record `i` (0-based) is at byte offset
`i * 128` of the inode table. The record's `inode_number` field
MUST equal `i`.

| Offset | Size | Field |
|--------|------|-------|
| 0 | 4 | `inode_number` (u32) |
| 4 | 4 | `in_type` (u32): 1 = file, 2 = directory, 3 = symlink |
| 8 | 2 | `mode` (u16): permission bits (0o7777) |
| 10 | 2 | `reserved` (u16) = 0 |
| 12 | 4 | `uid` (u32) |
| 16 | 4 | `gid` (u32) |
| 20 | 4 | `link_count` (u32) |
| 24 | 8 | `size` (u64): file size in bytes (for symlink: target length) |
| 32 | 8 | `atime` (u64) |
| 40 | 8 | `mtime` (u64) |
| 48 | 8 | `ctime` (u64) |
| 56 | 8 | `btime` (u64) |
| 64 | 8 | `generation` (u64) |
| 72 | 8 | `extent_root` (u64): for files, block number of the extent tree root; for directories, block number of the directory B+ tree root; 0 if none |
| 80 | 8 | `xattr_root` (u64): block number of the xattr tree root, 0 if none |
| 88 | 8 | `flags` (u64) |
| 96 | 8 | CRC-64 of bytes `[0, 96)` of the record |
| 104 | 24 | reserved (zero) |

Inode types: `AXFS2_INODE_FILE = 1`, `AXFS2_INODE_DIR = 2`,
`AXFS2_INODE_SYMLINK = 3`.

Validation rules for an inode record:

* `inode_number` must equal the record index;
* `in_type` must be 1, 2 or 3;
* `mode` must only contain permission bits (0..0o7777);
* for files, `size` must be consistent with the extent tree
  (the sum of the last extent's covered bytes must be `>= size`,
  and any byte at or above `size` is a hole);
* link_count must be >= 1 for existing inodes.

---

## 6. Extents

An extent maps a range of logical file blocks to physical blocks:

| Offset | Size | Field |
|--------|------|-------|
| 0 | 8 | `logical_start` (u64) |
| 8 | 8 | `physical_start` (u64) |
| 16 | 4 | `block_count` (u32), >= 1 |
| 20 | 4 | `reserved` (u32) = 0 |

Extent entries are stored in extent tree leaf nodes (see §6.2).

Reference counting is by extent: when several inodes share an extent,
each inode's extent list contains the same
`physical_start`/`block_count`; the on-disk extent record itself has
no per-extent reference count (sharing is by construction; see
§6.4).

### 6.1 Holes

A hole is a logical block range in which the file has no data.
Holes read as zeroes and cost no blocks.

### 6.2 Extent tree (B+ tree)

The extent tree of a file is a B+ tree of block numbers, rooted at
the block number stored in the inode's `extent_root`.

Node types:

* **leaf node**: a metadata block containing `entry_count` extent
  records (§6, 24 bytes each) sorted by `logical_start`.
* **index node**: a metadata block containing `entry_count` index
  entries sorted by key.

Index entry (16 bytes):

| Offset | Size | Field |
|--------|------|-------|
| 0 | 8 | `key` = logical block of the first extent of the child leaf |
| 8 | 4 | `child` (u32) = block number of the child leaf |
| 12 | 4 | `reserved` (u32) = 0 |

Leaf block layout (offsets within the block):

| Offset | Size | Field |
|--------|------|-------|
| 0 | 4 | `entry_count` (u32) |
| 4 | 4 | `reserved` (u32) = 0 |
| 8 | `24 * entry_count` | extent records (§6) |
| rest | reserved (zero) |

Index node block layout (offsets within the block):

| Offset | Size | Field |
|--------|------|-------|
| 0 | 4 | `entry_count` (u32) |
| 4 | 4 | `reserved` (u32) = 0 |
| 8 | `16 * entry_count` | index entries (16 bytes each) |
| rest | reserved (zero) |

The block CRC-64 (§1.4) covers all bytes except the CRC itself.

The root of the tree is an index node whose children are leaf
nodes. The tree grows by adding nodes; no fixed depth limit.

### 6.3 Extent tree lookup

Given a logical block `L`, find the extent with
`logical_start <= L < logical_start + block_count`. All lookups are
binary searches over the leaf entries.

### 6.4 File mapping

`file_block_to_phys(inode, L)` returns the physical block, or
`NONE` if `L` is a hole. Reads of hole ranges return zeroes; writes
to hole ranges allocate new blocks (possibly sparse: a write that
covers only part of a block maps to the containing physical block
after allocation).

---

## 7. Directories

A directory is an inode of type `AXFS2_INODE_DIR`. Its contents
are stored in a B+ tree keyed by filename. For directories the
inode's `extent_root` field holds the block number of the
directory's B+ tree root (directories have no extent tree).

Directory node types:

* **leaf node**: a metadata block containing entries.
* **index node**: keyed by the first byte of the first entry's
  name of the child leaf.

Entry (directory record):

| Offset | Size | Field |
|--------|------|-------|
| 0 | 2 | `name_len` (u16), 1..255 |
| 2 | `name_len` | name bytes (UTF-8, no NUL, no '/' ) |
| `2 + name_len` | 4 | `inode_number` (u32) |
| `6 + name_len` | 1 | `type` (u8): 1 = file, 2 = dir, 3 = symlink |
| `7 + name_len` | — | end of the entry (no padding) |

Directory entries have no padding between entries; the entry size
is `7 + name_len`.

Index entry (16 bytes; shared with the extent tree index node):

| Offset | Size | Field |
|--------|------|-------|
| 0 | 8 | `key` = first byte of the first entry's name of the child leaf |
| 8 | 4 | `child` (u32) = block number of the child leaf |
| 12 | 4 | `reserved` (u32) = 0 |

Index node block layout, leaf block layout and node splitting
rules are as for the extent tree (section 6.2): the root is an
index node whose children are leaf nodes.

A name belongs to the last leaf whose first entry's name is
<= the name; when a leaf cannot fit another record, the tail
entries are moved to a new leaf and an index entry is added
for the new leaf (key = first byte of the tail's first
entry's name).

If removing a record changes a leaf's first record (in
particular when the first record is removed, or the leaf
becomes empty), the leaf's index key is updated to the
first byte of the new first record's name, or the index
entry is dropped if the leaf is empty.

Leaf block layout:

| Offset | Size | Field |
|--------|------|-------|
| 0 | 4 | `entry_count` (u32) |
| 4 | 4 | `reserved` (u32) = 0 |
| 8 | `sum(7 + name_len_i)` | directory records |

Filename rules:

* Names are compared bytewise (memcmp); shorter prefix sorts first
  on tie; comparison is case-sensitive unless the
  `F2_FEATURE_CASE_INSENSITIVE` feature is set (then comparison is
  bytewise after lowercasing ASCII only).
* A name is valid if it contains no '/' , no NUL, length in
  `[1, 255]`.
* `.` and `..` are synthesized by the VFS layer; the directory
  records hold only real entries.

### 7.1 Xattr trees

The on-disk xattr tree differs from the base format (see
section 11): the superblock sets the
`F2_FEATURE_INCOMPAT_XATTR` flag.

An xattr tree is stored in a B+ tree at the inode's `xattr_root`
field; `xattr_root` is 0 if the inode has none. For xattrs the
inode's `extent_root` field is unused.

Node types:

* **leaf node**: a metadata block containing records.
* **index node**: keyed by the first byte of the first
  record's name of the child leaf.

Index entries reuse the index entry format of section 7 (16
bytes: key = first byte of the first record's name of the
child leaf, child = block number of the child leaf).

A name belongs to the last leaf whose first record's name is
<= the name; when a leaf cannot fit another record, the tail
records are moved to a new leaf and an index entry is added
for the new leaf (key = first byte of the tail's first
record's name).

If removing a record changes a leaf's first record (in
particular when the first record is removed, or the leaf
becomes empty), the leaf's index key is updated to the
first byte of the new first record's name, or the index
entry is dropped if the leaf is empty.

xattr record:

| Offset | Size | Field |
|--------|------|-------|
| 0 | 2 | `name_len` (u16), 1..255 |
| 2 | `name_len` | name bytes (no NUL, no '/') |
| `2 + name_len` | 4 | `value_len` (u32) |
| `6 + name_len` | `value_len` | value bytes |

Record size is `6 + name_len + value_len`. Records have no
padding; they are sorted bytewise by name (shorter prefix sorts
first on tie). The leaf block layout is as for directory leaf
blocks (section 7).

---

## 8. Metadata blocks

Any block that is not a file data block is a metadata block. This
includes: the two superblock blocks, the GDT blocks, inode table
blocks, group bitmap blocks, extent tree nodes, and directory tree
nodes.

Every metadata block has a CRC-64 at offset 4088 covering bytes
`[0, 4088)` (see §1.4). Data blocks have no CRC unless the
`F2_FEATURE_DATA_CHECKSUM` feature is set (see §12).

---

## 9. Allocation

### 9.1 Block groups and bitmaps

Each block group has one bitmap block (see §4). The bitmap has
`blocks_per_group` bits (16384 bits = 2048 bytes); the rest of the
block is reserved.

Allocation within a group: the allocator takes the lowest free
block in the group. Deallocation sets the bit. The group
descriptor's `free_block_count` must be maintained (it is a cache;
the authoritative source is the bitmaps).

### 9.2 No fixed global limits

The number of groups, inodes, extents, directory entries and file
sizes is bounded only by:

* the 64-bit block count (`total_blocks`);
* available storage capacity;
* the address space of the runtime structures.

### 9.3 Inode allocation

Inode numbers are sequential. New inode numbers are allocated from
the counter in the superblock (`inode_count`). The inode table
grows by allocating additional blocks; `inode_count` is updated by
a metadata transaction.

---

## 10. Transactions and crash consistency

AXFS2 uses **copy-on-write for metadata** only. File data blocks are
written directly (a file data block belongs to exactly one file;
data writes do not share extents unless the dedup feature is later
enabled).

Transaction model:

* `transaction_begin()` — the runtime marks a transaction id.
* `transaction_commit()` — publishes.
* `transaction_abort()` — discards.

While a transaction is active, block writes are staged in
memory and keyed by the resolved block number. A write to an
already-allocated metadata block (not a bitmap block, not a
superblock block) first triggers copy-on-write: the block is
copied to a fresh block, the remap old -> new is recorded,
and the write is redirected to the new block. Group bitmap
blocks are never copy-on-write (allocation changes are
staged); the superblock blocks are rewritten only at
commit.

Commit protocol for a metadata change (e.g. creating an inode,
adding a directory entry, changing an inode):

1. Repoint pass: rewrite every stored reference from the
   old block numbers to the CoW copies and free the old
   blocks: the superblock (gdt_block, inode_table_block),
   the GDT (bitmap_block per group), inode records
   (extent_root, xattr_root), and index entry child in the
   dir, xattr and extent tree index blocks.
2. Flush all staged writes (new block contents, bitmap
   updates, repoint reference updates) to the device.
3. Ensure ordering: flush the block device so that all staged
   data and metadata blocks are persisted.
4. Update the superblock (primary and backup) with the new
   transaction id / generation, and flush.
5. The change is now visible: the committed state is the set of
   metadata blocks referenced by the committed superblock.

Abort: the staged block writes are discarded, the
copy-on-write remap is discarded, and the blocks on
disk are exactly as before the transaction began.

Ordering requirements on the block layer (see the architecture
report): `blk_flush()` must make all preceding writes to the device
visible, in order. Metadata blocks that are no longer referenced
after the commit may be reclaimed (freed) only after the commit is
published.

Abort: the transaction's blocks are not referenced by the
committed state; they become unreferenced and are reclaimed by the
recovery pass.

Recovery:

* Mount reads the superblock (primary; if invalid, the backup).
* Structures are only read through validated references; any
  checksum mismatch or invalid reference is a corruption error
  (fsck reports it).
* Unreferenced blocks (for example blocks allocated by
  an interrupted transaction) are reclaimed when the
  volume is opened (recovery pass).

The transaction id/generation in the superblock is the commit
point.

---

## 11. Feature flags

| Bit | Name | Category | Meaning |
|-----|------|-----------|---------|
| 0 | `F2_FEATURE_DATA_CHECKSUM` | compat | File data blocks may carry a CRC-64 (see §8). |
| 1 | `F2_FEATURE_CASE_INSENSITIVE` | compat | Filenames compare case-insensitively (ASCII only). |
| 2 | `F2_FEATURE_64BIT_BLOCKS` | compat | (reserved; blocks are always 64-bit) |
| 3 | `F2_FEATURE_INCOMPAT_XATTR` | incompat | The on-disk xattr tree differs from the base format. |

(Feature bits may be extended; unknown bits in `feature_incompat`
must cause rejection.)

---

## 12. Version compatibility

* Only format version 2 is understood.
* A filesystem with `format_version != 2` is rejected.
* The three feature bitmaps are additive: new bits may be added in
  later revisions as compatible; a bit that changes the meaning of
  an existing structure must move to `feature_incompat` in the same
  revision.
