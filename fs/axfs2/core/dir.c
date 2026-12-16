#include "dir_tree.h"
#include "dir.h"
#include "extent_index.h"
#include "block_io.h"
#include "volume.h"

/* Directory B+ tree (axiomefs2.md, section 7). The root is
   an index node; its children are leaf nodes. Index entry
   keys are the first byte of the filename; leaf records are
   sorted bytewise by filename.

   Known limitation: the index is keyed by the first byte
   of the filename, so at most one leaf exists per first
   byte; a leaf that cannot fit another record is not
   split and insert fails while the leaf is full. */

static int read_block(struct axfs2_volume *v, uint64_t block,
                      void *buf)
{
    if (axfs2_volume_read_block(v, block, buf) != 0)
        return -1;
    /* Tree blocks are CRC-64 stamped on every write path in this
       layer; refuse corrupt/torn blocks instead of walking them. */
    return axfs2_block_verify((const uint8_t *)buf) ? 0 : -1;
}

static int write_block(struct axfs2_volume *v, uint64_t block,
                       const void *buf)
{
    return axfs2_volume_write_block(v, block, buf);
}

/* Bytewise name comparison: shorter prefix sorts first. */
static int dir_name_cmp(const uint8_t *a, uint16_t alen,
                        const uint8_t *b, uint16_t blen)
{
    uint16_t n = alen < blen ? alen : blen;
    for (uint16_t i = 0; i < n; i++) {
        if (a[i] != b[i])
            return a[i] < b[i] ? -1 : 1;
    }
    if (alen < blen)
        return -1;
    if (alen > blen)
        return 1;
    return 0;
}

/* Insert an index entry (key, child), keeping entries sorted
   by key. Returns 0 on success, -1 on error. */
static int dir_index_insert(struct axfs2_volume *v, uint64_t root_block,
                           uint64_t key, uint64_t child, int before_equal)
{
    uint8_t blk[AXFS2_BLOCK_SIZE];
    if (read_block(v, root_block, blk) != 0)
        return -1;
    uint32_t n = axfs2_index_entry_count(blk);
    if (n >= AXFS2_INDEX_MAX)
        return -1;
    uint32_t pos = n;
    for (uint32_t i = 0; i < n; i++) {
        const struct axfs2_index_entry *e = axfs2_index_entry_at(blk, i);
        if (before_equal ? (e->key >= key) : (e->key > key)) {
            pos = i;
            break;
        }
    }
    for (uint32_t i = n; i > pos; i--) {
        __builtin_memcpy(blk + 8 + i * sizeof(struct axfs2_index_entry),
                         blk + 8 + (i - 1) * sizeof(struct axfs2_index_entry),
                         sizeof(struct axfs2_index_entry));
    }
    struct axfs2_index_entry ne;
    __builtin_memset(&ne, 0, sizeof(ne));
    ne.key = key;
    ne.child = (uint32_t)child;
    __builtin_memcpy(blk + 8 + pos * sizeof(struct axfs2_index_entry), &ne,
                     sizeof(ne));
    axfs2_index_set_entry_count(blk, n + 1);
    axfs2_block_set_checksum(blk);
    if (write_block(v, root_block, blk) != 0)
        return -1;
    return 0;
}

/* Re-key the index entry for `leaf_block`: the key must
   equal the first byte of the leaf's first entry's name.
   If the leaf is empty, the index entry is dropped.
   Entries are re-sorted by key (stable). */
