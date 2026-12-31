#include "cron_nodes.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "cron.h"
#include "crypto.h"
#include "loop.h"
#include "platform.h"
#include "storage.h"
#include "tcp.h"
#include "raft/io.h"

#include "src/raft/byte.h"
#include "src/raft/log.h"

#define TAG "nodes"

// Longer than a handler may keep the event loop from running (5 s), or a busy leader would be
// taken for a dead one.
#define ELECTION_MS 10000
// Runs at most this late when a node becomes the leader are all made up for, one by one; of
// older ones only the latest.
#define CATCH_UP_MINUTES 5
// how late they may get meanwhile, if they take long
#define CATCH_UP_LATEST 10
// a run that ended this far in the future was dated by a clock that was wrong
#define CLOCK_WRONG_MINUTES 60
// The log must be cut well before a board's storage is full of it, at 60 entries in 64 KB.
#define SNAPSHOT_ENTRIES 32
#define SNAPSHOT_TRAILING 8
#define MAX_MESSAGE 4096
#define MAX_CRONS 32       // tools/bundle_app.cmake
#define MAX_FINISHED 64    // the crons of this firmware, and of the one before it

typedef struct {
  char ip[16];
  uint32_t order;   // the address as a number, to sort by
  uint16_t port;
  char via_ip[16];  // where to reach it: for tests, something in between
  uint16_t via_port;
} node_t;

// what the nodes agree on: the scheduled minute of the last run of each cron that ended
typedef struct {
  uint64_t cron;    // __hash() of its expression
  uint32_t minute;
} finished_t;

typedef struct {
  uint64_t hash;
  uint32_t running;     // the minute whose run is going here, else 0
  uint32_t ended;       // the last one that ended here, whether or not the others know
  uint32_t committing;  // the one they are being told of, else 0
  uint32_t nothing_at;  // looked at in this minute, with nothing due
  int caught_up;        // since this node leads
} cron_t;

typedef enum { NODES_OFF = 0, NODES_WAITING, NODES_FORMING, NODES_ON, NODES_FAILED } nodes_state_t;

static struct {
  isere_logger_t *logger;
  nodes_state_t state;
  isere_timer_t timer;      // starts, then looks what is due
  node_t nodes[ISERE_NODES_MAX];   // in the order of their addresses: an ID is a place in it
  unsigned n_nodes;
  raft_id self;
  uint64_t cluster;         // the list, as a number
  int said_no_clock, said_no_address;

  isere_raft_store_t *store;
  struct raft_io io;
  struct raft_fsm fsm;
  struct raft raft;
  isere_join_t join;
  uint64_t next_probe;
  int storage_open, started, closing, closed;
  unsigned election_ms;
  raft_id leader;           // the last one logged

  finished_t finished[MAX_FINISHED];
  uint32_t n_finished;
  cron_t crons[MAX_CRONS];

  // while this node leads
  struct {
    raft_term term;         // 0: not leading
    int ready;              // it knows all that was agreed before
    uint64_t since_ms;
    uint32_t from;          // the minutes after this one are made up for one by one
    uint32_t predecessor;   // the last minute its predecessor may have started a run for
    int alone;              // whatever that had started must have ended
  } lead;
  struct raft_barrier barrier;
  int barrier_pending;
} __n;

static uint64_t __mono_ms(void)
{
  return platform_now_us() / 1000;
}

static uint32_t __minute(void)
{
  return (uint32_t)(isere_cron_now_ms() / 60000);
}

static uint64_t __hash(const char *s)
{
  uint64_t h = 0xcbf29ce484222325ull;  // FNV-1a
  for (; *s != '\0'; s++) {
    h = (h ^ (uint8_t)*s) * 0x100000001b3ull;
  }
  return h;
}

// ---------------------------------------------------------------------------
// what is agreed: entries and snapshots are both a list of finished_t to take over

#define RECORDS_VERSION 1
#define RECORDS_HEAD 4      // version, number of records, 2 unused
#define RECORD_LEN 12

static size_t __records_len(unsigned n)
{
  return RECORDS_HEAD + n * RECORD_LEN;
}

