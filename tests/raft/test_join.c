// src/raft/join.c on a simulated cluster: how nodes start together, and how one that lost its
// storage takes part again. Each node is a real struct raft on a simulated disk and network,
// while nodes crash, lose their storage and are cut off from each other at random. Checked:
//
//   - no term has two leaders
//   - what one node applied, all apply, in the same order: nothing agreed on is lost
//   - after formation, with fewer than half of the storages lost at a time, all are voting
//     members and agree on new entries again once the faults stop
//
// Usage: raft-join [first seed] [seeds] [any]
//        any: allow erases during formation and loss of a majority, and check safety

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "join.h"

#include "src/raft.h"
#include "src/raft/configuration.h"
#include "src/raft/log.h"

#define STEP_MS 10
#define HEARTBEAT_MS 100
#define ELECTION_MS 1000
#define HELLO_MS 200
#define FAULTS_MS 60000
#define SETTLE_MS 60000
#define MAX_N 5
#define MAX_APPLIED 65536
#define MAX_TERMS 65536

static unsigned seed;
static uint64_t now;
static int verbose;

#define CHECK(cond) do { if (!(cond)) { \
  fprintf(stderr, "%s:%d: seed %u at %llu ms: %s\n", __FILE__, __LINE__, seed, (unsigned long long)now, #cond); \
  abort(); } } while (0)
#define SAY(...) do { if (verbose) { printf("%7llu ", (unsigned long long)now); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint64_t rnd64(void)
{
  static unsigned seeded;
  static uint64_t state;
  if (seeded != seed + 1) {
    seeded = seed + 1;
    state = 0x9e3779b97f4a7c15ull * (seed + 1);
  }
  state ^= state << 13;
  state ^= state >> 7;
  state ^= state << 17;
  return state;
}

static unsigned rnd(unsigned n)
{
  return (unsigned)((rnd64() >> 20) % n);
}

// ---------------------------------------------------------------------------
// the nodes

typedef struct {
  isere_join_state_t state;
  raft_term term;
  raft_id vote;
  struct raft_entry *entries;   // from index `first` on
  raft_index first;
  unsigned n;
  int has_snapshot;
  struct raft_snapshot snapshot;
  struct raft_buffer snapshot_data;
} disk_t;

typedef enum { DONE_SEND, DONE_APPEND, DONE_TRUNCATE, DONE_PUT, DONE_GET } done_kind_t;

typedef struct done_s {
  struct done_s *next;
  done_kind_t kind;
  void *req;
  struct raft_snapshot *snapshot;
} done_t;

typedef struct {
  int up, started, closed;
  int lost;                   // its storage, and it isn't a voting member again
  disk_t disk;
  isere_join_t join;
  struct raft_io io;
  struct raft_fsm fsm;
  struct raft raft;
  raft_io_tick_cb tick;
  raft_io_recv_cb recv;
  raft_io_close_cb close;
  uint64_t next_tick, next_hello;
  done_t *done, *done_tail;
  uint64_t applied;           // how many entries its state machine has
} node_t;

typedef struct message_s {
  struct message_s *next;
  uint64_t due;
  unsigned from, to;
  int is_hello;
  uint64_t founders[ISERE_JOIN_MAX];
  isere_join_hello_t hello;
  struct raft_message raft;
} message_t;

static node_t nodes[MAX_N];
static unsigned n_nodes;
static int cut[MAX_N][MAX_N];
static uint64_t last_due[MAX_N][MAX_N];
static message_t *messages;
static unsigned loss;         // messages lost, in %
static unsigned slow;         // messages that take long, in %

// what the nodes may not disagree on
static uint64_t applied[MAX_APPLIED];
static uint64_t n_applied;
static uint64_t leaders[MAX_TERMS];   // the storage of each term's
static unsigned n_founded, n_joined, n_promoted, n_lost, n_resets;
static unsigned founding_members;

static struct raft_buffer copy(const struct raft_buffer *buf)
{
  struct raft_buffer c = { .base = raft_malloc(buf->len > 0 ? buf->len : 1), .len = buf->len };
  memcpy(c.base, buf->base, buf->len);
  return c;
}