static int dir_index_rekey(struct axfs2_volume *v, uint64_t root_block,
                           uint64_t leaf_block)
{
    uint8_t blk[AXFS2_BLOCK_SIZE];
    if (read_block(v, root_block, blk) != 0)
        return -1;
    uint32_t n = axfs2_index_entry_count(blk);
    int found = -1;
    for (uint32_t i = 0; i < n; i++) {
        const struct axfs2_index_entry *e = axfs2_index_entry_at(blk, i);
        if (e->child == leaf_block) {
            found = (int)i;
            break;
        }
    }
    if (found < 0)
        return -1;
    uint8_t lb[AXFS2_BLOCK_SIZE];
    if (read_block(v, leaf_block, lb) != 0)
        return -1;
    uint32_t ln = axfs2_dir_leaf_entry_count(lb);
    if (ln == 0) {
        for (uint32_t i = (uint32_t)found; i + 1 < n; i++) {
            __builtin_memcpy(blk + 8 + i * sizeof(struct axfs2_index_entry),
                             blk + 8 + (i + 1) * sizeof(struct axfs2_index_entry),
                             sizeof(struct axfs2_index_entry));
        }
        n--;
    } else {
        uint8_t *rec = (uint8_t *)axfs2_dir_entry_at((uint8_t *)lb, 0);
        struct axfs2_index_entry *e = (struct axfs2_index_entry *)
            (blk + 8 + (uint32_t)found * sizeof(struct axfs2_index_entry));
        e->key = rec[2];
    }
    /* Stable insertion sort by key. */
    for (uint32_t i = 1; i < n; i++) {
        struct axfs2_index_entry tmp;
        __builtin_memcpy(&tmp, blk + 8 + i * sizeof(tmp), sizeof(tmp));
        uint32_t j = i;
        while (j > 0 &&
               axfs2_index_entry_at(blk, j - 1)->key > tmp.key) {
            __builtin_memcpy(blk + 8 + j * sizeof(tmp),
                             blk + 8 + (j - 1) * sizeof(tmp),
                             sizeof(tmp));
            j--;
        }
        __builtin_memcpy(blk + 8 + j * sizeof(tmp), &tmp, sizeof(tmp));
    }
    axfs2_index_set_entry_count(blk, n);
    axfs2_block_set_checksum(blk);
    if (write_block(v, root_block, blk) != 0)
        return -1;
    return 0;
}

/* Find the index entry with the largest key <= `key`.
   Returns the entry index, or -1 if none. */
static int dir_index_find_le(const uint8_t *idx_blk, uint8_t key)
{
    uint32_t n = axfs2_index_entry_count(idx_blk);
    int best = -1;
    for (uint32_t i = 0; i < n; i++) {
        const struct axfs2_index_entry *e = axfs2_index_entry_at(idx_blk, i);
        if (e->key <= key)
            best = (int)i;
        else
            break;
    }
    return best;
}

/* Compare the first record of a leaf block with
   (name, name_len). Returns <0, 0 or >0 as
   dir_name_cmp does. An empty leaf has no first record: it
   compares as less than any name, so the leaf search stops at
   it (its key range still partitions the name space; treating
   it as greater would misplace inserts into the previous leaf). */
static int dir_leaf_first_cmp(const uint8_t *blk, const uint8_t *name,
                              uint16_t name_len)
{
    uint32_t n = axfs2_dir_leaf_entry_count(blk);
    if (n == 0)
        return -1;
    uint8_t *rec = (uint8_t *)axfs2_dir_entry_at((uint8_t *)blk, 0);
    uint16_t nl = axfs2_dir_name_len(rec);
    return dir_name_cmp(rec + 2, nl, name, name_len);
}

/* Find the leaf that should hold `name`: the last leaf whose
   first record's name is <= `name`. Returns 0 and sets
   *leaf_block, or -1 if no such leaf exists. */
static int dir_find_leaf_for(struct axfs2_volume *v, uint64_t root_block,
                             const uint8_t *name, uint16_t name_len,
                             uint64_t *leaf_block)
{
    uint8_t idx_blk[AXFS2_BLOCK_SIZE];
    if (read_block(v, root_block, idx_blk) != 0)
        return -1;
    int best = dir_index_find_le(idx_blk, name[0]);
    while (best >= 0) {
        uint64_t lb = axfs2_index_entry_at(idx_blk, (uint32_t)best)->child;
        uint8_t blk[AXFS2_BLOCK_SIZE];
        if (read_block(v, lb, blk) != 0)
            return -1;
        if (dir_leaf_first_cmp(blk, name, name_len) <= 0)
            break;
        best--;
    }
    if (best < 0)
        return -1;
    *leaf_block = axfs2_index_entry_at(idx_blk, (uint32_t)best)->child;
    return 0;
}

/* Ensure a leaf exists that should hold `name`, creating a
   new empty leaf keyed at the first byte of `name` if none
   exists. Returns 0 and sets *leaf_block, or -1 on error. */
static int dir_ensure_leaf_for(struct axfs2_volume *v, uint64_t root_block,
                               const uint8_t *name, uint16_t name_len,
                               uint64_t *leaf_block)
{
    if (dir_find_leaf_for(v, root_block, name, name_len, leaf_block) == 0)
        return 0;
    /* No leaf holds names <= `name`: create one. The new
       leaf's index key is the first byte of `name`. */
    uint64_t block = 0;
    if (axfs2_volume_alloc_block(v, &block) != 0)
        return -1;
    uint8_t blk[AXFS2_BLOCK_SIZE];
    __builtin_memset(blk, 0, sizeof(blk));
    axfs2_dir_leaf_set_entry_count(blk, 0);
    axfs2_block_set_checksum(blk);
    if (write_block(v, block, blk) != 0)
        return -1;
    if (dir_index_insert(v, root_block, name[0], block, 1) != 0)
        return -1;
    *leaf_block = block;
    return 0;
}