static void __records_put(uint8_t *at, const finished_t *records, unsigned n)
{
  memset(at, 0, RECORDS_HEAD);
  at[0] = RECORDS_VERSION;
  at[1] = (uint8_t)n;
  for (unsigned i = 0; i < n; i++) {
    uint8_t *r = at + __records_len(i);
    memcpy(r, &records[i].cron, 8);
    memcpy(r + 8, &records[i].minute, 4);
  }
}

static finished_t *__finished(uint64_t cron)
{
  for (uint32_t i = 0; i < __n.n_finished; i++) {
    if (__n.finished[i].cron == cron) {
      return &__n.finished[i];
    }
  }
  return NULL;
}

// The same on every node, whatever its firmware's crons: a table that is full loses the cron
// that ended longest ago.
static int __records_take(const struct raft_buffer *buf)
{
  const uint8_t *at = buf->base;
  if (buf->len < RECORDS_HEAD || at[0] != RECORDS_VERSION || buf->len < __records_len(at[1])) {
    return RAFT_MALFORMED;
  }
  for (unsigned i = 0; i < at[1]; i++) {
    finished_t r;
    memcpy(&r.cron, at + __records_len(i), 8);
    memcpy(&r.minute, at + __records_len(i) + 8, 4);
    finished_t *f = __finished(r.cron);
    if (f == NULL && __n.n_finished < MAX_FINISHED) {
      f = &__n.finished[__n.n_finished++];
    } else if (f == NULL) {
      f = &__n.finished[0];
      for (uint32_t k = 1; k < MAX_FINISHED; k++) {
        if (__n.finished[k].minute < f->minute) {
          f = &__n.finished[k];
        }
      }
    }
    *f = r;
  }
  return 0;
}

static int __fsm_apply(struct raft_fsm *fsm, const struct raft_buffer *buf)
{
  return __records_take(buf);
}

static int __fsm_snapshot(struct raft_fsm *fsm, struct raft_buffer *bufs[], unsigned *n_bufs)
{
  size_t len = __records_len(__n.n_finished);
  *bufs = raft_malloc(sizeof(**bufs));
  uint8_t *data = raft_malloc(len);
  if (*bufs == NULL || data == NULL) {
    raft_free(*bufs);
    raft_free(data);
    return RAFT_NOMEM;
  }
  __records_put(data, __n.finished, __n.n_finished);
  (*bufs)[0] = (struct raft_buffer){ .base = data, .len = len };
  *n_bufs = 1;
  return 0;
}

static int __fsm_restore(struct raft_fsm *fsm, struct raft_buffer *buf)
{
  __n.n_finished = 0;
  int rv = __records_take(buf);
  if (rv == 0) {
    raft_free(buf->base);
  }
  return rv;
}

// ---------------------------------------------------------------------------
// leading

static void __on_barrier(struct raft_barrier *req, int status)
{
  __n.barrier_pending = 0;
  if (status == 0 && !__n.closing && raft_state(&__n.raft) == RAFT_LEADER && __n.lead.term == __n.raft.current_term) {
    __n.lead.ready = 1;
  } else {
    __n.lead.term = 0;
  }
}

typedef struct {
  struct raft_apply req;
  uint32_t crons;       // a bit for each it tells of
} commit_t;

static void __on_committed(struct raft_apply *req, int status)
{
  commit_t *commit = (commit_t *)req;
  for (uint32_t i = 0; i < isere_app.num_crons; i++) {
    if (commit->crons >> i & 1) {
      __n.crons[i].committing = 0;  // if it failed, `ended` still says what to tell
    }
  }
  raft_free(commit);
}