// entries whose data is one allocation, as Raft expects of what it receives or loads
static struct raft_entry *copy_entries(const struct raft_entry *from, unsigned n)
{
  if (n == 0) {
    return NULL;
  }
  size_t len = 0;
  for (unsigned i = 0; i < n; i++) {
    len += (from[i].buf.len + 7) & ~(size_t)7;
  }
  struct raft_entry *entries = raft_calloc(n, sizeof(*entries));
  uint8_t *batch = raft_malloc(len > 0 ? len : 1);
  size_t at = 0;
  for (unsigned i = 0; i < n; i++) {
    entries[i] = (struct raft_entry){ .term = from[i].term, .type = from[i].type, .batch = batch,
      .buf = { .base = batch + at, .len = from[i].buf.len } };
    memcpy(entries[i].buf.base, from[i].buf.base, from[i].buf.len);
    at += (from[i].buf.len + 7) & ~(size_t)7;
  }
  return entries;
}

static void free_entries(struct raft_entry *entries, unsigned n)
{
  if (n > 0) {
    raft_free(entries[0].batch);
    raft_free(entries);
  }
}

// ---------------------------------------------------------------------------
// the disk: what is written stays

static void disk_cut(disk_t *d, unsigned from, unsigned to)
{
  for (unsigned i = from; i < to; i++) {
    raft_free(d->entries[i].buf.base);
  }
}

static void disk_free_snapshot(disk_t *d)
{
  if (d->has_snapshot) {
    raft_configuration_close(&d->snapshot.configuration);
    raft_free(d->snapshot_data.base);
    d->has_snapshot = 0;
  }
}

static void disk_wipe(disk_t *d)
{
  disk_cut(d, 0, d->n);
  raft_free(d->entries);
  disk_free_snapshot(d);
  memset(d, 0, sizeof(*d));
  d->first = 1;
}

static void disk_append(disk_t *d, const struct raft_entry *entries, unsigned n)
{
  d->entries = raft_realloc(d->entries, (d->n + n) * sizeof(*entries));
  for (unsigned i = 0; i < n; i++) {
    d->entries[d->n++] = (struct raft_entry){ .term = entries[i].term, .type = entries[i].type,
      .buf = copy(&entries[i].buf) };
  }
}

static struct raft_snapshot *disk_snapshot(const disk_t *d)
{
  struct raft_snapshot *s = raft_calloc(1, sizeof(*s));
  *s = d->snapshot;
  raft_configuration_init(&s->configuration);
  CHECK(configurationCopy(&d->snapshot.configuration, &s->configuration) == 0);
  s->bufs = raft_malloc(sizeof(*s->bufs));
  s->bufs[0] = copy(&d->snapshot_data);
  s->n_bufs = 1;
  return s;
}

// ---------------------------------------------------------------------------
// struct raft_io

static bool any_state(const struct sm *sm, int prev)
{
  return true;
}

static const struct sm_conf req_states[] = {
  [0] = { .flags = SM_INITIAL, .allowed = BITS(1) | BITS(2), .name = "start" },
  [1] = { .flags = SM_FINAL, .name = "done" },
  [2] = { .flags = SM_FINAL | SM_FAILURE, .name = "failed" },
};

static node_t *node_of(const struct raft_io *io)
{
  return io->impl;
}

static done_t *complete(node_t *node, done_kind_t kind, void *req)
{
  done_t *d = raft_calloc(1, sizeof(*d));
  d->kind = kind;
  d->req = req;
  if (node->done_tail != NULL) {
    node->done_tail->next = d;
  } else {
    node->done = d;
  }
  node->done_tail = d;
  return d;
}

static void deliver_done(node_t *node)
{
  done_t *d = node->done;
  node->done = node->done_tail = NULL;
  while (d != NULL) {
    done_t *next = d->next;
    if (d->kind == DONE_SEND) {
      struct raft_io_send *req = d->req;
      req->cb(req, 0);
    } else if (d->kind == DONE_APPEND) {
      struct raft_io_append *req = d->req;
      sm_done(&req->sm, 1, 2, 0);
      sm_fini(&req->sm);
      req->cb(req, 0);
    } else if (d->kind == DONE_TRUNCATE) {
      struct raft_io_truncate *req = d->req;
      sm_done(&req->sm, 1, 2, 0);
      sm_fini(&req->sm);
      raft_free(req);
    } else if (d->kind == DONE_PUT) {
      struct raft_io_snapshot_put *req = d->req;
      req->cb(req, 0);
    } else {
      struct raft_io_snapshot_get *req = d->req;
      req->cb(req, d->snapshot, 0);
    }
    raft_free(d);
    d = next;
  }
}

