#include "join.h"

#include <string.h>

void isere_join_init(isere_join_t *j, unsigned n, unsigned self, const isere_join_state_t *state, uint64_t boot)
{
  memset(j, 0, sizeof(*j));
  j->n = n;
  j->self = self;
  j->state = *state;
  j->boot = boot;
}

static void __ids(const isere_join_t *j, uint64_t ids[ISERE_JOIN_MAX])
{
  if (j->state.phase != ISERE_JOIN_BLANK) {
    memcpy(ids, j->state.founders, sizeof(j->state.founders));
    return;
  }
  memset(ids, 0, sizeof(j->state.founders));
  for (unsigned i = 0; i < j->n; i++) {
    ids[i] = i == j->self ? j->state.storage : j->heard[i].storage;
  }
}

void isere_join_hello(const isere_join_t *j, unsigned to, uint64_t term, isere_join_hello_t *hello)
{
  memset(hello, 0, sizeof(*hello));
  hello->boot = j->boot;
  hello->echo = j->boots[to];
  hello->storage = j->state.storage;
  hello->term = term;
  hello->phase = j->state.phase;
  hello->n = j->n;
  __ids(j, hello->ids);
}

int isere_join_heard(isere_join_t *j, unsigned from, const void *data, size_t len)
{
  isere_join_hello_t hello;
  if (len != sizeof(hello) || from >= j->n || from == j->self) {
    return -1;
  }
  memcpy(&hello, data, sizeof(hello));
  if (hello.n != j->n || hello.phase < ISERE_JOIN_BLANK || hello.phase > ISERE_JOIN_MEMBER || hello.boot == 0 ||
      hello.storage == 0) {
    return -1;
  }
  if ((hello.phase <= ISERE_JOIN_PREPARED && hello.ids[from] != hello.storage) ||
      (hello.phase == ISERE_JOIN_JOINING && hello.term < 2)) {
    return -1;
  }
  if (hello.phase != ISERE_JOIN_BLANK) {
    for (unsigned i = 0; i < j->n; i++) {
      if (hello.ids[i] == 0) {
        return -1;
      }
    }
  }
  j->boots[from] = hello.boot;
  if (j->heard[from].boot != hello.boot) {
    memset(&j->heard[from], 0, sizeof(j->heard[from]));
  }
  if (hello.echo == j->boot) {
    // else it may be from before this node started, which is of no use: see "asks all the others"
    if (hello.phase >= j->heard[from].phase && hello.term >= j->heard[from].term) {
      j->heard[from] = hello;
    }
  }
  return hello.phase <= ISERE_JOIN_PREPARED && j->state.phase >= ISERE_JOIN_JOINING;
}

unsigned isere_join_n_heard(const isere_join_t *j)
{
  unsigned n = 0;
  for (unsigned i = 0; i < j->n; i++) {
    n += j->heard[i].phase != 0;
  }
  return n;
}

int isere_join_decide(isere_join_t *j)
{
  if (j->state.phase == ISERE_JOIN_PREPARED) {
    unsigned prepared = 1;  // this node
    for (unsigned i = 0; i < j->n; i++) {
      const isere_join_hello_t *h = &j->heard[i];
      if (i == j->self || memcmp(h->ids, j->state.founders, sizeof(h->ids)) != 0) {
        continue;
      }
      if (h->phase >= ISERE_JOIN_JOINING) {
        prepared = j->n;
        break;
      }
      prepared += h->phase == ISERE_JOIN_PREPARED && h->storage == j->state.founders[i];
    }
    if (prepared != j->n) {
      return 0;
    }
    j->state.phase = ISERE_JOIN_MEMBER;
    return 1;
  }
  if (j->state.phase != ISERE_JOIN_BLANK) {
    return 0;
  }
  const isere_join_hello_t *founded = NULL;
  uint64_t term = 0;
  for (unsigned i = 0; i < j->n; i++) {
    const isere_join_hello_t *h = &j->heard[i];
    if (h->phase >= ISERE_JOIN_JOINING) {
      if (founded != NULL && memcmp(founded->ids, h->ids, sizeof(h->ids)) != 0) {
        return 0;
      }
      founded = h;
      term = h->term > term ? h->term : term;
    }
  }
  if (isere_join_n_heard(j) < j->n - 1) {
    return 0;
  }
  if (founded != NULL) {
    if (term == UINT64_MAX) {
      return 0;
    }
    memcpy(j->state.founders, founded->ids, sizeof(j->state.founders));
    j->state.term = (term > 1 ? term : 1) + 1;  // 1 is that of the log's first entry
    j->state.phase = ISERE_JOIN_JOINING;
    return 1;
  }

  uint64_t ids[ISERE_JOIN_MAX];
  __ids(j, ids);
  for (unsigned i = 0; i < j->n; i++) {
    if (i != j->self && (memcmp(j->heard[i].ids, ids, sizeof(ids)) != 0 ||
        j->heard[i].phase > ISERE_JOIN_PREPARED)) {
      return 0;
    }
  }
  memcpy(j->state.founders, ids, sizeof(ids));
  j->state.phase = ISERE_JOIN_PREPARED;
  return 1;
}

int isere_join_caught_up(isere_join_t *j, uint64_t applied_term)
{
  if (j->state.phase != ISERE_JOIN_JOINING || applied_term < j->state.term) {
    return 0;
  }
  j->state.phase = ISERE_JOIN_MEMBER;
  return 1;
}
