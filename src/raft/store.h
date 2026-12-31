#ifndef ISERE_RAFT_STORE_H_
#define ISERE_RAFT_STORE_H_

#include <stddef.h>
#include <stdint.h>

#include "src/raft.h"

// What a node must not forget: its term and vote, its log and its latest snapshot. Each
// function that changes something returns once that survives losing power, or fails; after
// one failure all later ones fail, because what is on the disk is then unknown (a second
// fsync() can succeed without having saved what the first one couldn't).
//
// It keeps them in isère's persistent storage (include/storage.h), as files that are each a header
// with a checksum and then the content:
//   raft-meta               node id, term, vote
//   raft-snapshot           the latest snapshot
//   raft-log-<first index>  the entries of one append, in hex so that names sort by index
//
// Appends are cheap in littlefs's directory while they are small. One over about 160 bytes takes a
// sector of its own there, of which a board has few (ISERE_STORAGE_KB): a snapshot must come
// before they run out, as a store that found no room stays failed.
//
// A storage device that was swapped for another node's, or whose files were changed, isn't used:
// opening fails. A blank one can't be told from a new node's, see isere_raft_store_is_empty().

typedef struct isere_raft_store isere_raft_store_t;

// The storage must be open (isere_storage_open()) and stay so until the store is closed. Close
// the store also if this fails.
int isere_raft_store_open(isere_raft_store_t **store, raft_id id);
void isere_raft_store_close(isere_raft_store_t *store);
// describes the latest failure
const char *isere_raft_store_error(const isere_raft_store_t *store);
// Whether it holds no log and no snapshot: a new node, or one that lost its storage. One that did
// may have voted, so it must not start as a new one unless someone says that it is.
int isere_raft_store_is_empty(const isere_raft_store_t *store);
raft_term isere_raft_store_term(const isere_raft_store_t *store);

int isere_raft_store_load(isere_raft_store_t *store, raft_term *term, raft_id *voted_for,
  struct raft_snapshot **snapshot, raft_index *start_index, struct raft_entry **entries, size_t *n);
int isere_raft_store_bootstrap(isere_raft_store_t *store, const struct raft_configuration *conf);
// also forgets the vote, which was for an earlier term
int isere_raft_store_set_term(isere_raft_store_t *store, raft_term term);
int isere_raft_store_set_vote(isere_raft_store_t *store, raft_id voted_for);
int isere_raft_store_append(isere_raft_store_t *store, const struct raft_entry *entries, unsigned n);
// removes the entries from `index` on
int isere_raft_store_truncate(isere_raft_store_t *store, raft_index index);
// keeps `trailing` entries up to the snapshot, or if 0 replaces the whole log with it
int isere_raft_store_snapshot_put(isere_raft_store_t *store, unsigned trailing, const struct raft_snapshot *snapshot);
int isere_raft_store_snapshot_get(isere_raft_store_t *store, struct raft_snapshot **snapshot);

#endif /* ISERE_RAFT_STORE_H_ */