static int io_init(struct raft_io *io, raft_id id, const char *address)
{
  return 0;
}

static void io_close(struct raft_io *io, raft_io_close_cb cb)
{
  node_of(io)->close = cb;
}

static int io_load(struct raft_io *io, raft_term *term, raft_id *vote, struct raft_snapshot **snapshot,
  raft_index *start, struct raft_entry *entries[], size_t *n)
{
  disk_t *d = &node_of(io)->disk;
  *term = d->term;
  *vote = d->vote;
  *snapshot = d->has_snapshot ? disk_snapshot(d) : NULL;
  *start = d->first;
  *entries = copy_entries(d->entries, d->n);
  *n = d->n;
  return 0;
}

static int io_start(struct raft_io *io, unsigned msecs, raft_io_tick_cb tick, raft_io_recv_cb recv)
{
  node_t *node = node_of(io);
  node->tick = tick;
  node->recv = recv;
  node->next_tick = now + rnd(HEARTBEAT_MS);
  return 0;
}

static int io_bootstrap(struct raft_io *io, const struct raft_configuration *conf)
{
  disk_t *d = &node_of(io)->disk;
  CHECK(d->n == 0 && !d->has_snapshot && d->term <= 1 && d->vote == 0);
  d->term = 1;
  struct raft_entry entry = { .term = 1, .type = RAFT_CHANGE };
  CHECK(configurationEncode(conf, &entry.buf) == 0);
  disk_append(d, &entry, 1);
  raft_free(entry.buf.base);
  return 0;
}

static int io_recover(struct raft_io *io, const struct raft_configuration *conf)
{
  return RAFT_INVALID;
}

static int io_set_term(struct raft_io *io, raft_term term)
{
  node_of(io)->disk.term = term;
  node_of(io)->disk.vote = 0;
  return 0;
}

static int io_set_vote(struct raft_io *io, raft_id id)
{
  node_t *node = node_of(io);
  CHECK(node->disk.state.phase == ISERE_JOIN_MEMBER);
  node->disk.vote = id;
  return 0;
}

static int is_vote(unsigned short type)
{
  return type == RAFT_IO_REQUEST_VOTE || type == RAFT_IO_REQUEST_VOTE_RESULT || type == RAFT_IO_TIMEOUT_NOW;
}

static void post(message_t *m)
{
  uint64_t delay = rnd(100) < slow ? rnd(3000) : 1 + rnd(30);
  m->due = now + delay;
  if (!m->is_hello) {
    // as on one connection: in order
    if (m->due < last_due[m->from][m->to]) {
      m->due = last_due[m->from][m->to];
    }
    last_due[m->from][m->to] = m->due;
  }
  message_t **at = &messages;
  while (*at != NULL && (*at)->due <= m->due) {
    at = &(*at)->next;
  }
  m->next = *at;
  *at = m;
}

static void free_message(message_t *m)
{
  if (!m->is_hello && m->raft.type == RAFT_IO_APPEND_ENTRIES) {
    free_entries(m->raft.append_entries.entries, m->raft.append_entries.n_entries);
  } else if (!m->is_hello && m->raft.type == RAFT_IO_INSTALL_SNAPSHOT) {
    raft_configuration_close(&m->raft.install_snapshot.conf);
    raft_free(m->raft.install_snapshot.data.base);
  }
  free(m);
}

static int io_send(struct raft_io *io, struct raft_io_send *req, const struct raft_message *message, raft_io_send_cb cb)
{
  node_t *node = node_of(io);
  unsigned from = (unsigned)(node - nodes), to = (unsigned)message->server_id - 1;
  req->cb = cb;
  complete(node, DONE_SEND, req);
  if (node->close != NULL || cut[from][to] || rnd(100) < loss ||
      (node->join.state.phase != ISERE_JOIN_MEMBER && is_vote(message->type))) {
    return 0;
  }
  message_t *m = calloc(1, sizeof(*m));
  m->from = from;
  m->to = to;
  memcpy(m->founders, node->join.state.founders, sizeof(m->founders));
  m->raft = *message;
  m->raft.server_id = from + 1;
  if (message->type == RAFT_IO_REQUEST_VOTE_RESULT && message->request_vote_result.pre_vote &&
      !message->request_vote_result.vote_granted && node->raft.current_term > message->request_vote_result.term) {
    // Report the actual term on rejection. Otherwise two surviving voters can stall:
    // the voter with the newer log keeps asking for a term the other has already passed.
    m->raft.request_vote_result.term = node->raft.current_term;
  }
  if (message->type == RAFT_IO_APPEND_ENTRIES) {
    m->raft.append_entries.entries = copy_entries(message->append_entries.entries, message->append_entries.n_entries);
  } else if (message->type == RAFT_IO_INSTALL_SNAPSHOT) {
    raft_configuration_init(&m->raft.install_snapshot.conf);
    CHECK(configurationCopy(&message->install_snapshot.conf, &m->raft.install_snapshot.conf) == 0);
    m->raft.install_snapshot.data = copy(&message->install_snapshot.data);
  }
  post(m);
  return 0;
}

