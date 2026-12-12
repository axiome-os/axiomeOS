#ifndef AXFS2_CORE_EXTENT_TREE_H
#define AXFS2_CORE_EXTENT_TREE_H

#include "volume.h"
#include "extent.h"

/* Extent tree operations (axiomefs2.md, section 6). The tree
   root is an index node; its children are leaf nodes. A full
   leaf is split by moving its tail entries into a new leaf and
   adding an index entry for the new leaf. */

/* Allocate the root index node block; *root_block receives its
   block number. Returns 0 on success, -1 on failure. */
int axfs2_extent_tree_init(struct axfs2_volume *v, uint64_t *root_block);

/* Insert an extent (logical_start, physical_start, block_count).
   The extent must not overlap an existing extent; a full leaf
   is split automatically. Returns 0 on success, -1 on invalid
   input or overlap. */
int axfs2_extent_tree_insert(struct axfs2_volume *v, uint64_t root_block,
                             uint64_t logical_start, uint64_t physical_start,
                             uint32_t block_count);

/* Find the extent containing logical block `logical`.
   Returns 0 and fills *phys_start (the physical block backing
   `logical`) and *block_count (the extent's block count) when
   found, -1 when logical is a hole. */
int axfs2_extent_tree_lookup(struct axfs2_volume *v, uint64_t root_block,
                             uint64_t logical, uint64_t *phys_start,
                             uint32_t *block_count);

/* Copy all extent records of the tree into out, in key
   order. Returns the number of extents copied, or -1 if
   there are more than max. */
int axfs2_extent_tree_collect(struct axfs2_volume *v, uint64_t root_block,
                              struct axfs2_extent *out, uint32_t max);

/* Remove the extent whose logical_start is `logical_start`.
   Returns 0 on success, -1 if no such extent exists. */
int axfs2_extent_tree_remove(struct axfs2_volume *v, uint64_t root_block,
                             uint64_t logical_start);

#endif
