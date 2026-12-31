#include "io.h"

#include <stdio.h>
#include <string.h>

#include "crypto.h"
#include "loop.h"
#include "platform.h"
#include "tcp.h"

#include "src/raft/configuration.h"
#include "src/raft/uv_encoding.h"

#define FRAME_MAGIC 0x46415249u   // "IRAF"
#define CLOCK_FRAME_MAGIC 0x43415249u // "IRAC"
#define HELLO_MAGIC 0x48415249u   // "IRAH"
#define MAC_LEN 32
#define DEFAULT_MAX_MESSAGE (1024 * 1024)
#define MAX_QUEUED 64             // messages waiting for one peer
#define HOUSEKEEPING_MS 100
#define RETRY_MS 250              // between attempts to connect
#define CONNECT_TIMEOUT_MS 2000
#define SILENCE_MS 3000           // without a confirmation, before connecting anew
#define FIRST_FRAME_MS 5000       // for an incoming connection to identify itself
#define READS_PER_EVENT 16

#define PAD8(n) (((size_t)(n) + 7) & ~(size_t)7)

// what precedes a message on the wire, little-endian like the message
typedef struct {
  uint8_t mac[MAC_LEN];  // of everything after it
  uint32_t magic;
  uint32_t len;          // of the message
  uint64_t from;
  uint64_t to;
} frame_head_t;

typedef struct frame_s {
  struct frame_s *next;
  struct raft_io_send *req;
  size_t len;
  size_t sent;
  uint8_t data[];
} frame_t;

typedef enum { PEER_DOWN = 0, PEER_CONNECTING, PEER_UP } peer_state_t;

typedef struct {
  struct io_s *io;
  isere_raft_peer_t addr;
  char address[24];       // its id: what Raft calls an address, the same on every node
  peer_state_t state;
  int fd;
  uv__io_t w;
  uint64_t since;         // when it entered this state
  uint64_t waiting;       // since when messages to it are unconfirmed, 0 if none are
  uint64_t clock_ms;
  uint64_t clock_heard;
  uint64_t confirmed;     // when it last confirmed one, 0 if it never did
  frame_t *head, *tail;
  unsigned n_queued;
  size_t queued_bytes;
} peer_t;

typedef struct {
  struct io_s *io;
  int fd;                 // -1: free
  uv__io_t w;
  uint64_t since;
  peer_t *peer;           // whose it is, after its first valid message
  frame_head_t head;
  uint8_t *message;       // allocated once the header is in
  size_t got;             // of header and message
} inbound_t;

#define MAX_INBOUND (2 * ISERE_RAFT_MAX_PEERS)

typedef enum { DONE_SEND, DONE_APPEND, DONE_TRUNCATE, DONE_PUT, DONE_GET } done_kind_t;

// a finished request whose callback is due
typedef struct done_s {
  struct done_s *next;
  done_kind_t kind;
  void *req;
  int status;
  struct raft_snapshot *snapshot;
} done_t;

typedef struct io_s {
  struct raft_io *raft;
  isere_raft_store_t *store;
  isere_raft_io_config_t config;
  peer_t peers[ISERE_RAFT_MAX_PEERS];
  inbound_t inbound[MAX_INBOUND];
  int listenfd;
  uv__io_t listen_w;
  isere_timer_t tick;
  isere_timer_t housekeeping;
  isere_timer_t completions;
  unsigned tick_ms;
  raft_io_tick_cb tick_cb;
  raft_io_recv_cb recv_cb;
  raft_io_close_cb close_cb;
  done_t *done_head, *done_tail;
  int failed;
  isere_raft_io_stats_t stats;
} io_t;

static uint64_t __now(void)
{
  return platform_now_us() / 1000;
}

// ---------------------------------------------------------------------------
// completions: Raft must not be called back while it makes a request

enum { REQ_START, REQ_DONE, REQ_FAILED, REQ_NR };

// Raft follows its requests with these state machines, which the I/O drives
static const struct sm_conf __req_states[REQ_NR] = {
  [REQ_START] = { .flags = SM_INITIAL, .allowed = BITS(REQ_DONE) | BITS(REQ_FAILED), .name = "start" },
  [REQ_DONE] = { .flags = SM_FINAL, .name = "done" },
  [REQ_FAILED] = { .flags = SM_FINAL | SM_FAILURE, .name = "failed" },
};

static bool __req_invariant(const struct sm *sm, int prev)
{
  return true;
}

static void __complete(io_t *io, done_t *done, done_kind_t kind, void *req, int status)
{
  done->next = NULL;
  done->kind = kind;
  done->req = req;
  done->status = status;
  if (io->done_tail != NULL) {
    io->done_tail->next = done;
  } else {
    io->done_head = done;
  }
  io->done_tail = done;
  if (!io->completions.active) {
    isere_timer_start(&io->completions, 0);
  }
}