/* Find the entry index whose name equals (name, name_len).
   Returns the index, or -1 if not found. */
static int dir_leaf_find(const uint8_t *blk, const uint8_t *name,
                         uint16_t name_len)
{
    uint32_t n = axfs2_dir_leaf_entry_count(blk);
    for (uint32_t i = 0; i < n; i++) {
        uint8_t *rec = (uint8_t *)axfs2_dir_entry_at((uint8_t *)blk, i);
        if (axfs2_dir_name_len(rec) != name_len)
            continue;
        uint16_t nl = axfs2_dir_name_len(rec);
        int cmp = 0;
        for (uint16_t j = 0; j < nl; j++) {
            if (rec[2 + j] != name[j]) {
                cmp = rec[2 + j] < name[j] ? -1 : 1;
                break;
            }
        }
        if (cmp == 0 && nl == name_len)
            return (int)i;
    }
    return -1;
}

/* Split a full leaf: move the tail entries [m, n) into a
   new leaf block, truncate the old leaf to the first m
   entries, and add an index entry for the new leaf to the
   root index. The new leaf's index key is the first byte of
   the first tail entry's name. */
static int dir_split_leaf(struct axfs2_volume *v, uint64_t root_block,
                          uint64_t leaf_block)
{
    uint8_t blk[AXFS2_BLOCK_SIZE];
    if (read_block(v, leaf_block, blk) != 0)
        return -1;
    uint32_t n = axfs2_dir_leaf_entry_count(blk);
    if (n < 2 || n > AXFS2_DIR_LEAF_MAX)
        return -1;
    uint32_t m = n / 2;

    /* New block with the tail records. */
    uint64_t new_block = 0;
    if (axfs2_volume_alloc_block(v, &new_block) != 0)
        return -1;
    uint8_t nb[AXFS2_BLOCK_SIZE];
    __builtin_memset(nb, 0, sizeof(nb));
    uint32_t off = 8;
    for (uint32_t i = m; i < n; i++) {
        uint8_t *rec = (uint8_t *)axfs2_dir_entry_at((uint8_t *)blk, i);
        uint16_t nl = axfs2_dir_name_len(rec);
        uint32_t len = AXFS2_DIR_ENTRY_FIXED + nl;
        __builtin_memcpy(nb + off, rec, len);
        off += len;
    }
    axfs2_dir_leaf_set_entry_count(nb, n - m);
    axfs2_block_set_checksum(nb);
    if (write_block(v, new_block, nb) != 0)
        return -1;

    /* Truncate the old leaf to the first m records. */
    uint8_t nb2[AXFS2_BLOCK_SIZE];
    __builtin_memset(nb2, 0, sizeof(nb2));
    __builtin_memcpy(nb2, blk, 8);
    off = 8;
    for (uint32_t i = 0; i < m; i++) {
        uint16_t nl = axfs2_dir_entry_name_len(blk, i);
        uint32_t len = AXFS2_DIR_ENTRY_FIXED + nl;
        __builtin_memcpy(nb2 + off, blk + off, len);
        off += len;
    }
    axfs2_dir_leaf_set_entry_count(nb2, m);
    axfs2_block_set_checksum(nb2);
    if (write_block(v, leaf_block, nb2) != 0)
        return -1;

    /* Index the new leaf by the first byte of the first
       tail record's name. */
    uint8_t *tail0 = (uint8_t *)axfs2_dir_entry_at((uint8_t *)blk, m);
    uint8_t key = tail0[2];
    if (dir_index_insert(v, root_block, key, new_block, 0) != 0)
        return -1;
    return 0;
}

/* Insert a record into a leaf block, keeping records sorted
   bytewise by name. Returns 0 on success, -1 on invalid
   input, duplicate name, or a full leaf. If the new record
   does not fit, the leaf is split and the insert is
   retried in the re-targeted leaf. */