// tells the others which runs have ended here, all those since the last look in one entry
static void __commit(uint32_t now)
{
  finished_t records[MAX_CRONS];
  unsigned n = 0;
  uint32_t which = 0;
  for (uint32_t i = 0; i < isere_app.num_crons; i++) {
    cron_t *c = &__n.crons[i];
    if (c->committing != 0) {
      continue;
    }
    const finished_t *f = __finished(c->hash);
    if (f == NULL) {
      // a cron nobody has seen before starts with the next minute
      c->ended = now;
    } else if (f->minute > now + CLOCK_WRONG_MINUTES) {
      __n.logger->warning(TAG, "\"%s\" is said to have run in the future; starting over",
        isere_app.crons[i].expression);
      c->ended = now;
    } else if (c->ended <= f->minute) {
      continue;
    }
    records[n++] = (finished_t){ .cron = c->hash, .minute = c->ended };
    which |= 1u << i;
  }
  if (n == 0) {
    return;
  }

  struct raft_buffer buf = { .base = raft_malloc(__records_len(n)), .len = __records_len(n) };
  commit_t *commit = raft_calloc(1, sizeof(*commit));
  int rv = RAFT_NOMEM;
  if (buf.base != NULL && commit != NULL) {
    __records_put(buf.base, records, n);
    commit->crons = which;
    rv = raft_apply(&__n.raft, &commit->req, &buf, 1, __on_committed);
  }
  if (rv != 0) {
    raft_free(buf.base);
    raft_free(commit);
    return;  // at the next look
  }
  for (uint32_t i = 0; i < isere_app.num_crons; i++) {
    if (which >> i & 1) {
      __n.crons[i].committing = __n.crons[i].ended;
    }
  }
}

// the minute cron i should run for now, or 0
static uint32_t __due(uint32_t i, uint32_t now)
{
  cron_t *c = &__n.crons[i];
  const finished_t *f = __finished(c->hash);
  if (f == NULL || c->running != 0 || c->nothing_at == now) {
    return 0;
  }
  uint32_t done = f->minute > c->ended ? f->minute : c->ended;
  if (done >= now) {
    c->caught_up = 1;
    c->nothing_at = now;
    return 0;
  }
  int64_t due = -1;
  if (!c->caught_up) {
    uint32_t from = done > __n.lead.from ? done : __n.lead.from;
    if (now > from + CATCH_UP_LATEST) {
      from = now - CATCH_UP_LATEST;
    }
    due = isere_cron_first(&isere_app.crons[i], from, now);
  }
  if (due < 0) {
    due = isere_cron_last(&isere_app.crons[i], done, now);
  }
  if (due < 0) {
    c->caught_up = 1;
    c->nothing_at = now;
    return 0;
  }
  return due <= __n.lead.predecessor && !__n.lead.alone ? 0 : (uint32_t)due;
}

static void __lead(void)
{
  uint64_t mono = __mono_ms();
  uint32_t now = __minute();
  if (__n.lead.term != __n.raft.current_term) {
    if (__n.barrier_pending || raft_barrier(&__n.raft, &__n.barrier, __on_barrier) != 0) {
      return;
    }
    __n.barrier_pending = 1;
    memset(&__n.lead, 0, sizeof(__n.lead));
    __n.lead.term = __n.raft.current_term;
    __n.lead.since_ms = mono;
    __n.lead.from = now > CATCH_UP_MINUTES ? now - CATCH_UP_MINUTES : 0;
    for (uint32_t i = 0; i < isere_app.num_crons; i++) {
      __n.crons[i].nothing_at = 0;
      __n.crons[i].caught_up = 0;
    }
  }
  if (!__n.lead.ready) {
    return;
  }
  __commit(now);

  // A leader that is cut off notices within two election timeouts, and the runs it started
  // by then take no longer than the limit.
  uint64_t led_ms = mono - __n.lead.since_ms;
  if (led_ms < 2 * __n.election_ms) {
    return;
  }
  if (__n.lead.predecessor == 0) {
    __n.lead.predecessor = now;
  }
  __n.lead.alone = led_ms >= 2 * __n.election_ms + isere_cron_limit_ms();
  // it may be cut off itself, and not know yet
  if ((isere_raft_io_in_touch(&__n.io, 3 * (__n.election_ms / 10)) + 1) * 2 <= __n.n_nodes) {
    return;
  }

  for (uint32_t i = 0; i < isere_app.num_crons; i++) {
    uint32_t minute = __due(i, now);
    if (minute != 0) {
      __n.crons[i].running = minute;
      if (isere_cron_try(i, (uint64_t)minute * 60000) != 0) {
        __n.crons[i].running = 0;  // at the next look
      }
    }
  }
}