static int io_append(struct raft_io *io, struct raft_io_append *req, const struct raft_entry entries[], unsigned n,
  raft_io_append_cb cb)
{
  node_t *node = node_of(io);
  sm_init(&req->sm, any_state, NULL, req_states, "append", 0);
  req->cb = cb;
  disk_append(&node->disk, entries, n);
  complete(node, DONE_APPEND, req);
  return 0;
}

static int io_truncate(struct raft_io *io, struct raft_io_truncate *req, raft_index index)
{
  node_t *node = node_of(io);
  disk_t *d = &node->disk;
  sm_init(&req->sm, any_state, NULL, req_states, "truncate", 0);
  if (index < d->first + d->n) {
    unsigned keep = index > d->first ? (unsigned)(index - d->first) : 0;
    disk_cut(d, keep, d->n);
    d->n = keep;
  }
  complete(node, DONE_TRUNCATE, req);
  return 0;
}

static int io_snapshot_put(struct raft_io *io, unsigned trailing, struct raft_io_snapshot_put *req,
  const struct raft_snapshot *snapshot, raft_io_snapshot_put_cb cb)
{
  node_t *node = node_of(io);
  disk_t *d = &node->disk;
  disk_free_snapshot(d);
  d->snapshot = *snapshot;
  raft_configuration_init(&d->snapshot.configuration);
  CHECK(configurationCopy(&snapshot->configuration, &d->snapshot.configuration) == 0);
  CHECK(snapshot->n_bufs == 1);
  d->snapshot_data = copy(&snapshot->bufs[0]);
  d->has_snapshot = 1;
  raft_index first = trailing == 0 ? snapshot->index + 1 :
    snapshot->index > trailing ? snapshot->index - trailing + 1 : 1;
  unsigned drop = trailing == 0 ? d->n : first > d->first ? (unsigned)(first - d->first) : 0;
  drop = drop > d->n ? d->n : drop;
  disk_cut(d, 0, drop);
  if (drop > 0 && drop < d->n) {
    memmove(d->entries, d->entries + drop, (d->n - drop) * sizeof(*d->entries));
  }
  d->n -= drop;
  d->first = d->n == 0 ? snapshot->index + 1 : d->first + drop;
  req->cb = cb;
  complete(node, DONE_PUT, req);
  return 0;
}

static int io_snapshot_get(struct raft_io *io, struct raft_io_snapshot_get *req, raft_io_snapshot_get_cb cb)
{
  node_t *node = node_of(io);
  req->cb = cb;
  complete(node, DONE_GET, req)->snapshot = disk_snapshot(&node->disk);
  return 0;
}

static raft_time io_time(struct raft_io *io)
{
  return now;
}

static int io_random(struct raft_io *io, int min, int max)
{
  return max > min ? min + (int)rnd((unsigned)(max - min)) : min;
}

// ---------------------------------------------------------------------------
// the state machine: a list of numbers, each new

static int fsm_apply(struct raft_fsm *fsm, const struct raft_buffer *buf)
{
  node_t *node = fsm->data;
  uint64_t value;
  memcpy(&value, buf->base, sizeof(value));
  CHECK(n_applied < MAX_APPLIED);
  if (node->applied == n_applied) {
    applied[n_applied++] = value;
  }
  CHECK(applied[node->applied] == value);
  node->applied++;
  return 0;
}

