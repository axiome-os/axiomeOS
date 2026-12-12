# AXFS2 Architecture Report

Status: proposal (Phase 0 investigation output).
Target: AXFS2, a new native filesystem for AxiomeOS, independent of the
existing "axiomefs" implementation (which stays available as the current
root filesystem until AXFS2 passes its tests).

## 1. Scope and method

This report is based on a full read of the existing filesystem, the VFS,
the block device layer, the storage drivers, the boot path, the host
tooling, and the build system. Every claim below was verified against the
source. The companion document `axiomefs2.md` is the normative on-disk
format specification; this report describes the architecture and the
required changes elsewhere.

## 2. Existing implementation (axiomefs)

Files: `kernel/axiomefs.c`, `kernel/axiomefs.h`, `tools/mkfs_axiomefs.c`,
`docs/axiomefs.md`, `root_manifest.txt`.

Verified behaviour:

* 4096-byte blocks, little-endian, packed C structs shared verbatim
  between the kernel and the host formatter.
* Magic `"AXIOMEFS"`; object header (object_id, transaction_id, type,
  flags, checksum) on every object block; FNV-1a 64 checksum over the
  block (checksum field zeroed).
* Object types: super = 1, inode = 2; inode types: file = 1, dir = 2.
* Dual superblocks: block 0 (primary) and block 1 (backup).
* Inodes are one block each; extents are a fixed array of
  `AXFS_MAX_EXTENTS` (160) entries, one block each in practice.
* Directories are files whose data blocks hold fixed 264-byte entries
  (15 per 4 KiB block).
* Allocation uses a single free-space bitmap block (covers at most
  32768 blocks = 128 MiB).
* Mount path: `axiomefs_mount_part(0, 0, 1, "/")` in
  `kernel/kernel.c` (partition 1 of the boot disk), USB fallback via
  `axiomefs_mount_block`.
* Root filesystem is populated at build time by
  `tools/mkfs_axiomefs.c` from `root_manifest.txt`.

Limitations (all verified in source):

* Arbitrary fixed limits: 160 extents per inode, 15 dir entries per
  block, 255-byte names, single bitmap block (128 MiB cap) while the
  ROOT partition alone is 201 MiB (49152 blocks).
* Metadata (inode blocks, directory data blocks, bitmap) is rewritten
  in place; there is no copy-on-write for metadata, no transaction id
  used for commits, no recovery.
* `blk_read`/`blk_write` return codes are ignored by the filesystem
  layer.
* No link counts, no hard links, no symlinks, no xattrs, no rename,
  no truncate (size only grows), no sparse files.
* `sys_chmod`/`sys_chown` only mutate the in-memory vnode; nothing is
  persisted.
* O_TRUNC does not truncate on-disk files (it only clears the ramfs
  `data` pointer).
* No fsck/info/dump tools.

## 3. Reuse analysis

Reusable components (no redesign needed):

* Block layer primitives: `blk_read`/`blk_write` (512-byte sectors,
  return 0/-1) and the `struct block_dev` abstraction.
* `kmalloc`/`kfree`, `pmm_alloc_frame`/`pmm_free_frame` for kernel
  memory.
* VFS skeleton: `struct vfs_super`, `struct vnode`, mount dispatch,
  path resolution, permission checks (`vfs_check_perms`), and the
  existing fops (`lookup`, `read`, `write`, `list`, `create`,
  `remove`).
* Host-side build/test patterns: `HOSTCC`/`HOSTCXX`, `tests/` with a
  small CHECK framework, host-built formatters (`tools/mkfs_axiomefs.c`).
* Coding conventions (C11 kernel code, Intel-syntax assembly,
  4-space indent, K&R braces, 100-column lines, `snake_case` functions,
  `SCREAMING_SNAKE` macros, `g_`/`s_` globals/statics).

Not reusable (do not carry over):

* The packed on-disk structs, the fixed extent array, the single
  bitmap block, the in-place metadata writes, the dent-based
  directories, the linear scans.

