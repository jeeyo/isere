#ifndef ISERE_RAFT_IO_H_
#define ISERE_RAFT_IO_H_

#include <stddef.h>
#include <stdint.h>

#include "src/raft.h"
#include "join.h"
#include "store.h"

// The I/O the Raft core runs on (struct raft_io), on isère's event loop: a store for its
// state, timers, and one TCP connection to each peer for what this node sends. What a peer
// sends arrives on the connection that peer opened; each message is confirmed with a byte
// on the same connection, which is how a dead one is noticed.
//
// Each message is a frame authenticated with a key all nodes share (HMAC-SHA256 over sender,
// receiver and content). It isn't encrypted, and it can be replayed: Raft accepts duplicates
// and ignores old terms, so a replay can delay an election but not change what is agreed.

#define ISERE_RAFT_MAX_PEERS 6
#define ISERE_RAFT_KEY_MIN 16
#define ISERE_RAFT_KEY_MAX 64

// Where to reach a node is this node's own business. In Raft's configuration, which must be
// the same everywhere, a node's address is its id in decimal.
typedef struct {
  raft_id id;
  char ip[16];  // IPv4, not a name: resolving one would block the event loop
  uint16_t port;
} isere_raft_peer_t;

typedef struct {
  raft_id id;
  uint16_t port;       // where this node listens for its peers
  isere_raft_peer_t peers[ISERE_RAFT_MAX_PEERS];  // the others
  unsigned n_peers;
  uint8_t key[ISERE_RAFT_KEY_MAX];
  size_t key_len;
  // The largest message, 0 for 1 MB. A node that is far behind gets its entries in several,
  // but one entry or a snapshot must fit in one.
  size_t max_message;
  // Optional founding and rejoin state. Its lifetime is that of the I/O.
  isere_join_t *join;
  uint64_t (*wall_ms)(void);  // clock used to admit cron claims
} isere_raft_io_config_t;

typedef struct {
  uint64_t sent;        // messages handed to the network
  uint64_t dropped;     // messages not sent: no connection, or too many waiting
  uint64_t received;    // messages passed on to Raft
  uint64_t rejected;    // connections closed for a bad frame
  unsigned connected;   // peers this node has a connection to
} isere_raft_io_stats_t;

// The store must outlive the raft_io, which outlives the raft_close() callback.
int isere_raft_io_init(struct raft_io *io, const isere_raft_io_config_t *config, isere_raft_store_t *store);
// Bring up the peer transport before raft_start(), so a blank node can exchange hellos.
int isere_raft_io_listen(struct raft_io *io);
void isere_raft_io_probe(struct raft_io *io);
void isere_raft_io_deinit(struct raft_io *io);

// The code of the first storage failure, else 0. From then on the node sends nothing, and
// should be closed: it can no longer promise what it has stored.
int isere_raft_io_failed(const struct raft_io *io);
void isere_raft_io_stats(const struct raft_io *io, isere_raft_io_stats_t *stats);
// how many peers confirmed a message in the last `within_ms`
unsigned isere_raft_io_in_touch(const struct raft_io *io, unsigned within_ms);

// Return the time a majority of recently heard clocks within max_skew_ms have reached,
// capped at the local time, or zero if there is no such majority.
uint64_t isere_raft_io_clock_cutoff(const struct raft_io *io, uint64_t now, unsigned within_ms,
  uint64_t max_skew_ms);

#endif /* ISERE_RAFT_IO_H_ */