static int dir_leaf_insert(struct axfs2_volume *v, uint64_t root_block,
                           uint64_t *leaf_block,
                           const uint8_t *name, uint16_t name_len,
                           uint32_t ino, uint8_t type)
{
    uint8_t blk[AXFS2_BLOCK_SIZE];
    if (read_block(v, *leaf_block, blk) != 0)
        return -1;
    uint32_t n = axfs2_dir_leaf_entry_count(blk);
    if (!axfs2_dir_name_valid(name, name_len))
        return -1;

    /* Make room: while the new record would not fit, split
       the leaf and re-target the leaf for the name. */
    for (;;) {
        uint32_t used = 8;
        for (uint32_t i = 0; i < n; i++) {
            uint16_t nl = axfs2_dir_entry_name_len(blk, i);
            used += AXFS2_DIR_ENTRY_FIXED + nl;
        }
        if (used + AXFS2_DIR_ENTRY_FIXED + name_len <=
            AXFS2_BLOCK_SIZE - 8)
            break;
        if (n < 2)
            return -1;
        if (dir_split_leaf(v, root_block, *leaf_block) != 0)
            return -1;
        if (dir_find_leaf_for(v, root_block, name, name_len,
                              leaf_block) != 0)
            return -1;
        if (read_block(v, *leaf_block, blk) != 0)
            return -1;
        n = axfs2_dir_leaf_entry_count(blk);
    }

    /* Capacity check: the records must fit before the CRC. */
    uint32_t used = 8;
    for (uint32_t i = 0; i < n; i++) {
        uint16_t nl = axfs2_dir_entry_name_len(blk, i);
        used += AXFS2_DIR_ENTRY_FIXED + nl;
    }
    if (used + AXFS2_DIR_ENTRY_FIXED + name_len > AXFS2_BLOCK_SIZE - 8)
        return -1;

    /* Find the insertion position. */
    uint32_t pos = n;
    for (uint32_t i = 0; i < n; i++) {
        uint8_t *rec = (uint8_t *)axfs2_dir_entry_at((uint8_t *)blk, i);
        uint16_t nl = axfs2_dir_name_len(rec);
        if (dir_name_cmp(rec + 2, nl, name, name_len) > 0) {
            pos = i;
            break;
        }
    }

    /* Rebuild the block: header, entries [0, pos), the new
       record, then entries [pos, n). The source offsets
       follow the original layout; the destination offsets
       follow the new layout. */
    uint8_t nb[AXFS2_BLOCK_SIZE];
    __builtin_memset(nb, 0, sizeof(nb));
    __builtin_memcpy(nb, blk, 8);
    uint32_t src_off = 8;
    uint32_t dst_off = 8;
    for (uint32_t i = 0; i < pos; i++) {
        uint16_t nl = axfs2_dir_entry_name_len(blk, i);
        uint32_t len = AXFS2_DIR_ENTRY_FIXED + nl;
        __builtin_memcpy(nb + dst_off, blk + src_off, len);
        src_off += len;
        dst_off += len;
    }
    uint8_t *rec = nb + dst_off;
    axfs2_store_le16(rec, name_len);
    __builtin_memcpy(rec + 2, name, name_len);
    axfs2_store_le32(rec + 2 + name_len, ino);
    rec[6 + name_len] = type;
    dst_off += AXFS2_DIR_ENTRY_FIXED + name_len;
    for (uint32_t i = pos; i < n; i++) {
        uint16_t nl = axfs2_dir_entry_name_len(blk, i);
        uint32_t len = AXFS2_DIR_ENTRY_FIXED + nl;
        __builtin_memcpy(nb + dst_off, blk + src_off, len);
        src_off += len;
        dst_off += len;
    }
    axfs2_dir_leaf_set_entry_count(nb, n + 1);
    axfs2_block_set_checksum(nb);
    if (write_block(v, *leaf_block, nb) != 0)
        return -1;
    return 0;
}

/* Remove the record with this filename from a leaf block. */
static int dir_leaf_remove(struct axfs2_volume *v, uint64_t leaf_block,
                          const uint8_t *name, uint16_t name_len)
{
    uint8_t blk[AXFS2_BLOCK_SIZE];
    if (read_block(v, leaf_block, blk) != 0)
        return -1;
    uint32_t n = axfs2_dir_leaf_entry_count(blk);
    int pos = dir_leaf_find(blk, name, name_len);
    if (pos < 0)
        return -1;
    /* Rebuild without entry pos. */
    uint8_t nb[AXFS2_BLOCK_SIZE];
    __builtin_memset(nb, 0, sizeof(nb));
    __builtin_memcpy(nb, blk, 8);
    uint32_t src_off = 8;
    uint32_t dst_off = 8;
    for (uint32_t i = 0; i < n; i++) {
        uint16_t nl = axfs2_dir_entry_name_len(blk, i);
        uint32_t len = AXFS2_DIR_ENTRY_FIXED + nl;
        if ((uint32_t)pos != i) {
            __builtin_memcpy(nb + dst_off, blk + src_off, len);
            dst_off += len;
        }
        src_off += len;
    }
    axfs2_dir_leaf_set_entry_count(nb, n - 1);
    axfs2_block_set_checksum(nb);
    if (write_block(v, leaf_block, nb) != 0)
        return -1;
    return 0;
}

