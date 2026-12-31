#ifndef ISERE_RAFT_JOIN_H_
#define ISERE_RAFT_JOIN_H_

#include <stddef.h>
#include <stdint.h>

// How a node whose storage holds nothing comes to take part. It may be new, or have lost its
// storage, and with that what it voted and which entries it confirmed. Raft is only right as
// long as nobody forgets those: taken for new, it could vote a second time in a term, or elect
// a leader that lacks what was agreed.
//
// src/cron_nodes.c persists each phase before using it. tests/raft/test_join.c exercises
// this state machine with dqlite's Raft core and simulated storage and transport:
//
// Each storage gets a random ID when it is first used, before anything is sent. The nodes with
// empty storage tell the others theirs, and which they have heard of.
//
//   Founding. A blank node that sees agreement on the storage IDs records the list as
//   PREPARED. It cannot prepare another list on that storage. It may start Raft only when
//   all peers have prepared the same list, or a peer with that list has already started.
//   If storage is erased mid-formation before any member survives, formation can stall.
//
//   Joining. If it isn't in the list, it lost its storage. It asks all the others for their
//   terms. Whoever it voted for had stored that term, and whoever sent it entries too, so it
//   can't have done either in a later term than the latest of theirs. It starts one after that,
//   and refuses what comes from earlier ones. That also makes the leader, which still
//   believes that it has the entries it confirmed, step down, and a new one asks again.
//   It neither votes nor stands for election until it has a committed entry of its first term
//   or a later one: the leader that wrote it had all that was agreed before, and so has this
//   node then.
//
// After formation a majority must retain its storage. A blank replacement needs reports
// from all peers to choose its first term. Raft messages also have to carry the founding IDs
// so traffic for an old cluster cannot enter a newly formed one.

#define ISERE_JOIN_MAX 7

typedef enum {
  ISERE_JOIN_BLANK = 1,   // nothing was ever stored here
  ISERE_JOIN_PREPARED,    // founder list stored, waiting for peers to prepare it
  ISERE_JOIN_JOINING,     // must not vote yet
  ISERE_JOIN_MEMBER,
} isere_join_phase_t;

// what must be stored
typedef struct {
  uint64_t storage;                    // this storage's ID, not 0
  uint64_t term;                       // the first it may take part in, when joining
  uint64_t founders[ISERE_JOIN_MAX];   // 0 while blank
  uint32_t phase;
  uint32_t node;                       // owner of the persisted record, counted from 1
} isere_join_state_t;

typedef struct {
  uint64_t boot;      // a random number of the sender's, new each time it starts
  uint64_t echo;      // the receiver's, as far as the sender knows: this is no older than that
  uint64_t storage;
  uint64_t term;
  uint64_t ids[ISERE_JOIN_MAX];  // the founders; from a blank node the storages it has heard of
  uint32_t phase;
  uint32_t n;
} isere_join_hello_t;

typedef struct {
  isere_join_state_t state;
  uint64_t boot;
  unsigned n;
  unsigned self;                             // nodes count from 0 here
  uint64_t boots[ISERE_JOIN_MAX];            // the others' `boot`
  isere_join_hello_t heard[ISERE_JOIN_MAX];  // the latest since this node started; phase 0: none
} isere_join_t;

// `state` is what was stored; a blank one has an ID and its phase. `boot` is random, not 0.
void isere_join_init(isere_join_t *join, unsigned n, unsigned self, const isere_join_state_t *state, uint64_t boot);

// What to send node `to`. Blank and prepared nodes poll all peers.
void isere_join_hello(const isere_join_t *join, unsigned to, uint64_t term, isere_join_hello_t *hello);
// one from node `from`; 1 if it wants an answer, -1 if it is malformed
int isere_join_heard(isere_join_t *join, unsigned from, const void *hello, size_t len);
// how many of the others have answered since this node started
unsigned isere_join_n_heard(const isere_join_t *join);

// For a blank or prepared node: 1 after a phase change. Store join->state before making
// another decision, sending a hello, or starting Raft.
int isere_join_decide(isere_join_t *join);
// For a joining one, with the term of the last entry it applied: 1 once it may vote, as above
int isere_join_caught_up(isere_join_t *join, uint64_t applied_term);

#endif /* ISERE_RAFT_JOIN_H_ */