void isere_cron_nodes_ended(uint32_t i, uint64_t scheduled_ms, int status)
{
  cron_t *c = &__n.crons[i];
  if (c->running == 0 || scheduled_ms != (uint64_t)c->running * 60000) {
    return;  // one that a test started
  }
  if (status != 503) {  // this device is shutting down
    c->ended = c->running;
  }
  c->running = 0;
}

// ---------------------------------------------------------------------------
// starting

static const char *__env(const char *name, const char *fallback)
{
  const char *v = getenv(name);
  return v != NULL && v[0] != '\0' ? v : fallback;
}

// "<ip>:<port>" at *at, which moves past it; -1 if it isn't there
static int __parse(const char **at, char ip[16], uint32_t *order, uint16_t *port)
{
  uint32_t address = 0;
  char *end;
  for (int i = 0; i < 4; i++) {
    unsigned long part = strtoul(*at, &end, 10);
    if (end == *at || part > 255 || *end != (i < 3 ? '.' : ':')) {
      return -1;
    }
    address = address << 8 | (uint32_t)part;
    *at = end + 1;
  }
  unsigned long number = strtoul(*at, &end, 10);
  if (end == *at || number == 0 || number > 65535) {
    return -1;
  }
  *at = end;
  snprintf(ip, 16, "%u.%u.%u.%u", (unsigned)(address >> 24), (unsigned)(address >> 16 & 255),
    (unsigned)(address >> 8 & 255), (unsigned)(address & 255));
  if (order != NULL) {
    *order = address;
  }
  *port = (uint16_t)number;
  return 0;
}

static int __before(const node_t *a, const node_t *b)
{
  return a->order != b->order ? a->order < b->order : a->port < b->port;
}

// ISERE_NODES replaces the list in the firmware, for several nodes on one computer; there
// "=<ip>:<port>" after an address says where to reach it instead, for tests.
static int __read_nodes(void)
{
  const char *at = __env("ISERE_NODES", isere_nodes);
  while (*at != '\0') {
    node_t node = { 0 };
    if (__n.n_nodes == ISERE_NODES_MAX || __parse(&at, node.ip, &node.order, &node.port) != 0) {
      return -1;
    }
    memcpy(node.via_ip, node.ip, sizeof(node.ip));
    node.via_port = node.port;
    if (*at == '=') {
      at++;
      if (__parse(&at, node.via_ip, NULL, &node.via_port) != 0) {
        return -1;
      }
    }
    if (*at == ',') {
      at++;
    } else if (*at != '\0') {
      return -1;
    }
    unsigned i = __n.n_nodes++;
    for (; i > 0 && __before(&node, &__n.nodes[i - 1]); i--) {
      __n.nodes[i] = __n.nodes[i - 1];
    }
    __n.nodes[i] = node;
  }
  return __n.n_nodes >= 2 ? 0 : -1;
}

// ISERE_NODE names this one where its address doesn't: behind NAT, or with several on one
// computer
static raft_id __find_self(void)
{
  const char *name = __env("ISERE_NODE", "");
  for (unsigned i = 0; i < __n.n_nodes; i++) {
    const node_t *node = &__n.nodes[i];
    if (name[0] != '\0') {
      char full[24];
      snprintf(full, sizeof(full), "%s:%u", node->ip, node->port);
      if (strcmp(name, full) == 0 || strcmp(name, node->ip) == 0) {
        return i + 1;
      }
    } else if (isere_tcp_is_local(node->ip)) {
      return i + 1;
    }
  }
  return 0;
}