static void __deliver(done_t *done)
{
  switch (done->kind) {
    case DONE_SEND: {
      struct raft_io_send *req = done->req;
      if (req->cb != NULL) {
        req->cb(req, done->status);
      }
      break;
    }
    case DONE_APPEND: {
      struct raft_io_append *req = done->req;
      sm_done(&req->sm, REQ_DONE, REQ_FAILED, done->status);
      sm_fini(&req->sm);
      req->cb(req, done->status);
      break;
    }
    case DONE_TRUNCATE: {
      struct raft_io_truncate *req = done->req;
      sm_done(&req->sm, REQ_DONE, REQ_FAILED, done->status);
      sm_fini(&req->sm);
      raft_free(req);
      break;
    }
    case DONE_PUT: {
      struct raft_io_snapshot_put *req = done->req;
      req->cb(req, done->status);
      break;
    }
    case DONE_GET: {
      struct raft_io_snapshot_get *req = done->req;
      req->cb(req, done->snapshot, done->status);
      break;
    }
  }
  raft_free(done);
}

static void __on_completions(isere_timer_t *timer)
{
  io_t *io = timer->opaque;
  // Those the callbacks add wait for the next turn, except when closing: then all go now.
  done_t *done = io->done_head;
  io->done_head = io->done_tail = NULL;
  while (done != NULL) {
    done_t *next = done->next;
    __deliver(done);
    done = next;
    if (done == NULL && io->close_cb != NULL) {
      done = io->done_head;
      io->done_head = io->done_tail = NULL;
    }
  }
  if (io->close_cb != NULL) {
    raft_io_close_cb cb = io->close_cb;
    isere_timer_stop(&io->completions);
    cb(io->raft);
  }
}

// ---------------------------------------------------------------------------
// storage

static int __store_failed(io_t *io, int rv)
{
  if (rv != 0) {
    snprintf(io->raft->errmsg, sizeof(io->raft->errmsg), "%s", isere_raft_store_error(io->store));
    if (io->failed == 0) {
      io->failed = rv;
    }
  }
  return rv;
}

static int __io_load(struct raft_io *raft, raft_term *term, raft_id *voted_for, struct raft_snapshot **snapshot,
  raft_index *start_index, struct raft_entry *entries[], size_t *n)
{
  io_t *io = raft->impl;
  return __store_failed(io, isere_raft_store_load(io->store, term, voted_for, snapshot, start_index, entries, n));
}

static int __io_bootstrap(struct raft_io *raft, const struct raft_configuration *conf)
{
  io_t *io = raft->impl;
  return __store_failed(io, isere_raft_store_bootstrap(io->store, conf));
}

static int __io_recover(struct raft_io *raft, const struct raft_configuration *conf)
{
  return RAFT_INVALID;
}

static int __io_set_term(struct raft_io *raft, raft_term term)
{
  io_t *io = raft->impl;
  return __store_failed(io, isere_raft_store_set_term(io->store, term));
}

static int __io_set_vote(struct raft_io *raft, raft_id id)
{
  io_t *io = raft->impl;
  if (io->config.join != NULL && io->config.join->state.phase != ISERE_JOIN_MEMBER) {
    return RAFT_INVALID;
  }
  return __store_failed(io, isere_raft_store_set_vote(io->store, id));
}

static int __io_append(struct raft_io *raft, struct raft_io_append *req, const struct raft_entry entries[],
  unsigned n, raft_io_append_cb cb)
{
  io_t *io = raft->impl;
  sm_init(&req->sm, __req_invariant, NULL, __req_states, "append", REQ_START);
  done_t *done = raft_calloc(1, sizeof(*done));
  if (done == NULL) {
    sm_fail(&req->sm, REQ_FAILED, RAFT_NOMEM);
    return RAFT_NOMEM;
  }
  req->cb = cb;
  int rv = __store_failed(io, isere_raft_store_append(io->store, entries, n));
  __complete(io, done, DONE_APPEND, req, rv);
  return 0;
}

static int __io_truncate(struct raft_io *raft, struct raft_io_truncate *req, raft_index index)
{
  io_t *io = raft->impl;
  sm_init(&req->sm, __req_invariant, NULL, __req_states, "truncate", REQ_START);
  done_t *done = raft_calloc(1, sizeof(*done));
  int rv = RAFT_NOMEM;
  if (done != NULL) {
    rv = __store_failed(io, isere_raft_store_truncate(io->store, index));
  }
  if (rv != 0) {
    raft_free(done);
    sm_fail(&req->sm, REQ_FAILED, rv);
    return rv;
  }
  // not now: Raft still reads the request after this returns
  __complete(io, done, DONE_TRUNCATE, req, 0);
  return 0;
}

