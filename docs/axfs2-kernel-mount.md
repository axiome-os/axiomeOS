# AXFS2 kernel mount glue

Status: implemented (increment 2 of the AXFS2 integration).
Target: mount the AXFS2 volume from the root partition of the boot
disk as the root filesystem, with axiomefs kept as fallback.

Companion documents: `axiomefs2.md` (format),
`docs/axfs2-cow-design.md` (CoW and recovery).

## 1. Files

* `kernel/axfs2.c`, `kernel/axfs2.h` — the mount glue.
* `kernel/vfs.h` — `FS_AXFS2` added to the `fs_type` enum.
* `kernel/Makefile` — include paths for
  `fs/axfs2/format`, `fs/axfs2/storage`, `fs/axfs2/core`; the AXFS2
  core sources (`volume.c`, `dir.c`, `file.c`, `extent_tree.c`)
  are compiled into the kernel.
* `kernel/kernel.c` — boot order: mount the AXFS2 root partition
  (partition 1 of the boot disk), falling back to axiomefs.

## 2. What the glue provides

`axfs2_mount_part` / `axfs2_mount_block` locate the partition,
open the AXFS2 volume with `axfs2_volume_open`, and register a
`struct vfs_fops` with:

* `lookup` — walk the path segment by segment through the
  directory B+ trees (`axfs2_dir_lookup` semantics, re-implemented
  for the glue, see §3) and return a vnode for the resolved
  inode.
* `read` — copy bytes of a file through its extent mapping;
  holes read as zeros.
* `list` — walk the directory index and its leaf blocks,
  synthesizing "." and "..".
* `create`, `remove`, `write`, `mmap` are NULL: the mount is
  read-only, like other read-only filesystems in the VFS.

Each vnode stores the AXFS2 inode number in `vnode->priv`;
type, size, uid, gid and mode are copied from the inode record.

## 3. Stack constraints (why some core helpers are not used)

The early-boot path runs on the small bootstrap stack (16 KiB).
The AXFS2 core helpers used for directory lookup and extent
tree lookup (`axfs2_dir_lookup`, `axfs2_extent_tree_lookup`)
hold two 4 KiB block buffers on the stack at once, which
overflows that stack. The glue therefore:

* copies the whole inode table into a cache at mount time
  (one pass over the inode table blocks), so inode record
  loads never do block I/O;
* re-implements the directory lookup walk (index node →
  leaf node) and the file block mapping (extent index →
  extent leaf) using `kmalloc`ed block buffers, so at most
  one heap block buffer is live at a time;
* allocates the read path's data block buffer on the heap.

## 4. Known limitations

* Mutation operations are not implemented (read-only mount).
* End-to-end runtime verification in QEMU was still pending at
  the time of writing; the host AXFS2 test suite (format,
  volume, extent-tree, file, dir, xattr, transaction) covers
  the on-disk and core logic, not the kernel glue.