static int fsm_snapshot(struct raft_fsm *fsm, struct raft_buffer *bufs[], unsigned *n_bufs)
{
  node_t *node = fsm->data;
  *bufs = raft_malloc(sizeof(**bufs));
  (*bufs)[0] = copy(&(struct raft_buffer){ .base = &node->applied, .len = sizeof(node->applied) });
  *n_bufs = 1;
  return 0;
}

static int fsm_restore(struct raft_fsm *fsm, struct raft_buffer *buf)
{
  node_t *node = fsm->data;
  memcpy(&node->applied, buf->base, sizeof(node->applied));
  CHECK(node->applied <= n_applied);
  raft_free(buf->base);
  return 0;
}

// ---------------------------------------------------------------------------
// what src/cron_nodes.c does

static void start_raft(node_t *node)
{
  disk_t *d = &node->disk;
  if (node->join.state.phase == ISERE_JOIN_JOINING) {
    if (d->term < node->join.state.term) {
      d->term = node->join.state.term;
      d->vote = 0;
    }
  } else if (node->join.state.term == 0 && d->n == 0 && !d->has_snapshot) {
    struct raft_configuration conf;
    raft_configuration_init(&conf);
    for (unsigned i = 0; i < n_nodes; i++) {
      char address[4] = { (char)('1' + i) };
      CHECK(raft_configuration_add(&conf, i + 1, address, RAFT_VOTER) == 0);
    }
    CHECK(raft_bootstrap(&node->raft, &conf) == 0);
    raft_configuration_close(&conf);
  }
  CHECK(raft_start(&node->raft) == 0);
  node->started = 1;
}

static void start_node(unsigned i)
{
  node_t *node = &nodes[i];
  int lost = node->lost;
  disk_t disk = node->disk;
  memset(node, 0, sizeof(*node));
  node->disk = disk;
  node->lost = lost;
  node->up = 1;
  if (node->disk.state.phase == 0) {
    node->disk.state.phase = ISERE_JOIN_BLANK;
    node->disk.state.node = i + 1;
    node->disk.state.storage = rnd64() | 1;
  }
  isere_join_init(&node->join, n_nodes, i, &node->disk.state, rnd64() | 1);
  node->io = (struct raft_io){ .version = 1, .impl = node, .init = io_init, .close = io_close, .load = io_load,
    .start = io_start, .bootstrap = io_bootstrap, .recover = io_recover, .set_term = io_set_term,
    .set_vote = io_set_vote, .send = io_send, .append = io_append, .truncate = io_truncate,
    .snapshot_put = io_snapshot_put, .snapshot_get = io_snapshot_get, .time = io_time, .random = io_random };
  node->fsm = (struct raft_fsm){ .version = 1, .data = node, .apply = fsm_apply, .snapshot = fsm_snapshot,
    .restore = fsm_restore };
  char address[4] = { (char)('1' + i) };
  CHECK(raft_init(&node->raft, &node->io, &node->fsm, i + 1, address) == 0);
  raft_set_election_timeout(&node->raft, ELECTION_MS);
  raft_set_heartbeat_timeout(&node->raft, HEARTBEAT_MS);
  raft_set_pre_vote(&node->raft, true);
  raft_set_snapshot_threshold(&node->raft, 32);
  raft_set_snapshot_trailing(&node->raft, 8);
  if (node->join.state.phase >= ISERE_JOIN_JOINING) {
    start_raft(node);
  }
}

static void on_closed(struct raft *raft)
{
  ((node_t *)raft->data)->closed = 1;
}

static void stop_node(unsigned i)
{
  node_t *node = &nodes[i];
  node->raft.data = node;
  raft_close(&node->raft, on_closed);
  while (node->done != NULL) {
    deliver_done(node);
  }
  node->close(&node->io);
  CHECK(node->closed);
  node->up = 0;
}

static int has_founders(void)
{
  for (unsigned i = 0; i < n_nodes; i++) {
    if (nodes[i].disk.state.phase >= ISERE_JOIN_PREPARED) {
      return 1;
    }
  }
  return 0;
}

static void lose_storage(unsigned i)
{
  if (nodes[i].up) {
    stop_node(i);
  }
  nodes[i].lost = has_founders();
  n_lost += (unsigned)nodes[i].lost;
  disk_wipe(&nodes[i].disk);
  SAY("%u loses its storage", i + 1);
  if (nodes[i].lost && !has_founders()) {
    // No disk can resume the old Raft group. A new founding list starts a new history.
    n_applied = 0;
    memset(leaders, 0, sizeof(leaders));
    n_resets++;
    for (unsigned j = 0; j < n_nodes; j++) {
      nodes[j].lost = 0;
    }
  }
}