static int __io_snapshot_put(struct raft_io *raft, unsigned trailing, struct raft_io_snapshot_put *req,
  const struct raft_snapshot *snapshot, raft_io_snapshot_put_cb cb)
{
  io_t *io = raft->impl;
  done_t *done = raft_calloc(1, sizeof(*done));
  if (done == NULL) {
    return RAFT_NOMEM;
  }
  req->cb = cb;
  int rv = __store_failed(io, isere_raft_store_snapshot_put(io->store, trailing, snapshot));
  __complete(io, done, DONE_PUT, req, rv);
  return 0;
}

static int __io_snapshot_get(struct raft_io *raft, struct raft_io_snapshot_get *req, raft_io_snapshot_get_cb cb)
{
  io_t *io = raft->impl;
  done_t *done = raft_calloc(1, sizeof(*done));
  if (done == NULL) {
    return RAFT_NOMEM;
  }
  req->cb = cb;
  int rv = __store_failed(io, isere_raft_store_snapshot_get(io->store, &done->snapshot));
  __complete(io, done, DONE_GET, req, rv);
  return 0;
}

// ---------------------------------------------------------------------------
// sending

static void __peer_down(peer_t *p);

static void __watch(uv__io_t *w, int fd, uv__io_cb cb, void *opaque, unsigned events)
{
  memset(w, 0, sizeof(*w));
  uv__queue_init(&w->watcher_queue);
  w->fd = fd;
  w->cb = cb;
  w->opaque = opaque;
  uv__io_start(isere_loop(), w, events);
}

static void __unwatch(uv__io_t *w)
{
  uv__io_stop(isere_loop(), w, UV_POLLIN | UV_POLLOUT);
  uv__platform_invalidate_fd(isere_loop(), w->fd);
  isere_tcp_close(w->fd);
  w->fd = -1;
}

static void __frame_done(peer_t *p, int status)
{
  frame_t *f = p->head;
  p->head = f->next;
  if (p->head == NULL) {
    p->tail = NULL;
  }
  p->n_queued--;
  p->queued_bytes -= f->len;
  // the frame's own memory becomes the completion
  struct raft_io_send *req = f->req;
  if (req == NULL) {
    raft_free(f);
    return;
  }
  _Static_assert(sizeof(done_t) <= sizeof(frame_t) + sizeof(frame_head_t), "a frame holds a completion");
  memset(f, 0, sizeof(done_t));
  __complete(p->io, (done_t *)f, DONE_SEND, req, status);
}

static void __peer_flush(peer_t *p)
{
  while (p->head != NULL) {
    frame_t *f = p->head;
    ssize_t n = isere_tcp_write(p->fd, (const char *)f->data + f->sent, f->len - f->sent);
    if (n == ISERE_TCP_AGAIN) {
      uv__io_start(isere_loop(), &p->w, UV_POLLOUT);
      return;
    }
    if (n < 0) {
      __peer_down(p);
      return;
    }
    f->sent += (size_t)n;
    if (f->sent == f->len) {
      if (p->waiting == 0) {
        p->waiting = __now();
      }
      p->io->stats.sent++;
      __frame_done(p, 0);
    }
  }
  uv__io_stop(isere_loop(), &p->w, UV_POLLOUT);
}

static void __peer_down(peer_t *p)
{
  if (p->state == PEER_DOWN) {
    return;
  }
  if (p->state == PEER_UP) {
    p->io->stats.connected--;
  }
  p->state = PEER_DOWN;
  p->since = __now();
  p->waiting = 0;
  __unwatch(&p->w);
  p->fd = -1;
  while (p->head != NULL) {
    p->io->stats.dropped++;
    __frame_done(p, RAFT_NOCONNECTION);
  }
}

static void __on_peer(uv_loop_t *loop, uv__io_t *w, unsigned int events)
{
  peer_t *p = w->opaque;
  if (p->state == PEER_CONNECTING) {
    if (isere_tcp_socket_last_error(p->fd) != 0) {
      __peer_down(p);
      return;
    }
    p->state = PEER_UP;
    p->since = __now();
    p->io->stats.connected++;
    uv__io_start(isere_loop(), &p->w, UV_POLLIN);
    __peer_flush(p);
    return;
  }
  if (events & (UV_POLLIN | POLLERR | POLLHUP)) {
    // a byte for each message that arrived
    char confirmed[MAX_QUEUED];
    ssize_t n = isere_tcp_recv(p->fd, confirmed, sizeof(confirmed));
    if (n > 0) {
      p->waiting = 0;
      if (memchr(confirmed, 0, (size_t)n) != NULL) {
        p->confirmed = __now();
      }
    } else if (n != ISERE_TCP_AGAIN) {
      __peer_down(p);
      return;
    }
  }
  if (events & UV_POLLOUT) {
    __peer_flush(p);
  }
}

