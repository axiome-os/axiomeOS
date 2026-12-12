#ifndef AXFS2_CORE_TRANSACTION_H
#define AXFS2_CORE_TRANSACTION_H

#include "volume.h"

/* Transaction API (axiomefs2.md, section 10).
   Metadata changes performed between begin and commit are
   staged in memory (see axfs2_volume_write_block); the blocks
   on disk are unchanged until commit flushes the staged
   writes. The commit then flushes the block device and
   updates the superblock (primary and backup) transaction
   id. The transaction id in the superblock is the commit
   point. */

/* Mark a transaction on volume `v`. Returns 0 on success, -1 on
   invalid arguments or if a transaction is already active. */
int axfs2_transaction_begin(struct axfs2_volume *v);

/* Publish the active transaction: flush the block device so
   that all blocks written during the transaction are visible,
   then update the superblock (primary and backup) with the
   new transaction id, and flush again. Returns 0 on success,
   -1 if no transaction is active or I/O fails. */
int axfs2_transaction_commit(struct axfs2_volume *v);

/* Discard the active transaction. Blocks written during the
   transaction are not referenced by the committed state and
   are reclaimed by the recovery pass. Returns 0 on success,
   -1 if no transaction is active. */
int axfs2_transaction_abort(struct axfs2_volume *v);

/* Predicate: is a transaction active on volume `v`? */
int axfs2_transaction_active(const struct axfs2_volume *v);

#endif