static unsigned storages_lost(void)
{
  unsigned n = 0;
  for (unsigned i = 0; i < n_nodes; i++) {
    n += (unsigned)nodes[i].lost;
  }
  return n;
}

static void send_hello(unsigned from, unsigned to)
{
  node_t *node = &nodes[from];
  if (cut[from][to] || rnd(100) < loss) {
    return;
  }
  uint64_t term = node->started ? node->raft.current_term : node->disk.term;
  message_t *m = calloc(1, sizeof(*m));
  m->from = from;
  m->to = to;
  m->is_hello = 1;
  isere_join_hello(&node->join, to, term, &m->hello);
  post(m);
}

static void decide(unsigned i)
{
  node_t *node = &nodes[i];
  if (!isere_join_decide(&node->join)) {
    return;
  }
  node->disk.state = node->join.state;
  if (node->join.state.phase == ISERE_JOIN_PREPARED) {
    SAY("%u prepares", i + 1);
    return;
  }
  int joining = node->join.state.phase == ISERE_JOIN_JOINING;
  SAY("%u %s, term %llu", i + 1, joining ? "joins" : "founds", (unsigned long long)node->join.state.term);
  *(joining ? &n_joined : &n_founded) += 1;
  if (!joining) {
    founding_members++;
    node->lost = 0;
  }
  if (now < FAULTS_MS && rnd(10) == 0) {
    stop_node(i);  // before it did anything about it
  } else {
    start_raft(node);
  }
}

static void on_message(message_t *m)
{
  node_t *node = &nodes[m->to];
  if (!node->up || cut[m->from][m->to]) {
    free_message(m);
    return;
  }
  if (m->is_hello) {
    int answer = isere_join_heard(&node->join, m->from, &m->hello, sizeof(m->hello));
    CHECK(answer >= 0);
    if (answer) {
      send_hello(m->to, m->from);
    }
    if (!node->started) {
      decide(m->to);
    }
    free(m);
    return;
  }
  if (!node->started || memcmp(m->founders, node->join.state.founders, sizeof(m->founders)) != 0 ||
      (node->join.state.phase != ISERE_JOIN_MEMBER && is_vote(m->raft.type))) {
    free_message(m);
    return;
  }
  char address[4] = { (char)('1' + m->from) };
  m->raft.server_address = address;
  node->recv(&node->io, &m->raft);  // which owns the entries from here
  free(m);
}

static void on_applied(struct raft_apply *req, int status)
{
  free(req);
}

static void propose(node_t *node)
{
  static uint64_t next;
  uint64_t value = ++next;
  struct raft_buffer buf = copy(&(struct raft_buffer){ .base = &value, .len = sizeof(value) });
  struct raft_apply *req = calloc(1, sizeof(*req));
  if (raft_apply(&node->raft, req, &buf, 1, on_applied) != 0) {
    raft_free(buf.base);
    free(req);
  }
}

static void step(void)
{
  now += STEP_MS;
  while (messages != NULL && messages->due <= now) {
    message_t *m = messages;
    messages = m->next;
    on_message(m);
  }
  for (unsigned i = 0; i < n_nodes; i++) {
    node_t *node = &nodes[i];
    if (!node->up) {
      continue;
    }
    if (!node->started) {
      if (now >= node->next_hello) {
        node->next_hello = now + HELLO_MS;
        for (unsigned to = 0; to < n_nodes; to++) {
          if (to != i) {
            send_hello(i, to);
          }
        }
      }
      continue;
    }
    if (rnd(4) != 0) {
      deliver_done(node);
    }
    if (now >= node->next_tick && node->join.state.phase == ISERE_JOIN_MEMBER) {
      node->next_tick = now + HEARTBEAT_MS;
      node->tick(&node->io);
    }
    CHECK(raft_state(&node->raft) != RAFT_UNAVAILABLE);
    raft_index last = node->raft.last_applied;
    if (isere_join_caught_up(&node->join, last > 0 ? logTermOf(node->raft.log, last) : 0)) {
      SAY("%u votes again", i + 1);
      n_promoted++;
      node->disk.state = node->join.state;
      node->lost = 0;
    }
    if (raft_state(&node->raft) == RAFT_LEADER) {
      raft_term term = node->raft.current_term;
      CHECK(term < MAX_TERMS);
      CHECK(node->join.state.phase == ISERE_JOIN_MEMBER);
      CHECK(leaders[term] == 0 || leaders[term] == node->disk.state.storage);
      if (leaders[term] == 0) {
        SAY("%u leads term %llu", i + 1, (unsigned long long)term);
      }
      leaders[term] = node->disk.state.storage;
      if (rnd(10) == 0) {
        propose(node);
      }
    }
  }
}