static void __peer_connect(peer_t *p)
{
  p->since = __now();  // of this attempt, if it fails right away
  int fd = isere_tcp_socket_new();
  if (fd < 0) {
    return;
  }
  int rv = isere_tcp_connect(fd, p->addr.ip, p->addr.port);
  if (rv < 0 && rv != ISERE_TCP_AGAIN) {
    isere_tcp_close(fd);
    return;
  }
  p->fd = fd;
  p->state = PEER_CONNECTING;
  __watch(&p->w, fd, __on_peer, p, UV_POLLOUT);
}

// The message in a frame of its own. uvEncodeMessage() leaves the entries' data as separate
// buffers and doesn't pad it, though its counterpart expects each entry at a multiple of 8.
static int __sign(io_t *io, const peer_t *p, frame_t *f, uint32_t magic)
{
  frame_head_t head = { .magic = magic, .len = (uint32_t)(f->len - sizeof(frame_head_t)),
    .from = io->config.id, .to = p->addr.id };
  memcpy(f->data, &head, sizeof(head));
  return isere_crypto_hmac(256, io->config.key, io->config.key_len, f->data + MAC_LEN,
    f->len - MAC_LEN, f->data) == MAC_LEN;
}

static int __is_vote(unsigned short type)
{
  return type == RAFT_IO_REQUEST_VOTE || type == RAFT_IO_REQUEST_VOTE_RESULT || type == RAFT_IO_TIMEOUT_NOW;
}

static int __encode(io_t *io, const peer_t *p, const struct raft_message *message, frame_t **frame)
{
  struct raft_message m = *message;
  const isere_join_t *join = io->config.join;
  size_t prefix = join == NULL ? 0 : sizeof(join->state.founders) + sizeof(uint64_t);
  m.server_id = 0;
  if (join != NULL && m.type == RAFT_IO_REQUEST_VOTE_RESULT &&
      m.request_vote_result.pre_vote && !m.request_vote_result.vote_granted) {
    const struct raft *r = io->raft->data;
    if (r->current_term > m.request_vote_result.term) {
      m.request_vote_result.term = r->current_term;
    }
  }
  if (m.type == RAFT_IO_APPEND_ENTRIES) {
    // as many entries as fit; Raft sends the rest when these are acknowledged
    struct raft_append_entries *a = &m.append_entries;
    size_t len = prefix + 16 + 6 * 8;  // what comes before the entries
    unsigned n = 0;
    while (n < a->n_entries && len + 16 + PAD8(a->entries[n].buf.len) <= io->config.max_message) {
      len += 16 + PAD8(a->entries[n].buf.len);
      n++;
    }
    if (n == 0 && a->n_entries > 0) {
      return RAFT_TOOBIG;
    }
    a->n_entries = n;
  }

  uv_buf_t *bufs;
  unsigned n_bufs;
  int rv = uvEncodeMessage(&m, &bufs, &n_bufs);
  if (rv != 0) {
    return rv;
  }
  size_t len = prefix;
  for (unsigned i = 0; i < n_bufs; i++) {
    len += PAD8(bufs[i].len);
  }
  frame_t *f = NULL;
  if (len > io->config.max_message) {
    rv = RAFT_TOOBIG;
    goto done;
  }
  f = raft_calloc(1, sizeof(*f) + sizeof(frame_head_t) + len);
  if (f == NULL) {
    rv = RAFT_NOMEM;
    goto done;
  }
  f->len = sizeof(frame_head_t) + len;
  uint8_t *at = f->data + sizeof(frame_head_t);
  if (join != NULL) {
    uint64_t clock = io->config.wall_ms();
    memcpy(at, join->state.founders, sizeof(join->state.founders));
    memcpy(at + sizeof(join->state.founders), &clock, sizeof(clock));
    at += prefix;
  }
  for (unsigned i = 0; i < n_bufs; i++) {
    if (bufs[i].len > 0) {
      memcpy(at, bufs[i].base, bufs[i].len);
    }
    at += PAD8(bufs[i].len);
  }
  if (!__sign(io, p, f, join == NULL ? FRAME_MAGIC : CLOCK_FRAME_MAGIC)) {
    raft_free(f);
    f = NULL;
    rv = RAFT_ERROR;
  }

done:
  raft_free(bufs[0].base);
  raft_free(bufs);
  *frame = f;
  return rv;
}

static void __queue(peer_t *p, frame_t *f)
{
  if (p->tail != NULL) {
    p->tail->next = f;
  } else {
    p->head = f;
  }
  p->tail = f;
  p->n_queued++;
  p->queued_bytes += f->len;
  if (p->head == f) {
    __peer_flush(p);
  }
}

