#include "node.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "loop.h"
#include "mem.h"
#include "../../src/raft/io.h"

#define TAG "raft-test"
#define MAX_PROPOSALS 65536

static struct {
  isere_logger_t *logger;
  isere_raft_store_t *store;
  struct raft_io io;
  struct raft_fsm fsm;
  struct raft raft;
  isere_timer_t watch;
  int started;    // raft_close() is due
  int closing;
  int closed;

  // the state machine: each string with its length before it, as in a snapshot
  char *log;
  size_t len, cap;
  uint64_t count;
  uint64_t restored;             // snapshots loaded, from disk or from the leader

  uint32_t proposals;
  int results[MAX_PROPOSALS];    // -1 while pending
} __n;

// ---------------------------------------------------------------------------
// the state machine

static int __apply(struct raft_fsm *fsm, const struct raft_buffer *buf)
{
  uint32_t len = (uint32_t)buf->len;
  size_t need = __n.len + sizeof(len) + len;
  if (need > __n.cap) {
    size_t cap = need * 2;
    char *log = realloc(__n.log, cap);
    if (log == NULL) {
      return RAFT_NOMEM;
    }
    __n.log = log;
    __n.cap = cap;
  }
  memcpy(__n.log + __n.len, &len, sizeof(len));
  memcpy(__n.log + __n.len + sizeof(len), buf->base, len);
  __n.len = need;
  __n.count++;
  return 0;
}

static int __snapshot(struct raft_fsm *fsm, struct raft_buffer *bufs[], unsigned *n_bufs)
{
  *bufs = raft_malloc(sizeof(**bufs));
  char *data = raft_malloc(__n.len > 0 ? __n.len : 1);
  if (*bufs == NULL || data == NULL) {
    raft_free(*bufs);
    raft_free(data);
    return RAFT_NOMEM;
  }
  memcpy(data, __n.log, __n.len);
  (*bufs)[0] = (struct raft_buffer){ .base = data, .len = __n.len };
  *n_bufs = 1;
  return 0;
}

static int __restore(struct raft_fsm *fsm, struct raft_buffer *buf)
{
  __n.len = 0;
  __n.count = 0;
  __n.restored++;
  const char *at = buf->base;
  const char *end = at + buf->len;
  while (at < end) {
    uint32_t len;
    memcpy(&len, at, sizeof(len));
    struct raft_buffer entry = { .base = (void *)(at + sizeof(len)), .len = len };
    int rv = __apply(fsm, &entry);
    if (rv != 0) {
      return rv;
    }
    at += sizeof(len) + len;
  }
  raft_free(buf->base);
  return 0;
}

// ---------------------------------------------------------------------------
// starting: all from the environment

static const char *__env(const char *name, const char *fallback)
{
  const char *v = getenv(name);
  return v != NULL && v[0] != '\0' ? v : fallback;
}

static void __on_closed(struct raft *raft)
{
  __n.closed = 1;
}

static void __close(void)
{
  if (__n.started && !__n.closing) {
    __n.closing = 1;
    raft_close(&__n.raft, __on_closed);
  }
}

static void __on_watch(isere_timer_t *timer)
{
  if (isere_raft_io_failed(&__n.io) != 0 && !__n.closing) {
    __n.logger->error(TAG, "storage failed, leaving the cluster: %s", __n.io.errmsg);
    __close();
    return;
  }
  isere_timer_start(timer, 50);
}

