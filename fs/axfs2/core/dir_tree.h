#ifndef AXFS2_CORE_DIR_H
#define AXFS2_CORE_DIR_H

#include "volume.h"

/* Directory (B+ tree keyed by filename) operations
   (axiomefs2.md, section 7). The tree root is an index node;
   its children are leaf nodes. Index entries reuse the
   extent index entry layout, with key = first byte of the
   filename. */

/* Initialize the directory tree; *root_block receives its
   block number. Returns 0 on success, -1 on failure. */
int axfs2_dir_init(struct axfs2_volume *v, uint64_t *root_block);

/* Look up a filename. Returns 0 and fills *ino / *type when
   found, -1 when not found or arguments are invalid. */
int axfs2_dir_lookup(struct axfs2_volume *v, uint64_t root_block,
                      const uint8_t *name, uint16_t name_len,
                      uint32_t *ino, uint8_t *type);

/* Insert a directory entry. Returns 0 on success, -1 on
   invalid name, duplicate name, or a full leaf. */
int axfs2_dir_insert(struct axfs2_volume *v, uint64_t root_block,
                      const uint8_t *name, uint16_t name_len,
                      uint32_t ino, uint8_t type);

/* Remove the entry with this filename. Returns 0 on success,
   -1 if not found. */
int axfs2_dir_remove(struct axfs2_volume *v, uint64_t root_block,
                      const uint8_t *name, uint16_t name_len);

#endif