// The list, in one order whatever order it was written in. Its number tells the stored state
// of another list; the key made from it makes nodes with another list strangers.
static int __identify(isere_raft_io_config_t *config)
{
  char list[ISERE_NODES_MAX * 24 + 16] = "isere nodes 1 ";
  size_t len = strlen(list);
  for (unsigned i = 0; i < __n.n_nodes; i++) {
    len += (size_t)snprintf(list + len, sizeof(list) - len, "%s:%u,", __n.nodes[i].ip, __n.nodes[i].port);
  }
  uint8_t out[64];
  if (isere_crypto_digest(256, (const uint8_t *)list, len, out) != 32) {
    return -1;
  }
  memcpy(&__n.cluster, out, sizeof(__n.cluster));
  if (isere_crypto_hmac(256, (const uint8_t *)isere_nodes_key, strlen(isere_nodes_key), (const uint8_t *)list, len, out) != 32) {
    return -1;
  }
  memcpy(config->key, out, 32);
  config->key_len = 32;
  return 0;
}

// whose state the storage holds
#define IDENTITY_NAME "nodes"
#define IDENTITY_MAGIC 0x4f4e5349u   // "ISNO"
#define JOIN_NAME "raft-join"

typedef struct {
  uint32_t magic;
  uint32_t version;
  uint64_t cluster;
  uint32_t crc;       // of the fields above
  uint32_t unused;
} identity_t;

static void __find_raft_file(void *arg, const char *name)
{
  if (strncmp(name, "raft-", 5) == 0) {
    snprintf(arg, ISERE_STORAGE_NAME_MAX + 1, "%s", name);
  }
}

static int __storage_failed(int rv)
{
  __n.logger->error(TAG, "can't use the storage: %s", isere_storage_strerror(rv));
  return -1;
}

// what another list of nodes left is removed: this one is a cluster of its own
static int __take_storage(void)
{
  int rv = isere_storage_open();
  if (rv == ISERE_STORAGE_INVALID) {
    __n.logger->error(TAG, "no storage: ISERE_STORAGE_DIR must name a directory for it");
    return -1;
  }
  if (rv != 0) {
    return __storage_failed(rv);
  }
  __n.storage_open = 1;

  identity_t id;
  rv = isere_storage_read(IDENTITY_NAME, 0, &id, sizeof(id));
  int known = rv == 0;
  if (known && (id.magic != IDENTITY_MAGIC || id.version != 1 || id.crc != byteCrc32(&id, offsetof(identity_t, crc), 0))) {
    __n.logger->error(TAG, "the storage is damaged");
    return -1;
  }
  if (rv != 0 && rv != ISERE_STORAGE_NOT_FOUND) {
    return __storage_failed(rv);
  }
  if (known && id.cluster == __n.cluster) {
    return 0;
  }
  for (;;) {
    char name[ISERE_STORAGE_NAME_MAX + 1] = "";
    if ((rv = isere_storage_list(__find_raft_file, name)) != 0) {
      return __storage_failed(rv);
    }
    if (name[0] == '\0') {
      break;
    }
    if (!known) {
      __n.logger->error(TAG, "the storage has files, but nothing says which nodes they are of");
      return -1;
    }
    if ((rv = isere_storage_remove(name)) != 0) {
      return __storage_failed(rv);
    }
  }
  if (known) {
    __n.logger->warning(TAG, "isere.json has other nodes than before: starting over with these");
  }
  // only once nothing of the old one is left
  if ((rv = isere_storage_sync()) != 0) {
    return __storage_failed(rv);
  }
  id = (identity_t){ .magic = IDENTITY_MAGIC, .version = 1, .cluster = __n.cluster };
  id.crc = byteCrc32(&id, offsetof(identity_t, crc), 0);
  isere_storage_part_t part = { .base = &id, .len = sizeof(id) };
  if ((rv = isere_storage_write(IDENTITY_NAME, &part, 1)) != 0 || (rv = isere_storage_sync()) != 0) {
    return __storage_failed(rv);
  }
  return 0;
}

static int __bootstrap(void)
{
  struct raft_configuration conf;
  raft_configuration_init(&conf);
  int rv = 0;
  for (unsigned i = 0; rv == 0 && i < __n.n_nodes; i++) {
    char address[12];
    snprintf(address, sizeof(address), "%u", i + 1);
    rv = raft_configuration_add(&conf, i + 1, address, RAFT_VOTER);
  }
  if (rv == 0) {
    rv = raft_bootstrap(&__n.raft, &conf);
  }
  raft_configuration_close(&conf);
  return rv;
}

