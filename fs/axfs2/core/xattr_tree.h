#ifndef AXFS2_CORE_XATTR_TREE_H
#define AXFS2_CORE_XATTR_TREE_H

#include "volume.h"

/* Xattr tree operations (design: mirrors the directory B+ tree;
   see axiomefs2.md section 7). The tree root is an index node;
   its children are leaf nodes. Index entries reuse the extent
   index entry layout, keyed by the first byte of the name. */

/* Initialize the xattr tree; *root_block receives its block
   number. Returns 0 on success, -1 on failure. */
int axfs2_xattr_init(struct axfs2_volume *v, uint64_t *root_block);

/* Look up an attribute by name. Returns 0 and sets *value_len
   when found (copying the value into value if value is not
   NULL), -1 when not found or arguments are invalid. */
int axfs2_xattr_get(struct axfs2_volume *v, uint64_t root_block,
                    const uint8_t *name, uint16_t name_len,
                    uint8_t *value, uint32_t *value_len);

/* Set (or replace) an attribute. Returns 0 on success, -1 on
   invalid name, I/O error, or a full leaf. */
int axfs2_xattr_set(struct axfs2_volume *v, uint64_t root_block,
                    const uint8_t *name, uint16_t name_len,
                    const uint8_t *value, uint32_t value_len);

/* Remove the entry with this name. Returns 0 on success,
   -1 if not found. */
int axfs2_xattr_remove(struct axfs2_volume *v, uint64_t root_block,
                      const uint8_t *name, uint16_t name_len);

#endif