int raft_test_node_start(isere_logger_t *logger)
{
  __n.logger = logger;

  static isere_raft_io_config_t config;
  struct raft_configuration conf;
  raft_configuration_init(&conf);
  int rv = 0;
  config.id = strtoull(__env("ISERE_RAFT_ID", "0"), NULL, 10);
  config.port = (uint16_t)atoi(__env("ISERE_RAFT_PORT", "0"));
  config.max_message = (size_t)atol(__env("ISERE_RAFT_MAX_MESSAGE", "0"));
  const char *key = __env("ISERE_RAFT_KEY", "");
  config.key_len = strlen(key);
  if (config.key_len <= sizeof(config.key)) {
    memcpy(config.key, key, config.key_len);
  }
  // the other nodes: <id>=<ip>:<port>,...
  char own[24];
  snprintf(own, sizeof(own), "%llu", (unsigned long long)config.id);
  rv = raft_configuration_add(&conf, config.id, own, RAFT_VOTER);
  const char *at = __env("ISERE_RAFT_PEERS", "");
  while (rv == 0 && *at != '\0' && config.n_peers < ISERE_RAFT_MAX_PEERS) {
    isere_raft_peer_t *p = &config.peers[config.n_peers];
    int used = 0;
    unsigned port;
    unsigned long long id;
    if (sscanf(at, "%llu=%15[0-9.]:%u%n", &id, p->ip, &port, &used) != 3) {
      rv = RAFT_INVALID;
      break;
    }
    p->id = id;
    p->port = (uint16_t)port;
    config.n_peers++;
    at += used;
    at += *at == ',';
  }
  // every node must start from the same configuration, so in the order of their ids
  raft_configuration_close(&conf);
  raft_configuration_init(&conf);
  for (raft_id id = 1; rv == 0 && id <= ISERE_RAFT_MAX_PEERS + 1; id++) {
    int member = id == config.id;
    for (unsigned i = 0; i < config.n_peers; i++) {
      member |= config.peers[i].id == id;
    }
    if (member) {
      snprintf(own, sizeof(own), "%llu", (unsigned long long)id);
      rv = raft_configuration_add(&conf, id, own, RAFT_VOTER);
    }
  }
  if (rv != 0) {
    logger->error(TAG, "bad configuration");
    goto done;
  }

  isere_raft_fs_t fs;
  const char *dir = __env("ISERE_RAFT_DIR", "raft");
  if ((rv = isere_raft_fs_posix(&fs, dir)) != 0) {
    logger->error(TAG, "can't use %s: %s", dir, raft_strerror(rv));
    goto done;
  }
  if ((rv = isere_raft_store_open(&__n.store, &fs, config.id)) != 0) {
    logger->error(TAG, "can't open the storage: %s", isere_raft_store_error(__n.store));
    goto done;
  }
  // A node that lost its storage may have voted, so an empty one isn't taken for a new one.
  if (isere_raft_store_is_empty(__n.store) && atoi(__env("ISERE_RAFT_BOOTSTRAP", "0")) != 1) {
    logger->error(TAG, "the storage is empty, and ISERE_RAFT_BOOTSTRAP=1 isn't set");
    rv = RAFT_INVALID;
    goto done;
  }

  __n.fsm = (struct raft_fsm){ .version = 1, .apply = __apply, .snapshot = __snapshot, .restore = __restore };
  if ((rv = isere_raft_io_init(&__n.io, &config, __n.store)) != 0) {
    logger->error(TAG, "bad configuration: %s", raft_strerror(rv));
    goto done;
  }
  snprintf(own, sizeof(own), "%llu", (unsigned long long)config.id);
  if ((rv = raft_init(&__n.raft, &__n.io, &__n.fsm, config.id, own)) != 0) {
    logger->error(TAG, "can't start: %s", raft_strerror(rv));
    goto done;
  }
  __n.started = 1;
  unsigned election = (unsigned)atoi(__env("ISERE_RAFT_ELECTION_MS", "1000"));
  raft_set_election_timeout(&__n.raft, election);
  raft_set_heartbeat_timeout(&__n.raft, election / 10);
  raft_set_pre_vote(&__n.raft, true);
  unsigned snapshot = (unsigned)atoi(__env("ISERE_RAFT_SNAPSHOT", "0"));
  if (snapshot > 0) {
    raft_set_snapshot_threshold(&__n.raft, snapshot);
    raft_set_snapshot_trailing(&__n.raft, snapshot / 2);
  }

  if (isere_raft_store_is_empty(__n.store)) {
    rv = raft_bootstrap(&__n.raft, &conf);
  }
  if (rv != 0 || (rv = raft_start(&__n.raft)) != 0) {
    logger->error(TAG, "can't start: %s", __n.io.errmsg[0] != '\0' ? __n.io.errmsg : raft_strerror(rv));
    goto done;
  }
  isere_timer_init(&__n.watch, __on_watch, NULL);
  isere_timer_start(&__n.watch, 50);
  logger->info(TAG, "node %llu of %u, term %llu, %llu entries", (unsigned long long)config.id, conf.n,
    (unsigned long long)__n.raft.current_term, (unsigned long long)raft_last_index(&__n.raft));

done:
  raft_configuration_close(&conf);
  return rv;
}

void raft_test_node_stop(void)
{
  isere_timer_stop(&__n.watch);
  __close();
  while (__n.started && !__n.closed) {
    isere_loop_run_once(10);
  }
  if (__n.io.impl != NULL) {
    isere_raft_io_deinit(&__n.io);
  }
  isere_raft_store_close(__n.store);
  __n.store = NULL;
  free(__n.log);
  __n.log = NULL;
}

// ---------------------------------------------------------------------------
// HTTP

static void __json(isere_request_t *req, int status, const char *body, int len)
{
  isere_response_simple(req, status, "application/json", body, (size_t)len);
}

static void __on_applied(struct raft_apply *apply, int status)
{
  __n.results[(uintptr_t)apply->data] = status;
  raft_free(apply);
}