static int __save_join(void)
{
  const isere_join_state_t *state = &__n.join.state;
  uint32_t crc = byteCrc32(state, sizeof(*state), 0);
  isere_storage_part_t parts[] = { { .base = state, .len = sizeof(*state) }, { .base = &crc, .len = sizeof(crc) } };
  int rv = isere_storage_write(JOIN_NAME, parts, 2);
  if (rv == 0) {
    rv = isere_storage_sync();
  }
  return rv == 0 ? 0 : __storage_failed(rv);
}

static int __random_id(uint64_t *id)
{
  if (isere_crypto_random((uint8_t *)id, sizeof(*id)) < 0 || *id == 0) {
    __n.logger->error(TAG, "can't generate a random node ID");
    return -1;
  }
  return 0;
}

static int __load_join(void)
{
  isere_join_state_t state = { 0 };
  uint64_t boot = 0;
  if (__random_id(&boot) != 0) {
    return -1;
  }
  uint32_t crc;
  int rv = isere_storage_read(JOIN_NAME, 0, &state, sizeof(state));
  if (rv == ISERE_STORAGE_NOT_FOUND) {
    if (!isere_raft_store_is_empty(__n.store) || isere_raft_store_term(__n.store) != 0) {
      __n.logger->error(TAG, "Raft storage has no founding record");
      return -1;
    }
    state.phase = ISERE_JOIN_BLANK;
    state.node = (uint32_t)__n.self;
    if (__random_id(&state.storage) != 0) {
      return -1;
    }
    isere_join_init(&__n.join, __n.n_nodes, (unsigned)__n.self - 1, &state, boot);
    return __save_join();
  }
  if (rv != 0 || isere_storage_read(JOIN_NAME, sizeof(state), &crc, sizeof(crc)) != 0 ||
      crc != byteCrc32(&state, sizeof(state), 0) || state.storage == 0 ||
      state.node != __n.self || state.phase < ISERE_JOIN_BLANK || state.phase > ISERE_JOIN_MEMBER) {
    __n.logger->error(TAG, "the founding record is damaged");
    return -1;
  }
  raft_term stored_term = isere_raft_store_term(__n.store);
  if ((state.phase < ISERE_JOIN_JOINING && (stored_term != 0 || !isere_raft_store_is_empty(__n.store))) ||
      (state.phase == ISERE_JOIN_MEMBER && state.term != 0 &&
        (stored_term < state.term || isere_raft_store_is_empty(__n.store)))) {
    __n.logger->error(TAG, "the Raft storage does not match the founding record");
    return -1;
  }
  isere_join_init(&__n.join, __n.n_nodes, (unsigned)__n.self - 1, &state, boot);
  return 0;
}

static int __start_raft(void)
{
  const isere_join_state_t *state = &__n.join.state;
  int rv = 0;
  if (state->phase == ISERE_JOIN_JOINING && isere_raft_store_term(__n.store) < state->term) {
    rv = isere_raft_store_set_term(__n.store, state->term);
  } else if (state->phase == ISERE_JOIN_MEMBER && state->term == 0 && isere_raft_store_is_empty(__n.store)) {
    rv = __bootstrap();
  }
  if (rv == 0) {
    rv = raft_start(&__n.raft);
  }
  if (rv != 0) {
    __n.logger->error(TAG, "can't start Raft: %s", __n.io.errmsg[0] != '\0' ? __n.io.errmsg : raft_strerror(rv));
    return -1;
  }
  __n.state = NODES_ON;
  return 0;
}