static void fault(int any)
{
  unsigned i = rnd(n_nodes);
  switch (rnd(6)) {
    case 0:
      if (nodes[i].up) {
        SAY("%u stops", i + 1);
        stop_node(i);
      }
      break;
    case 1:
      // The liveness run permits storage loss after all nodes have taken part. The safety
      // run also erases disks during initial formation and beyond quorum.
      if (any || nodes[i].lost || (founding_members == n_nodes && 2 * (storages_lost() + 1) < n_nodes)) {
        lose_storage(i);
      }
      break;
    case 2:
    case 3:
      if (!nodes[i].up) {
        SAY("%u starts", i + 1);
        start_node(i);
      }
      break;
    case 4: {
      unsigned to = rnd(n_nodes);
      cut[i][to] = 1;
      if (rnd(2)) {
        cut[to][i] = 1;
      }
      break;
    }
    case 5:
      memset(cut, 0, sizeof(cut));
      break;
  }
}

static int settled(void)
{
  int leading = 0;
  for (unsigned i = 0; i < n_nodes; i++) {
    if (!nodes[i].started || nodes[i].join.state.phase != ISERE_JOIN_MEMBER) {
      return 0;
    }
    leading += raft_state(&nodes[i].raft) == RAFT_LEADER;
  }
  return leading == 1;
}

static void run(int any)
{
  n_nodes = any ? 2 + rnd(4) : (unsigned[]){ 2, 3, 3, 3, 4, 5, 5 }[rnd(7)];
  loss = (unsigned[]){ 0, 2, 20 }[rnd(3)];
  slow = (unsigned[]){ 0, 2, 10 }[rnd(3)];
  unsigned pace = 200 + rnd(3000);   // ms between faults, on average
  now = 0;
  founding_members = 0;
  n_applied = 0;
  memset(cut, 0, sizeof(cut));
  memset(last_due, 0, sizeof(last_due));
  memset(leaders, 0, sizeof(leaders));
  memset(nodes, 0, sizeof(nodes));
  for (unsigned i = 0; i < n_nodes; i++) {
    nodes[i].disk.first = 1;
    if (rnd(3) != 0) {
      start_node(i);
    }
  }
  while (now < FAULTS_MS) {
    step();
    if (rnd(pace / STEP_MS) == 0) {
      fault(any);
    }
  }

  SAY("no more faults");
  loss = slow = 0;
  memset(cut, 0, sizeof(cut));
  for (unsigned i = 0; i < n_nodes; i++) {
    if (!nodes[i].up) {
      start_node(i);
    }
  }
  uint64_t end = now + SETTLE_MS;
  while (now < end && !settled()) {
    step();
  }
  if (!any) {
    if (!settled()) {
      for (unsigned i = 0; i < n_nodes; i++) {
        node_t *node = &nodes[i];
        fprintf(stderr, "node %u: phase %u, raft state %d, term %llu, stored %llu, committed %llu, applied %llu\n",
          i + 1, node->join.state.phase, raft_state(&node->raft),
          (unsigned long long)node->raft.current_term, (unsigned long long)node->raft.last_stored,
          (unsigned long long)node->raft.commit_index, (unsigned long long)node->raft.last_applied);
      }
    }
    CHECK(settled());
    uint64_t target = n_applied + 3;
    int all = 0;
    while (now < end && !all) {
      step();
      all = 1;
      for (unsigned i = 0; i < n_nodes; i++) {
        all &= nodes[i].applied >= target;
      }
    }
    CHECK(all);
  }

  for (unsigned i = 0; i < n_nodes; i++) {
    if (nodes[i].up) {
      stop_node(i);
    }
    disk_wipe(&nodes[i].disk);
  }
  while (messages != NULL) {
    message_t *m = messages;
    messages = m->next;
    free_message(m);
  }
}