static int __can_send(const io_t *io, const peer_t *p)
{
  return p != NULL && p->state == PEER_UP && io->failed == 0 && io->close_cb == NULL &&
    p->n_queued < MAX_QUEUED && p->queued_bytes <= 2 * io->config.max_message;
}

static void __hello(io_t *io, peer_t *p)
{
  if (!__can_send(io, p)) {
    return;
  }
  isere_join_hello_t hello;
  isere_join_hello(io->config.join, (unsigned)p->addr.id - 1, isere_raft_store_term(io->store), &hello);
  size_t len = sizeof(frame_head_t) + sizeof(hello);
  frame_t *f = raft_calloc(1, sizeof(*f) + len);
  if (f != NULL) {
    f->len = len;
    memcpy(f->data + sizeof(frame_head_t), &hello, sizeof(hello));
    if (__sign(io, p, f, HELLO_MAGIC)) {
      __queue(p, f);
    } else {
      raft_free(f);
    }
  }
}

static int __io_send(struct raft_io *raft, struct raft_io_send *req, const struct raft_message *message, raft_io_send_cb cb)
{
  io_t *io = raft->impl;
  req->cb = cb;

  peer_t *p = NULL;
  for (unsigned i = 0; i < io->config.n_peers; i++) {
    if (io->peers[i].addr.id == message->server_id) {
      p = &io->peers[i];
    }
  }

  int rv = RAFT_NOCONNECTION;
  frame_t *f = NULL;
  if (__can_send(io, p) && (io->config.join == NULL || io->config.join->state.phase == ISERE_JOIN_MEMBER ||
      !__is_vote(message->type))) {
    rv = __encode(io, p, message, &f);
  }
  if (rv != 0) {
    done_t *done = raft_calloc(1, sizeof(*done));
    if (done == NULL) {
      return RAFT_NOMEM;
    }
    io->stats.dropped++;
    __complete(io, done, DONE_SEND, req, rv);
    return 0;
  }

  f->req = req;
  __queue(p, f);
  return 0;
}

// ---------------------------------------------------------------------------
// receiving

static void __inbound_close(inbound_t *c)
{
  __unwatch(&c->w);
  raft_free(c->message);
  c->message = NULL;
  c->fd = -1;
  c->peer = NULL;
}

// Raft trusts what a message says about itself, so whether that is possible is checked
// here, before the decoder allocates for it. Returns the length of the message's header.
static size_t __check_message(const uint8_t *msg, size_t len, uint16_t *type)
{
  uint64_t v[2];
  if (len < sizeof(v)) {
    return 0;
  }
  memcpy(v, msg, sizeof(v));
  uint64_t head = v[1];
  if (v[0] == 0 || v[0] > RAFT_IO_TIMEOUT_NOW || head == 0 || head > len - sizeof(v)) {
    return 0;
  }
  *type = (uint16_t)v[0];
  if (*type == RAFT_IO_APPEND_ENTRIES) {
    uint64_t n;
    if (head < 5 * 8) {
      return 0;
    }
    memcpy(&n, msg + sizeof(v) + 4 * 8, sizeof(n));
    if (n > (head - 5 * 8) / 16) {  // the encoder leaves 8 bytes unused
      return 0;
    }
  }
  return (size_t)head;
}

// decodes the message and hands it to Raft; 0 if it is malformed
static int __receive(io_t *io, peer_t *p, const uint8_t *msg, size_t len)
{
  uint16_t type;
  size_t head = __check_message(msg, len, &type);
  if (head == 0) {
    return 0;
  }
  if (io->config.join != NULL && io->config.join->state.phase != ISERE_JOIN_MEMBER && __is_vote(type)) {
    return 1;
  }
  uv_buf_t header = { .base = (char *)msg + 16, .len = head };
  struct raft_message m;
  size_t payload_len;
  if (uvDecodeMessage(type, &header, &m, &payload_len) != 0) {
    return 0;
  }

  size_t at = 16 + PAD8(head);
  size_t left = len > at ? len - at : 0;
  uint8_t *payload = NULL;
  int ok = 1;
  if (type == RAFT_IO_APPEND_ENTRIES) {
    size_t want = 0;
    for (unsigned i = 0; i < m.append_entries.n_entries; i++) {
      want += PAD8(m.append_entries.entries[i].buf.len);
    }
    ok = want == left;
  } else if (type == RAFT_IO_INSTALL_SNAPSHOT) {
    ok = payload_len <= left && PAD8(payload_len) == left;
  } else {
    ok = left == 0;
  }
  if (ok && (type == RAFT_IO_INSTALL_SNAPSHOT || (type == RAFT_IO_APPEND_ENTRIES && m.append_entries.n_entries > 0))) {
    // Raft frees this together with the entries or the snapshot
    payload = raft_malloc(left > 0 ? left : 1);
    ok = payload != NULL;
  }
  if (!ok) {
    if (type == RAFT_IO_APPEND_ENTRIES) {
      raft_free(m.append_entries.entries);
    } else if (type == RAFT_IO_INSTALL_SNAPSHOT) {
      raft_configuration_close(&m.install_snapshot.conf);
    }
    return 0;
  }
  if (payload != NULL) {
    memcpy(payload, msg + at, left);
    if (type == RAFT_IO_APPEND_ENTRIES) {
      uvDecodeEntriesBatch(payload, 0, m.append_entries.entries, m.append_entries.n_entries);
    } else {
      m.install_snapshot.data.base = payload;
    }
  }

  m.server_id = p->addr.id;
  m.server_address = p->address;
  io->stats.received++;
  io->recv_cb(io->raft, &m);
  return 1;
}