static int __take_part(void)
{
  // static: too large for the stack of a board's task
  static isere_raft_io_config_t config;
  memset(&config, 0, sizeof(config));
  config.id = __n.self;
  config.port = __n.nodes[__n.self - 1].port;
  config.max_message = MAX_MESSAGE;
  config.join = &__n.join;
  for (unsigned i = 0; i < __n.n_nodes; i++) {
    if (i + 1 != __n.self) {
      isere_raft_peer_t *p = &config.peers[config.n_peers++];
      p->id = i + 1;
      p->port = __n.nodes[i].via_port;
      memcpy(p->ip, __n.nodes[i].via_ip, sizeof(p->ip));
    }
  }
  if (__identify(&config) != 0 || __take_storage() != 0) {
    return -1;
  }

  int rv = isere_raft_store_open(&__n.store, config.id);
  if (rv != 0) {
    __n.logger->error(TAG, "can't use the storage: %s",
      __n.store != NULL ? isere_raft_store_error(__n.store) : raft_strerror(rv));
    return -1;
  }
  if (__load_join() != 0) {
    return -1;
  }

  __n.fsm = (struct raft_fsm){ .version = 1, .apply = __fsm_apply, .snapshot = __fsm_snapshot, .restore = __fsm_restore };
  char own[12];
  snprintf(own, sizeof(own), "%u", (unsigned)__n.self);
  rv = isere_raft_io_init(&__n.io, &config, __n.store);
  if (rv == 0) {
    rv = raft_init(&__n.raft, &__n.io, &__n.fsm, config.id, own);
  }
  if (rv != 0) {
    __n.logger->error(TAG, "can't start: %s", raft_strerror(rv));
    return -1;
  }
  __n.started = 1;
  raft_set_election_timeout(&__n.raft, __n.election_ms);
  raft_set_heartbeat_timeout(&__n.raft, __n.election_ms / 10);
  raft_set_pre_vote(&__n.raft, true);
  raft_set_snapshot_threshold(&__n.raft, SNAPSHOT_ENTRIES);
  raft_set_snapshot_trailing(&__n.raft, SNAPSHOT_TRAILING);
  if (__n.join.state.phase >= ISERE_JOIN_JOINING) {
    return __start_raft();
  }
  rv = isere_raft_io_listen(&__n.io);
  if (rv != 0) {
    __n.logger->error(TAG, "%s", __n.io.errmsg);
    return -1;
  }
  __n.state = NODES_FORMING;
  return 0;
}

// ---------------------------------------------------------------------------

static void __on_closed(struct raft *raft)
{
  __n.closed = 1;
}

static void __leave(nodes_state_t state)
{
  __n.state = state;
  if (__n.started && !__n.closing) {
    __n.closing = 1;
    raft_close(&__n.raft, __on_closed);
  }
}

static void __on_timer(isere_timer_t *timer)
{
  if (__n.state == NODES_WAITING) {
    // The others go by this node's clock while it leads, so it takes part once that is set.
    if (!platform_time_is_set()) {
      if (!__n.said_no_clock) {
        __n.logger->warning(TAG, "the clock isn't set; taking part once it is");
        __n.said_no_clock = 1;
      }
      isere_timer_start(timer, 1000);
      return;
    }
    __n.self = __find_self();
    if (__n.self == 0) {
      if (!__n.said_no_address) {
        __n.logger->error(TAG, "this device has none of the addresses in isere.json's nodes, so it runs no crons");
        __n.said_no_address = 1;
      }
      isere_timer_start(timer, 5000);
      return;
    }
    if (__take_part() != 0) {
      __n.logger->error(TAG, "this device runs no crons");
      __leave(NODES_FAILED);
      return;
    }
    __n.logger->info(TAG, "%s:%u, one of %u", __n.nodes[__n.self - 1].ip, __n.nodes[__n.self - 1].port, __n.n_nodes);
  }

  if (__n.state == NODES_FORMING) {
    if (isere_join_decide(&__n.join) &&
        (__save_join() != 0 || (__n.join.state.phase >= ISERE_JOIN_JOINING && __start_raft() != 0))) {
      __leave(NODES_FAILED);
      return;
    }
    if (__n.state == NODES_FORMING) {
      if (__mono_ms() >= __n.next_probe) {
        isere_raft_io_probe(&__n.io);
        __n.next_probe = __mono_ms() + 200;
      }
      isere_timer_start(timer, 100);
      return;
    }
  }

  if (isere_raft_io_failed(&__n.io) != 0) {
    __n.logger->error(TAG, "storage failed, so this device runs no more crons: %s", __n.io.errmsg);
    __leave(NODES_FAILED);
    return;
  }
  if (__n.join.state.phase == ISERE_JOIN_JOINING) {
    raft_index last = __n.raft.last_applied;
    if (isere_join_caught_up(&__n.join, last > 0 ? logTermOf(__n.raft.log, last) : 0)) {
      if (__save_join() != 0) {
        __leave(NODES_FAILED);
        return;
      }
      __n.logger->info(TAG, "caught up, voting again");
    }
  }
  isere_timer_start(timer, __n.election_ms / 10);

  if (raft_state(&__n.raft) == RAFT_LEADER) {
    __lead();
  } else {
    __n.lead.term = 0;
  }

  raft_id leader;
  const char *address;
  raft_leader(&__n.raft, &leader, &address);
  if (leader != __n.leader) {
    __n.leader = leader;
    if (leader == 0) {
      __n.logger->warning(TAG, "no leader");
    } else {
      __n.logger->info(TAG, "%s:%u leads%s", __n.nodes[leader - 1].ip, __n.nodes[leader - 1].port,
        leader == __n.self ? ", this device" : "");
    }
  }
}

