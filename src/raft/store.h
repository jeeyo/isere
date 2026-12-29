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
// Files, each a header with a checksum and then the content:
//   meta               node id, term, vote
//   snapshot           the latest snapshot
//   log-<first index>  the entries of one append, in hex so that names sort by index

// The few file operations it needs, so that the same code runs on a file system, on a
// simulated disk (tests/raft/test_store.c) and, later, on littlefs. They return Raft codes.
typedef struct isere_raft_fs {
  void *ctx;
  // replaces a file as a whole: after losing power it has its old content or the new one
  int (*write)(void *ctx, const char *name, const struct raft_buffer *parts, unsigned n);
  // the content in *data (raft_malloc), or RAFT_NOTFOUND
  int (*read)(void *ctx, const char *name, void **data, size_t *len);
  int (*remove)(void *ctx, const char *name);
  int (*list)(void *ctx, void (*cb)(void *arg, const char *name), void *arg);
  // every write and remove before it survives losing power; without it, any of them may not
  int (*sync)(void *ctx);
  void (*close)(void *ctx);
} isere_raft_fs_t;

#define ISERE_RAFT_FILE_NAME_MAX 32

// the directory `dir`, created if needed and locked against a second process
int isere_raft_fs_posix(isere_raft_fs_t *fs, const char *dir);

typedef struct isere_raft_store isere_raft_store_t;

// takes over fs, which closes with the store (also if this fails)
int isere_raft_store_open(isere_raft_store_t **store, isere_raft_fs_t *fs, raft_id id);
void isere_raft_store_close(isere_raft_store_t *store);
// describes the latest failure
const char *isere_raft_store_error(const isere_raft_store_t *store);
// whether it holds no log and no snapshot: a new node, or one that lost its storage
int isere_raft_store_is_empty(const isere_raft_store_t *store);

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