static void test_formation(void)
{
  isere_join_t join;
  const isere_join_state_t initial = { .phase = ISERE_JOIN_BLANK, .storage = 11 };
  isere_join_init(&join, 3, 0, &initial, 21);
  const uint64_t founders[ISERE_JOIN_MAX] = { 11, 12, 13 };
  isere_join_hello_t hello = { .n = 3, .phase = ISERE_JOIN_BLANK, .echo = 21 };
  memcpy(hello.ids, founders, sizeof(hello.ids));
  for (unsigned i = 1; i < 3; i++) {
    hello.boot = 21 + i;
    hello.storage = founders[i];
    CHECK(isere_join_heard(&join, i, &hello, sizeof(hello)) == 0);
  }
  CHECK(isere_join_decide(&join));
  CHECK(join.state.phase == ISERE_JOIN_PREPARED);
  CHECK(!isere_join_decide(&join));

  // Restart after preparing, before any node could vote. Replies to the old boot do not count.
  isere_join_state_t prepared = join.state;
  isere_join_init(&join, 3, 0, &prepared, 31);
  hello.phase = ISERE_JOIN_PREPARED;
  CHECK(isere_join_heard(&join, 2, &hello, sizeof(hello)) == 0);
  CHECK(isere_join_n_heard(&join) == 0);
  hello.echo = 31;
  CHECK(isere_join_heard(&join, 2, &hello, sizeof(hello)) == 0);
  CHECK(!isere_join_decide(&join));

  // Peer 1 lost the storage that was in the prepared list. Its new storage cannot confirm it.
  hello.boot = 32;
  hello.storage = 42;
  hello.ids[1] = 42;
  CHECK(isere_join_heard(&join, 1, &hello, sizeof(hello)) == 0);
  CHECK(!isere_join_decide(&join));
  CHECK(memcmp(join.state.founders, founders, sizeof(founders)) == 0);

  // One surviving member proves everyone prepared before the loss.
  hello.boot = 23;
  hello.storage = 13;
  hello.ids[1] = 12;
  hello.phase = ISERE_JOIN_MEMBER;
  CHECK(isere_join_heard(&join, 2, &hello, sizeof(hello)) == 0);
  CHECK(isere_join_decide(&join));
  CHECK(join.state.phase == ISERE_JOIN_MEMBER);
}

static void test_rejoining(void)
{
  isere_join_t join;
  const isere_join_state_t initial = { .phase = ISERE_JOIN_BLANK, .storage = 41 };
  isere_join_init(&join, 3, 0, &initial, 21);
  isere_join_hello_t hello = { .n = 3, .phase = ISERE_JOIN_MEMBER, .echo = 21,
    .boot = 22, .storage = 12, .term = 7, .ids = { 11, 12, 13 } };
  CHECK(isere_join_heard(&join, 1, &hello, sizeof(hello)) == 0);
  CHECK(!isere_join_decide(&join));  // the missing node may have witnessed a higher term
  hello.boot = 23;
  hello.storage = 13;
  hello.term = 9;
  CHECK(isere_join_heard(&join, 2, &hello, sizeof(hello)) == 0);
  hello.term = 8;  // a delayed older report
  CHECK(isere_join_heard(&join, 2, &hello, sizeof(hello)) == 0);
  CHECK(isere_join_decide(&join));
  CHECK(join.state.phase == ISERE_JOIN_JOINING);
  CHECK(join.state.term == 10);
  CHECK(!isere_join_caught_up(&join, 9));
  CHECK(isere_join_caught_up(&join, 10));
  CHECK(join.state.phase == ISERE_JOIN_MEMBER);
}

int main(int argc, char **argv)
{
  unsigned first = argc > 1 ? (unsigned)atoi(argv[1]) : 1;
  unsigned rounds = argc > 2 ? (unsigned)atoi(argv[2]) : 100;
  int any = argc > 3 && strcmp(argv[3], "any") == 0;
  verbose = rounds == 1;
  test_formation();
  test_rejoining();
  for (seed = first; seed < first + rounds; seed++) {
    run(any);
  }
  printf("%u clusters: %u storages lost, %u nodes founded, %u began rejoining, %u regained votes, %u started over\n",
    rounds, n_lost, n_founded, n_joined, n_promoted, n_resets);
  return 0;
}