int axfs2_dir_init(struct axfs2_volume *v, uint64_t *root_block)
{
    if (!v || !root_block)
        return -1;
    uint64_t block = 0;
    if (axfs2_volume_alloc_block(v, &block) != 0)
        return -1;
    uint8_t blk[AXFS2_BLOCK_SIZE];
    __builtin_memset(blk, 0, sizeof(blk));
    axfs2_index_set_entry_count(blk, 0);
    axfs2_block_set_checksum(blk);
    if (write_block(v, block, blk) != 0)
        return -1;
    *root_block = block;
    return 0;
}

int axfs2_dir_lookup(struct axfs2_volume *v, uint64_t root_block,
                     const uint8_t *name, uint16_t name_len,
                     uint32_t *ino, uint8_t *type)
{
    if (!v || !name || !ino || !type || !axfs2_dir_name_valid(name, name_len))
        return -1;
    uint64_t leaf_block = 0;
    if (dir_find_leaf_for(v, root_block, name, name_len,
                          &leaf_block) != 0)
        return -1;
    uint8_t blk[AXFS2_BLOCK_SIZE];
    if (read_block(v, leaf_block, blk) != 0)
        return -1;
    uint32_t n = axfs2_dir_leaf_entry_count(blk);
    for (uint32_t i = 0; i < n; i++) {
        uint8_t *rec = (uint8_t *)axfs2_dir_entry_at((uint8_t *)blk, i);
        if (axfs2_dir_name_len(rec) != name_len)
            continue;
        uint16_t nl = axfs2_dir_name_len(rec);
        int match = 1;
        for (uint16_t j = 0; j < nl; j++) {
            if (rec[2 + j] != name[j]) {
                match = 0;
                break;
            }
        }
        if (match) {
            *ino = axfs2_dir_inode_number(rec);
            *type = axfs2_dir_entry_type(rec);
            return 0;
        }
    }
    return -1;
}

int axfs2_dir_insert(struct axfs2_volume *v, uint64_t root_block,
                      const uint8_t *name, uint16_t name_len,
                      uint32_t ino, uint8_t type)
{
    if (!v || !name || !ino || !type || !axfs2_dir_name_valid(name, name_len))
        return -1;
    axfs2_volume_note_parent(v, root_block);
    /* Duplicate names are rejected. */
    {
        uint32_t dino = 0;
        uint8_t dtype = 0;
        if (axfs2_dir_lookup(v, root_block, name, name_len,
                             &dino, &dtype) == 0)
            return -1;
    }
    uint64_t leaf_block = 0;
    if (dir_ensure_leaf_for(v, root_block, name, name_len,
                            &leaf_block) != 0)
        return -1;
    return dir_leaf_insert(v, root_block, &leaf_block,
                           name, name_len, ino, type);
}

int axfs2_dir_remove(struct axfs2_volume *v, uint64_t root_block,
                      const uint8_t *name, uint16_t name_len)
{
    if (!v || !name || !axfs2_dir_name_valid(name, name_len))
        return -1;
    axfs2_volume_note_parent(v, root_block);
    uint64_t leaf_block = 0;
    if (dir_find_leaf_for(v, root_block, name, name_len,
                          &leaf_block) != 0)
        return -1;
    /* The record's position in the leaf decides whether
       the leaf's first record changes. */
    uint8_t blk[AXFS2_BLOCK_SIZE];
    if (read_block(v, leaf_block, blk) != 0)
        return -1;
    int pos = dir_leaf_find(blk, name, name_len);
    if (pos < 0)
        return -1;
    if (dir_leaf_remove(v, leaf_block, name, name_len) != 0)
        return -1;
    /* Removing the leaf's first record changes the
       leaf's index key (or empties it). */
    if (pos == 0 && dir_index_rekey(v, root_block, leaf_block) != 0)
        return -1;
    return 0;
}