static int __same(const uint8_t *a, const uint8_t *b, size_t len)
{
  volatile uint8_t diff = 0;
  for (size_t i = 0; i < len; i++) {
    diff |= a[i] ^ b[i];
  }
  return diff == 0;
}

// a whole frame is in; 0 closes the connection
static int __on_frame(inbound_t *c)
{
  io_t *io = c->io;
  uint8_t mac[MAC_LEN];
  // the message follows the header in memory, as on the wire
  uint8_t *signed_part = c->message + MAC_LEN;
  size_t signed_len = sizeof(frame_head_t) - MAC_LEN + c->head.len;
  if (isere_crypto_hmac(256, io->config.key, io->config.key_len, signed_part, signed_len, mac) != MAC_LEN ||
      !__same(mac, c->head.mac, MAC_LEN)) {
    return 0;
  }

  if (c->peer == NULL) {
    for (unsigned i = 0; i < io->config.n_peers; i++) {
      if (io->peers[i].addr.id == c->head.from) {
        c->peer = &io->peers[i];
      }
    }
    // it connected anew, so its earlier connection is over even if we weren't told
    for (unsigned i = 0; i < MAX_INBOUND; i++) {
      inbound_t *other = &io->inbound[i];
      if (other != c && other->fd >= 0 && other->peer == c->peer) {
        __inbound_close(other);
      }
    }
  }
  if (c->peer == NULL || c->peer->addr.id != c->head.from) {
    return 0;
  }
  const uint8_t *message = c->message + sizeof(frame_head_t);
  size_t len = c->head.len;
  isere_join_t *join = io->config.join;
  if (c->head.magic == HELLO_MAGIC) {
    int reply = isere_join_heard(join, (unsigned)c->peer->addr.id - 1, message, len);
    if (reply < 0) {
      return 0;
    }
    if (reply > 0) {
      __hello(io, c->peer);
    }
    isere_tcp_write(c->fd, "\1", 1);
    return 1;
  }
  if (join != NULL) {
    size_t prefix = sizeof(join->state.founders) + sizeof(uint64_t);
    if (io->recv_cb == NULL || len < prefix ||
        memcmp(message, join->state.founders, sizeof(join->state.founders)) != 0) {
      // The peer may need to exchange hellos on this same socket before it can take part.
      isere_tcp_write(c->fd, "\1", 1);
      return 1;
    }
    memcpy(&c->peer->clock_ms, message + sizeof(join->state.founders), sizeof(uint64_t));
    c->peer->clock_heard = __now();
    message += prefix;
    len -= prefix;
  }
  if (!__receive(io, c->peer, message, len)) {
    return 0;
  }
  // says only that this connection works; if it doesn't fit, others are on their way
  isere_tcp_write(c->fd, "", 1);
  return 1;
}

static void __on_inbound(uv_loop_t *loop, uv__io_t *w, unsigned int events)
{
  inbound_t *c = w->opaque;
  io_t *io = c->io;
  for (int i = 0; i < READS_PER_EVENT; i++) {
    int in_head = c->got < sizeof(c->head);
    char *to = in_head ? (char *)&c->head + c->got : (char *)c->message + c->got;
    size_t want = (in_head ? sizeof(c->head) : sizeof(c->head) + c->head.len) - c->got;
    ssize_t n = isere_tcp_recv(c->fd, to, want);
    if (n == ISERE_TCP_AGAIN) {
      return;
    }
    if (n <= 0) {
      __inbound_close(c);
      return;
    }
    c->got += (size_t)n;
    if ((size_t)n < want) {
      continue;
    }

    if (in_head) {
      int joining = io->config.join != NULL;
      uint32_t magic = joining ? CLOCK_FRAME_MAGIC : FRAME_MAGIC;
      if ((c->head.magic != magic && !(joining && c->head.magic == HELLO_MAGIC)) ||
          c->head.to != io->config.id || c->head.len == 0 ||
          c->head.len > io->config.max_message) {
        goto reject;
      }
      c->message = raft_malloc(sizeof(c->head) + c->head.len);
      if (c->message == NULL) {
        __inbound_close(c);
        return;
      }
      memcpy(c->message, &c->head, sizeof(c->head));
      continue;
    }

    int ok = __on_frame(c);
    if (!ok) {
      goto reject;
    }
    raft_free(c->message);
    c->message = NULL;
    c->got = 0;
  }
  return;

reject:
  io->stats.rejected++;
  __inbound_close(c);
}