static void __propose(isere_request_t *req, const char *text, size_t len)
{
  char body[128];
  if (__n.closing || raft_state(&__n.raft) != RAFT_LEADER) {
    raft_id leader = 0;
    const char *address = NULL;
    if (!__n.closing) {
      raft_leader(&__n.raft, &leader, &address);
    }
    __json(req, 409, body, snprintf(body, sizeof(body), "{\"leader\":%llu}\n", (unsigned long long)leader));
    return;
  }
  int rv = __n.proposals < MAX_PROPOSALS ? 0 : RAFT_TOOMANY;
  uint32_t id = __n.proposals;
  if (rv == 0) {
    __n.proposals++;
    __n.results[id] = -1;
    struct raft_buffer buf = { .base = raft_malloc(len), .len = len };
    struct raft_apply *apply = raft_calloc(1, sizeof(*apply));
    memcpy(buf.base, text, len);
    apply->data = (void *)(uintptr_t)id;
    rv = raft_apply(&__n.raft, apply, &buf, 1, __on_applied);
    if (rv != 0) {
      raft_free(buf.base);
      raft_free(apply);
    }
  }
  if (rv != 0) {
    __json(req, 503, body, snprintf(body, sizeof(body), "{\"error\":\"%s\"}\n", raft_strerror(rv)));
    return;
  }
  __json(req, 202, body, snprintf(body, sizeof(body), "{\"id\":%u}\n", id));
}

static void __log(isere_request_t *req)
{
  // one byte for each entry's end of line, in place of its length
  size_t size = __n.len - __n.count * sizeof(uint32_t) + __n.count;
  char *body = isere_malloc(size > 0 ? size : 1);
  size_t n = 0;
  for (size_t at = 0; at < __n.len;) {
    uint32_t len;
    memcpy(&len, __n.log + at, sizeof(len));
    memcpy(body + n, __n.log + at + sizeof(len), len);
    n += len;
    body[n++] = '\n';
    at += sizeof(len) + len;
  }
  isere_response_simple(req, 200, "text/plain", body, n);
  isere_free(body);
}

static void __status(isere_request_t *req)
{
  static const char *states[] = { "unavailable", "follower", "candidate", "leader" };
  isere_raft_io_stats_t stats;
  isere_raft_io_stats(&__n.io, &stats);
  raft_id leader = 0;
  const char *address = NULL;
  if (!__n.closing) {
    raft_leader(&__n.raft, &leader, &address);
  }
  char body[512];
  int n = snprintf(body, sizeof(body),
    "{\"id\":%llu,\"state\":\"%s\",\"term\":%llu,\"votedFor\":%llu,\"leader\":%llu,\"lastIndex\":%llu,"
    "\"applied\":%llu,\"count\":%llu,\"restored\":%llu,\"connected\":%u,\"sent\":%llu,\"dropped\":%llu,"
    "\"received\":%llu,\"rejected\":%llu,\"failed\":%d}\n",
    (unsigned long long)__n.raft.id, states[__n.closing ? 0 : raft_state(&__n.raft)],
    (unsigned long long)__n.raft.current_term, (unsigned long long)__n.raft.voted_for, (unsigned long long)leader,
    __n.closing ? 0ull : (unsigned long long)raft_last_index(&__n.raft),
    __n.closing ? 0ull : (unsigned long long)raft_last_applied(&__n.raft),
    (unsigned long long)__n.count, (unsigned long long)__n.restored, stats.connected,
    (unsigned long long)stats.sent, (unsigned long long)stats.dropped, (unsigned long long)stats.received,
    (unsigned long long)stats.rejected, isere_raft_io_failed(&__n.io));
  __json(req, 200, body, n);
}

void raft_test_node_handle(isere_request_t *req, const char *query, size_t len)
{
  static const char propose[] = "propose=";
  static const char result[] = "result=";
  if (len > sizeof(propose) - 1 && memcmp(query, propose, sizeof(propose) - 1) == 0) {
    __propose(req, query + sizeof(propose) - 1, len - (sizeof(propose) - 1));
  } else if (len > sizeof(result) - 1 && memcmp(query, result, sizeof(result) - 1) == 0) {
    char body[128];
    uint32_t id = (uint32_t)strtoul(query + sizeof(result) - 1, NULL, 10);  // ends at the space after it
    if (id >= __n.proposals) {
      __json(req, 404, body, snprintf(body, sizeof(body), "{}\n"));
      return;
    }
    int rv = __n.results[id];
    __json(req, 200, body, snprintf(body, sizeof(body), "{\"result\":\"%s\"}\n",
      rv < 0 ? "pending" : rv == 0 ? "ok" : raft_strerror(rv)));
  } else if (len == 3 && memcmp(query, "log", 3) == 0) {
    __log(req);
  } else {
    __status(req);
  }
}
