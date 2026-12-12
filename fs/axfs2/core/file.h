#ifndef AXFS2_CORE_FILE_H
#define AXFS2_CORE_FILE_H

#include <stdint.h>
#include <stddef.h>

#include "volume.h"
#include "inode.h"

/* Runtime file: an inode record plus the volume it lives in. */
struct axfs2_file {
    struct axfs2_volume *v;
    uint32_t ino;
    struct axfs2_inode in;
};

/* Open the file with inode number `ino`. Returns 0 on success,
   -1 if the volume or inode number is invalid. */
int axfs2_file_open(struct axfs2_volume *v, uint32_t ino,
                     struct axfs2_file *f);

/* Number of logical blocks covered by the file size. */
uint64_t axfs2_file_block_count(const struct axfs2_file *f);

/* Initialize the file's extent tree (no-op if the inode
   already has one). Returns 0 on success, -1 on failure. */
int axfs2_file_init_extent_tree(struct axfs2_file *f);

/* Resolve logical block `L` of the file to its physical block.
   Returns 0 and sets *phys when L is mapped; returns -1 when
   L is a hole or beyond the file size. */
int axfs2_file_block_to_phys(const struct axfs2_file *f, uint64_t L,
                              uint64_t *phys);

/* Read logical block `L` of the file into buf (one block).
   Hole blocks (including blocks beyond the file size) read as
   zeroes. Returns 0 on success, -1 on I/O error. */
int axfs2_file_read_block(const struct axfs2_file *f, uint64_t L,
                          uint8_t *buf);

/* Write logical block `L` of the file from buf (one block).
   If L is a hole, a physical block is allocated and a new
   extent is inserted; the file size grows to cover L when
   needed. The inode record is persisted. Returns 0 on
   success, -1 on invalid arguments or I/O error. */
int axfs2_file_write_block(struct axfs2_file *f, uint64_t L,
                           const uint8_t *buf);

/* Truncate the file to `size` bytes. `size` must not grow.
   Extents at or beyond the new size are removed and their
   physical blocks freed; a straddling extent is trimmed.
   Returns 0 on success, -1 if the file handle is invalid or
   size is larger than the current size. */
int axfs2_file_truncate(struct axfs2_file *f, uint64_t size);

#endif