static void __on_listen(uv_loop_t *loop, uv__io_t *w, unsigned int events)
{
  io_t *io = w->opaque;
  char ip[46];
  uint16_t port;
  int fd = isere_tcp_accept(io->listenfd, ip, &port);
  if (fd < 0) {
    return;
  }
  for (unsigned i = 0; i < MAX_INBOUND; i++) {
    inbound_t *c = &io->inbound[i];
    if (c->fd < 0) {
      memset(c, 0, sizeof(*c));
      c->io = io;
      c->fd = fd;
      c->since = __now();
      __watch(&c->w, fd, __on_inbound, c, UV_POLLIN);
      return;
    }
  }
  isere_tcp_close(fd);
}

// ---------------------------------------------------------------------------
// timers

static void __on_tick(isere_timer_t *timer)
{
  io_t *io = timer->opaque;
  isere_timer_start(timer, io->tick_ms);
  if (io->config.join == NULL || io->config.join->state.phase == ISERE_JOIN_MEMBER) {
    io->tick_cb(io->raft);
  }
}

static void __on_housekeeping(isere_timer_t *timer)
{
  io_t *io = timer->opaque;
  isere_timer_start(timer, HOUSEKEEPING_MS);
  uint64_t now = __now();

  for (unsigned i = 0; i < io->config.n_peers; i++) {
    peer_t *p = &io->peers[i];
    if (p->state == PEER_CONNECTING && now - p->since > CONNECT_TIMEOUT_MS) {
      __peer_down(p);
    }
    // A cut link looks like a slow one: TCP takes what we send and retries ever less often,
    // so after the link is back it could stay silent for long. A new connection doesn't.
    // Hearing from the peer proves nothing here: its messages come on another connection.
    if (p->state == PEER_UP && p->waiting != 0 && now - p->waiting > SILENCE_MS) {
      __peer_down(p);
      p->since = 0;
    }
    if (p->state == PEER_DOWN && now - p->since >= RETRY_MS) {
      __peer_connect(p);
    }
  }
  for (unsigned i = 0; i < MAX_INBOUND; i++) {
    inbound_t *c = &io->inbound[i];
    if (c->fd >= 0 && c->peer == NULL && now - c->since > FIRST_FRAME_MS) {
      __inbound_close(c);
    }
  }
}

static raft_time __io_time(struct raft_io *raft)
{
  return __now();
}

static int __io_random(struct raft_io *raft, int min, int max)
{
  uint32_t r = 0;
  if (isere_crypto_random((uint8_t *)&r, sizeof(r)) < 0) {
    r = (uint32_t)platform_now_us();  // only spreads the elections out
  }
  return max > min ? min + (int)(r % (uint32_t)(max - min)) : min;
}

// ---------------------------------------------------------------------------
// starting and closing

static int __io_init(struct raft_io *raft, raft_id id, const char *address)
{
  io_t *io = raft->impl;
  return id == io->config.id ? 0 : RAFT_BADID;
}

int isere_raft_io_listen(struct raft_io *raft)
{
  io_t *io = raft->impl;
  if (io->listenfd >= 0) {
    return 0;
  }
  int fd = isere_tcp_socket_new();
  if (fd < 0 || isere_tcp_socket_set_reuse(fd) < 0 || isere_tcp_listen(fd, io->config.port) < 0) {
    if (fd >= 0) {
      isere_tcp_close(fd);
    }
    snprintf(raft->errmsg, sizeof(raft->errmsg), "can't listen on port %d", io->config.port);
    return RAFT_IOERR;
  }
  io->listenfd = fd;
  __watch(&io->listen_w, fd, __on_listen, io, UV_POLLIN);
  isere_timer_start(&io->housekeeping, 0);
  return 0;
}

void isere_raft_io_probe(struct raft_io *raft)
{
  io_t *io = raft->impl;
  for (unsigned i = 0; i < io->config.n_peers; i++) {
    __hello(io, &io->peers[i]);
  }
}

static int __io_start(struct raft_io *raft, unsigned msecs, raft_io_tick_cb tick, raft_io_recv_cb recv)
{
  io_t *io = raft->impl;
  int rv = isere_raft_io_listen(raft);
  if (rv != 0) {
    return rv;
  }
  io->tick_ms = msecs;
  io->tick_cb = tick;
  io->recv_cb = recv;
  isere_timer_start(&io->tick, msecs);
  return 0;
}