## 4. Required changes to other subsystems

1. **Block device layer** (`kernel/ide.h`, `kernel/ide.c`, `kernel/xhci.c`):
   add a flush primitive to `struct block_dev`
   (`blk_flush(struct block_dev *)`), implemented for the PATA path
   (wait for the device to become ready) and the xHCI USB path (wait
   for outstanding BOTs; clflush the bounce buffer before reuse).
   Without this, no filesystem-level CoW commit protocol can promise
   crash consistency.
2. **VFS** (`kernel/vfs.h`, `kernel/vfs.c`):
   extend `struct vfs_fops` with optional callbacks (NULL means
   "unsupported"):
   - `int (*set_mode)(struct vfs_super *, struct vnode *, uint16_t mode)`
   - `int (*set_owner)(struct vfs_super *, struct vnode *, uid_t uid, gid_t gid)`
   - `int (*rename)(struct vfs_super *, struct vnode *old, const char *new)`
   - `int (*link)(struct vfs_super *, struct vnode *dir, const char *name, struct vnode *target)` (hard link)
   - `int (*symlink)(struct vfs_super *, struct vnode *dir, const char *target, const char *name)` (symlink)
   - `int (*truncate)(struct vfs_super *, struct vnode *, uint64_t size)`
   Keep all existing fops and semantics unchanged.
3. **Syscall layer** (`kernel/syscall.c`, `userspace/libc/syscall_numbers.h`):
   add syscall numbers and handlers for rename, link, symlink, and
   truncate. chmod/chown already exist (SYS_CHMOD/SYS_CHOWN); they will
   now persist through the new fops callbacks.
4. **Build system**:
   - host-testable AXFS2 core under `fs/axfs2/` (compiled with HOSTCC
     by the tests; no kernel dependencies in the core).
   - kernel glue under `kernel/axfs2/` (picked up by the kernel
     Makefile wildcard).
   - userspace tools under `userspace/tools/axfs2/`:
     `mkfs_axiomefs2`, `fsck_axiomefs2`, `axfs2-info`, `axfs2-dump`.
5. **Mount/boot path** (`kernel/kernel.c`): the AXFS2 root mount can
   replace the axiomefs mount once AXFS2 is stable; until then both
   remain.

## 5. Missing functionality relative to the AXFS2 goals

* No arbitrary fixed-size limits on files, directories, or capacity.
* 64-bit block addressing (extent/block numbers are 64-bit).
* Scalable metadata structures (B+ trees for extent indexes,
  directory indexes, free-space indexes; no single global bitmap).
* Efficient allocation/deallocation without full scans.
* Sparse files, fragmented files, file growth/truncation.
* Transactions (metadata copy-on-write), recovery, generation
  handling.
* Metadata checksums (CRC64) and optional data checksums.
* Permissions, ownership, timestamps (atime/mtime/ctime/birth),
  extended attributes.
* VFS operations: lookup/create/read/write/list/mkdir/rmdir/unlink,
  rename, hard links, symlinks, chmod/chown persistence, truncation.
* Independent userspace tools.

## 6. Proposed AXFS2 architecture (summary)

AXFS2 is a block-addressed, extent-based filesystem with:

* A versioned superblock (primary + backup), feature flags in three
  categories (compat / read-only-compatible / incompatible), a
  filesystem UUID and generation.
* Explicitly laid-out disk structures (no C struct serialization).
* Block groups with per-group allocation metadata; B+ trees for
  extent indexes, directory indexes and free-space indexes.
* Inodes with link counts, ownership, mode, timestamps, extent root,
  xattr root, generation; external extent trees per file.
* Directories as B+ trees keyed by name; dynamic storage; hard links
  and symlinks.
* Metadata copy-on-write transactions with a defined commit
  protocol and recovery; data blocks are never shared or modified
  in place.
* Full validation on every structure read: checksums, bounds,
  reference and overflow checks.

The normative on-disk layout, transaction protocol and recovery
rules are specified in `axiomefs2.md`.