void isere_cron_nodes_start(isere_logger_t *logger)
{
  memset(&__n, 0, sizeof(__n));
  __n.logger = logger;
  isere_timer_init(&__n.timer, __on_timer, NULL);
  if (__read_nodes() != 0) {
    logger->error(TAG, "ISERE_NODES must be 2 to %d of <ip>:<port>, with a comma between them", ISERE_NODES_MAX);
    __n.state = NODES_FAILED;
    return;
  }
  __n.election_ms = (unsigned)atoi(__env("ISERE_NODES_ELECTION_MS", "0"));
  if (__n.election_ms < 100) {
    __n.election_ms = ELECTION_MS;
  }
  for (uint32_t i = 0; i < isere_app.num_crons; i++) {
    __n.crons[i].hash = __hash(isere_app.crons[i].expression);
  }
  __n.state = NODES_WAITING;
  isere_timer_start(&__n.timer, 0);
}

void isere_cron_nodes_stop(void)
{
  isere_timer_stop(&__n.timer);
  __leave(NODES_OFF);
  while (__n.started && !__n.closed) {
    isere_loop_run_once(10);
  }
  if (__n.io.impl != NULL) {
    isere_raft_io_deinit(&__n.io);
  }
  isere_raft_store_close(__n.store);
  __n.store = NULL;
  if (__n.storage_open) {
    isere_storage_close();
    __n.storage_open = 0;
  }
}

int isere_cron_nodes_json(char *buf, size_t size)
{
  static const char *raft_states[] = { "unavailable", "follower", "candidate", "leader" };
  static const char *states[] = { "off", "waiting", "forming", "on", "failed" };
  int on = __n.state == NODES_ON;
  char self[24] = "", leader[24] = "";
  if (__n.self != 0) {
    snprintf(self, sizeof(self), "%s:%u", __n.nodes[__n.self - 1].ip, __n.nodes[__n.self - 1].port);
  }
  raft_id id = 0;
  const char *address;
  if (on) {
    raft_leader(&__n.raft, &id, &address);
  }
  if (id != 0) {
    snprintf(leader, sizeof(leader), "%s:%u", __n.nodes[id - 1].ip, __n.nodes[id - 1].port);
  }
  return snprintf(buf, size, "{\"self\":\"%s\",\"state\":\"%s\",\"leader\":\"%s\",\"term\":%lu,\"in_touch\":%u,\"of\":%u,\"voting\":%s}",
    self, on ? raft_states[raft_state(&__n.raft)] : states[__n.state], leader,
    on ? (unsigned long)__n.raft.current_term : 0ul,
    on ? isere_raft_io_in_touch(&__n.io, 3 * (__n.election_ms / 10)) + 1 : 0, __n.n_nodes,
    on && __n.join.state.phase == ISERE_JOIN_MEMBER ? "true" : "false");
}