static void __io_close(struct raft_io *raft, raft_io_close_cb cb)
{
  io_t *io = raft->impl;
  io->close_cb = cb;
  isere_timer_stop(&io->tick);
  isere_timer_stop(&io->housekeeping);
  if (io->listenfd >= 0) {
    __unwatch(&io->listen_w);
    io->listenfd = -1;
  }
  for (unsigned i = 0; i < MAX_INBOUND; i++) {
    if (io->inbound[i].fd >= 0) {
      __inbound_close(&io->inbound[i]);
    }
  }
  for (unsigned i = 0; i < io->config.n_peers; i++) {
    __peer_down(&io->peers[i]);
  }
  isere_timer_start(&io->completions, 0);
}

int isere_raft_io_init(struct raft_io *raft, const isere_raft_io_config_t *config, isere_raft_store_t *store)
{
  if (config->id == 0 || config->n_peers > ISERE_RAFT_MAX_PEERS || config->key_len > sizeof(config->key) ||
      config->key_len < ISERE_RAFT_KEY_MIN) {
    return RAFT_INVALID;
  }
  io_t *io = raft_calloc(1, sizeof(*io));
  if (io == NULL) {
    return RAFT_NOMEM;
  }
  io->raft = raft;
  io->store = store;
  io->config = *config;
  if (io->config.max_message == 0) {
    io->config.max_message = DEFAULT_MAX_MESSAGE;
  }
  io->listenfd = -1;
  for (unsigned i = 0; i < config->n_peers; i++) {
    peer_t *p = &io->peers[i];
    p->io = io;
    p->fd = -1;
    p->addr = config->peers[i];
    snprintf(p->address, sizeof(p->address), "%lu", (unsigned long)p->addr.id);
  }
  for (unsigned i = 0; i < MAX_INBOUND; i++) {
    io->inbound[i].fd = -1;
  }
  isere_timer_init(&io->tick, __on_tick, io);
  isere_timer_init(&io->housekeeping, __on_housekeeping, io);
  isere_timer_init(&io->completions, __on_completions, io);

  memset(raft, 0, sizeof(*raft));
  raft->version = 1;
  raft->impl = io;
  raft->init = __io_init;
  raft->close = __io_close;
  raft->load = __io_load;
  raft->start = __io_start;
  raft->bootstrap = __io_bootstrap;
  raft->recover = __io_recover;
  raft->set_term = __io_set_term;
  raft->set_vote = __io_set_vote;
  raft->send = __io_send;
  raft->append = __io_append;
  raft->truncate = __io_truncate;
  raft->snapshot_put = __io_snapshot_put;
  raft->snapshot_get = __io_snapshot_get;
  raft->time = __io_time;
  raft->random = __io_random;
  return 0;
}

void isere_raft_io_deinit(struct raft_io *raft)
{
  raft_free(raft->impl);
  raft->impl = NULL;
}

int isere_raft_io_failed(const struct raft_io *raft)
{
  return ((const io_t *)raft->impl)->failed;
}

void isere_raft_io_stats(const struct raft_io *raft, isere_raft_io_stats_t *stats)
{
  *stats = ((const io_t *)raft->impl)->stats;
}

unsigned isere_raft_io_in_touch(const struct raft_io *raft, unsigned within_ms)
{
  const io_t *io = raft->impl;
  uint64_t now = __now();
  unsigned n = 0;
  for (unsigned i = 0; i < io->config.n_peers; i++) {
    const peer_t *p = &io->peers[i];
    n += p->state == PEER_UP && p->confirmed != 0 && now - p->confirmed <= within_ms;
  }
  return n;
}

uint64_t isere_raft_io_clock_cutoff(const struct raft_io *raft, uint64_t now, unsigned within_ms,
  uint64_t max_skew_ms)
{
  const io_t *io = raft->impl;
  uint64_t sampled_at = __now();
  uint64_t clocks[ISERE_RAFT_MAX_PEERS + 1] = { now };
  unsigned n = 1;
  for (unsigned i = 0; i < io->config.n_peers; i++) {
    const peer_t *p = &io->peers[i];
    uint64_t skew = p->clock_ms > now ? p->clock_ms - now : now - p->clock_ms;
    if (p->state != PEER_UP || p->clock_heard == 0 ||
        sampled_at - p->clock_heard > within_ms || skew > max_skew_ms) {
      continue;
    }
    unsigned at = n++;
    while (at != 0 && clocks[at - 1] < p->clock_ms) {
      clocks[at] = clocks[at - 1];
      at--;
    }
    clocks[at] = p->clock_ms;
  }
  unsigned quorum_index = (io->config.n_peers + 1) / 2;
  if (n <= quorum_index) {
    return 0;
  }
  return clocks[quorum_index] < now ? clocks[quorum_index] : now;
}
