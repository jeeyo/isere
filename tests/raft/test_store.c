// src/raft/store.c on storage that loses power at any step. After each cut the store must open
// again with what it had confirmed, or with the change that was under way, and nothing else.
// Built twice:
//
//   raft-store         on an include/storage.h that is as bad as it may be: of everything not
//                      synced, each write and remove may have reached the disk or not, in any
//                      combination
//   raft-store-device  (DEVICE_SIM) on src/littlefs.c, on the simulated flash or card of
//                      tests/storage, as on a board
//
// Usage: raft-store [seed] [rounds]
//        raft-store-device <flash|block> <write size> <sector size> <sectors> [seed] [rounds]

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/raft/configuration.h"
#include "storage.h"
#include "store.h"

#define CHECK(cond) do { if (!(cond)) { \
  fprintf(stderr, "%s:%d: seed %u round %u: %s\n", __FILE__, __LINE__, seed, round_, #cond); abort(); } } while (0)

static unsigned seed = 1, round_;

unsigned rnd(unsigned n)
{
  static unsigned long long state;
  if (state == 0) {
    state = 0x9e3779b97f4a7c15ull * (seed + 1);
  }
  state ^= state << 13;
  state ^= state >> 7;
  state ^= state << 17;
  return (unsigned)((state >> 20) % n);
}

// ---------------------------------------------------------------------------
// the disk

static unsigned cuts, fails;

#ifdef DEVICE_SIM

#define off sim_off
#define cut_in sim_cut_in
static int fail_in;   // not simulated
static int block;
static uint32_t write_size, sector_size, sectors;

static void power_cut(void)
{
  if (off) cuts++;
  isere_storage_close();
  sim_power_on();
}

static void wipe(void)
{
  isere_storage_close();
  sim_new(block, write_size, sector_size, sectors, block ? SIM_ZERO : SIM_GARBAGE);
}

#else

#define MAX_FILES 512
typedef struct { char name[ISERE_STORAGE_NAME_MAX + 1]; char *data; size_t len; } file_t;
typedef struct { file_t files[MAX_FILES]; unsigned n; } files_t;
typedef struct { int remove; file_t file; } op_t;

static files_t durable, current;
static op_t ops[MAX_FILES];
static unsigned n_ops;
static int cut_in;    // steps until the power goes, 0 = it stays
static int fail_in;   // steps until one fails, 0 = none does
static int off;

static file_t *find(files_t *f, const char *name)
{
  for (unsigned i = 0; i < f->n; i++) {
    if (strcmp(f->files[i].name, name) == 0) return &f->files[i];
  }
  return NULL;
}

static void apply(files_t *f, const op_t *op)
{
  file_t *file = find(f, op->file.name);
  if (op->remove) {
    if (file != NULL) {
      free(file->data);
      *file = f->files[--f->n];
    }
    return;
  }
  if (file == NULL) {
    if (f->n == MAX_FILES) abort();
    file = &f->files[f->n++];
    strcpy(file->name, op->file.name);
  } else {
    free(file->data);
  }
  file->len = op->file.len;
  file->data = malloc(file->len + 1);
  memcpy(file->data, op->file.data, file->len);
}

static void forget_ops(void)
{
  for (unsigned i = 0; i < n_ops; i++) free(ops[i].file.data);
  n_ops = 0;
}

static void power_cut(void)
{
  for (unsigned i = 0; i < n_ops; i++) {
    if (rnd(2)) apply(&durable, &ops[i]);
  }
  forget_ops();
  for (unsigned i = 0; i < current.n; i++) free(current.files[i].data);
  current.n = 0;
  for (unsigned i = 0; i < durable.n; i++) {
    op_t op = { .file = durable.files[i] };
    apply(&current, &op);
  }
  off = 0;
  cut_in = fail_in = 0;
}

// what one step does: 0 goes ahead, else the error it returns
static int step(void)
{
  if (off) return ISERE_STORAGE_IO;
  if (cut_in > 0 && --cut_in == 0) { off = 1; cuts++; return 0; }  // may still reach the disk
  if (fail_in > 0 && --fail_in == 0) { fails++; return ISERE_STORAGE_IO; }
  return 0;
}

int isere_storage_open(void) { return 0; }
void isere_storage_close(void) { }

int isere_storage_write(const char *name, const isere_storage_part_t *parts, unsigned n)
{
  if (!isere_storage_name_ok(name)) return ISERE_STORAGE_INVALID;
  int rv = step();
  if (rv != 0) return rv;
  op_t op = { 0 };
  strcpy(op.file.name, name);
  for (unsigned i = 0; i < n; i++) op.file.len += parts[i].len;
  op.file.data = malloc(op.file.len + 1);
  size_t at = 0;
  for (unsigned i = 0; i < n; i++) {
    memcpy(op.file.data + at, parts[i].base, parts[i].len);
    at += parts[i].len;
  }
  if (n_ops == MAX_FILES) abort();
  ops[n_ops++] = op;
  apply(&current, &op);
  return off ? ISERE_STORAGE_IO : 0;
}

int isere_storage_remove(const char *name)
{
  int rv = step();
  if (rv != 0) return rv;
  op_t op = { .remove = 1 };
  strcpy(op.file.name, name);
  if (n_ops == MAX_FILES) abort();
  ops[n_ops++] = op;
  apply(&current, &op);
  return off ? ISERE_STORAGE_IO : 0;
}

int isere_storage_sync(void)
{
  int rv = step();
  if (rv != 0 || off) return ISERE_STORAGE_IO;  // cut during a sync: anything may have been saved
  for (unsigned i = 0; i < n_ops; i++) apply(&durable, &ops[i]);
  forget_ops();
  return 0;
}

int isere_storage_size(const char *name, size_t *len)
{
  file_t *f = find(&current, name);
  if (f == NULL) return ISERE_STORAGE_NOT_FOUND;
  *len = f->len;
  return 0;
}

int isere_storage_read(const char *name, size_t offset, void *buf, size_t len)
{
  file_t *f = find(&current, name);
  if (f == NULL) return ISERE_STORAGE_NOT_FOUND;
  if (offset > f->len || len > f->len - offset) return ISERE_STORAGE_INVALID;
  memcpy(buf, f->data + offset, len);
  return 0;
}

int isere_storage_list(void (*cb)(void *, const char *), void *arg)
{
  // in no particular order, like a directory
  for (unsigned i = current.n; i-- > 0;) cb(arg, current.files[i].name);
  return 0;
}

static void wipe(void)
{
  forget_ops();
  for (unsigned i = 0; i < durable.n; i++) free(durable.files[i].data);
  for (unsigned i = 0; i < current.n; i++) free(current.files[i].data);
  durable.n = current.n = 0;
  off = cut_in = fail_in = 0;
}

#endif

static int open_store_as(isere_raft_store_t **s, raft_id id)
{
  *s = NULL;
  isere_storage_close();
  int rv = isere_storage_open();
  return rv != 0 ? rv : isere_raft_store_open(s, id);
}

static int open_store(isere_raft_store_t **s)
{
  return open_store_as(s, 7);
}

// ---------------------------------------------------------------------------
// what the store should hold

#define MAX_LOG 4096
typedef struct { raft_term term; unsigned len; unsigned char fill; } entry_t;
typedef struct {
  raft_term term;
  raft_id vote;
  raft_index snapshot, last, kept;  // kept: the first entry that must still be there
  raft_term snapshot_term;
  unsigned char snapshot_fill;
  entry_t log[MAX_LOG];             // by index
} model_t;

static model_t before, after;
static struct raft_configuration conf;

static int matches(const model_t *m, raft_index last, raft_term term, raft_id vote,
  const struct raft_snapshot *snap, raft_index start, const struct raft_entry *entries, size_t n)
{
  if (term != m->term || vote != m->vote) return 0;
  if ((snap == NULL ? 0 : snap->index) != m->snapshot) return 0;
  if (snap != NULL && (snap->term != m->snapshot_term || snap->bufs[0].len != 40 ||
      ((unsigned char *)snap->bufs[0].base)[39] != m->snapshot_fill || snap->configuration.n != 3)) return 0;
  if (start + n - 1 != last || (last >= m->kept && start > m->kept)) return 0;
  for (size_t i = 0; i < n; i++) {
    const entry_t *e = &m->log[start + i];
    const struct raft_buffer *b = &entries[i].buf;
    if (entries[i].term != e->term || (start + i > 1 && b->len != e->len)) return 0;
    if (start + i > 1 && b->len > 0 && (((unsigned char *)b->base)[0] != e->fill ||
        ((unsigned char *)b->base)[b->len - 1] != e->fill)) return 0;
  }
  return 1;
}

// loads the store and returns whether it holds `before` or `after`; for a truncation (`cut`
// is its index) also anything in between. *m becomes what it holds.
static void check_loaded(isere_raft_store_t *s, model_t *m, raft_index cut)
{
  raft_term term;
  raft_id vote;
  struct raft_snapshot *snap;
  raft_index start;
  struct raft_entry *entries;
  size_t n;
  int rv = isere_raft_store_load(s, &term, &vote, &snap, &start, &entries, &n);
  if (rv != 0) fprintf(stderr, "load: %s\n", isere_raft_store_error(s));
  CHECK(rv == 0);

  if (matches(&after, after.last, term, vote, snap, start, entries, n)) {
    *m = after;
  } else if (matches(&before, before.last, term, vote, snap, start, entries, n)) {
    *m = before;
  } else {
    raft_index last = start + n - 1;
    CHECK(cut > 0 && last >= cut && last < before.last);
    CHECK(matches(&before, last, term, vote, snap, start, entries, n));
    *m = before;
    m->last = last;
  }
  if (snap != NULL) {
    raft_free(snap->bufs[0].base);
    raft_free(snap->bufs);
    raft_configuration_close(&snap->configuration);
    raft_free(snap);
  }
  if (n > 0) raft_free(entries[0].batch);
  raft_free(entries);
}

typedef struct { unsigned at; char name[ISERE_STORAGE_NAME_MAX + 1]; } pick_t;

static void pick(void *arg, const char *name)
{
  // each with the same chance
  pick_t *p = arg;
  if (rnd(++p->at) == 0) strcpy(p->name, name);
}

// a damaged file must be noticed, not used, and so must storage that is another node's
static void check_refused(void)
{
  isere_raft_store_t *s;
  CHECK(open_store_as(&s, 8) == RAFT_INVALID);
  isere_raft_store_close(s);

  pick_t p = { 0 };
  size_t len;
  CHECK(isere_storage_list(pick, &p) == 0 && p.at > 0);
  CHECK(isere_storage_size(p.name, &len) == 0);
  char *data = malloc(len);
  isere_storage_part_t part = { data, len };
  CHECK(isere_storage_read(p.name, 0, data, len) == 0);
  size_t at = rnd((unsigned)len);
  char bit = (char)(1 << rnd(8));
  data[at] ^= bit;
  CHECK(isere_storage_write(p.name, &part, 1) == 0);
  CHECK(open_store(&s) == RAFT_CORRUPT);
  isere_raft_store_close(s);
  data[at] ^= bit;
  CHECK(isere_storage_write(p.name, &part, 1) == 0 && isere_storage_sync() == 0);
  free(data);
}

static isere_raft_store_t *fresh(model_t *m)
{
  wipe();
  isere_raft_store_t *s;
  CHECK(open_store(&s) == 0);
  CHECK(isere_raft_store_is_empty(s));
  CHECK(isere_raft_store_bootstrap(s, &conf) == 0);
  CHECK(isere_raft_store_bootstrap(s, &conf) == RAFT_CANTBOOTSTRAP);
  memset(m, 0, sizeof(*m));
  m->term = 1;
  m->last = m->kept = 1;
  m->log[1].term = 1;
  return s;
}

// one random change to the store, with what it leads to in `after`; *cut for a truncation
static int change(isere_raft_store_t *s, raft_index *cut)
{
  model_t *m = &after;
  unsigned what = rnd(100);
  if (what < 50) {
    unsigned n = 1 + rnd(rnd(4) == 0 ? 8 : 2);
    struct raft_entry e[8] = { { 0 } };
    static unsigned char bytes[8][200];
    for (unsigned i = 0; i < n; i++) {
      entry_t *x = &m->log[++m->last];
      x->term = m->term;
      x->len = 8 * rnd(20);
      x->fill = (unsigned char)rnd(256);
      memset(bytes[i], x->fill, sizeof(bytes[i]));
      e[i].term = x->term;
      e[i].type = RAFT_COMMAND;
      e[i].buf.base = bytes[i];
      e[i].buf.len = x->len;
    }
    return isere_raft_store_append(s, e, n);
  }
  if (what < 60) {
    m->term += 1 + rnd(3);
    m->vote = 0;
    return isere_raft_store_set_term(s, m->term);
  }
  if (what < 70) {
    m->vote = 1 + rnd(3);
    return isere_raft_store_set_vote(s, m->vote);
  }
  raft_index first = m->snapshot + 1 > 2 ? m->snapshot + 1 : 2;
  if (what < 82) {
    if (m->last < first) return 0;
    *cut = first + rnd((unsigned)(m->last - first + 1));
    m->last = *cut - 1;
    if (m->kept > m->last + 1) m->kept = m->last + 1;
    return isere_raft_store_truncate(s, *cut);
  }

  if (what < 95 && m->last <= m->snapshot) return 0;  // nothing new to snapshot
  unsigned char data[2][20];
  m->snapshot_fill = (unsigned char)rnd(256);
  memset(data, m->snapshot_fill, sizeof(data));
  struct raft_buffer bufs[2] = { { data[0], 20 }, { data[1], 20 } };
  struct raft_snapshot snap = { .configuration = conf, .configuration_index = 1, .bufs = bufs, .n_bufs = 2 };
  unsigned trailing;
  if (what < 95) {
    snap.index = m->snapshot + 1 + rnd((unsigned)(m->last - m->snapshot));
    snap.term = m->log[snap.index].term;
    trailing = 1 + rnd(10);
    raft_index kept = snap.index > trailing ? snap.index - trailing + 1 : 1;
    if (kept > m->kept) m->kept = kept;
  } else {
    // from the leader, in place of a log that is behind or differs
    snap.index = m->snapshot + 1 + rnd((unsigned)(m->last - m->snapshot) + 10);
    snap.term = m->term;
    trailing = 0;
    m->last = snap.index;
    m->kept = snap.index + 1;
    m->log[snap.index].term = snap.term;
  }
  m->snapshot = snap.index;
  m->snapshot_term = snap.term;
  return isere_raft_store_snapshot_put(s, trailing, &snap);
}

#ifdef DEVICE_SIM
static void cron_capacity(void)
{
  static model_t m;
  // A full batch of 32 claims and a snapshot with both current and previous firmware's crons.
  unsigned char command[4 + 12 * 32] = { 1, 32 };
  unsigned char state[4 + 12 * 64] = { 1, 64 };
  struct raft_buffer buf = { .base = state, .len = sizeof(state) };
  struct raft_snapshot snap = { .term = 2, .configuration = conf, .configuration_index = 1,
    .bufs = &buf, .n_bufs = 1 };
  struct raft_entry entry = { .type = RAFT_COMMAND, .term = 2,
    .buf = { .base = command, .len = sizeof(command) } };
  isere_raft_store_t *s = fresh(&m);
  CHECK(isere_raft_store_set_term(s, 2) == 0);
  raft_index last = 1;
  for (unsigned cycle = 0; cycle < 20; cycle++) {
    for (unsigned i = 0; i < 8; i++) {
      command[4]++;
      CHECK(isere_raft_store_append(s, &entry, 1) == 0);
      last++;
    }
    snap.index = last;
    state[4]++;
    CHECK(isere_raft_store_snapshot_put(s, 2, &snap) == 0);
    isere_raft_store_close(s);
    power_cut();
    CHECK(open_store(&s) == 0);
    struct raft_snapshot *loaded;
    struct raft_entry *entries;
    raft_index start;
    raft_term term;
    raft_id vote;
    size_t n;
    CHECK(isere_raft_store_load(s, &term, &vote, &loaded, &start, &entries, &n) == 0);
    CHECK(term == 2 && loaded != NULL && loaded->index == last);
    CHECK(loaded->bufs[0].len == sizeof(state) && memcmp(loaded->bufs[0].base, state, sizeof(state)) == 0);
    CHECK(n == 2 && start + n - 1 == last);
    raft_free(loaded->bufs[0].base);
    raft_free(loaded->bufs);
    raft_configuration_close(&loaded->configuration);
    raft_free(loaded);
    raft_free(entries[0].batch);
    raft_free(entries);
  }
  isere_raft_store_close(s);
  isere_storage_close();
  puts("32 co-due crons: 20 snapshots and restarts on 64 KiB flash");
}
#endif

int main(int argc, char **argv)
{
#ifdef DEVICE_SIM
  if (argc < 5) return 2;
  block = strcmp(argv[1], "block") == 0;
  write_size = (uint32_t)atoi(argv[2]);
  sector_size = (uint32_t)atoi(argv[3]);
  sectors = (uint32_t)atoi(argv[4]);
  argc -= 4;
  argv += 4;
#endif
  int capacity = argc > 1 && strcmp(argv[1], "cron-capacity") == 0;
  if (argc > 1 && !capacity) seed = (unsigned)atoi(argv[1]);
  unsigned rounds = argc > 2 ? (unsigned)atoi(argv[2]) : 60000;

  raft_configuration_init(&conf);
  for (raft_id id = 1; id <= 3; id++) {
    char address[8];
    snprintf(address, sizeof(address), "%u", (unsigned)id);
    if (raft_configuration_add(&conf, id, address, RAFT_VOTER) != 0) abort();
  }

#ifdef DEVICE_SIM
  if (capacity) {
    cron_capacity();
    raft_configuration_close(&conf);
    return 0;
  }
#endif

  static model_t m;
  isere_raft_store_t *s = fresh(&m);
  unsigned damaged = 0;

  for (round_ = 0; round_ < rounds; round_++) {
    if (m.last > MAX_LOG - 40) {
      isere_raft_store_close(s);
      s = fresh(&m);
    }
    before = after = m;
    raft_index cut = 0;
    unsigned fate = rnd(10);
    if (fate < 4) cut_in = 1 + (int)rnd(6);
    else if (fate == 4) fail_in = 1 + (int)rnd(6);

    int rv = change(s, &cut);
    if (rv == 0 && !off) {
      m = after;             // confirmed: from here on it must be there
      before = after;
      cut = 0;
      cut_in = fail_in = 0;
      if (rnd(20) != 0) continue;
    } else {
      // it must refuse everything from now on
      CHECK(isere_raft_store_set_term(s, 99999) != 0);
      CHECK(isere_raft_store_set_vote(s, 1) != 0);
    }
    if (rv == 0) before = after;

    // the power goes (now, if it hadn't), possibly again while the store recovers
    isere_raft_store_close(s);
    power_cut();
    for (int again = rnd(3) == 0; again; again = rnd(3) == 0) {
      cut_in = 1 + (int)rnd(4);
      rv = open_store(&s);
      CHECK(rv == 0 || off);
      isere_raft_store_close(s);
      power_cut();
    }
    rv = open_store(&s);
    if (rv != 0) fprintf(stderr, "open: %s\n", isere_raft_store_error(s));
    CHECK(rv == 0);
    check_loaded(s, &m, cut);

    if (rnd(10) == 0) {
      isere_raft_store_close(s);
      check_refused();
      CHECK(open_store(&s) == 0);
      damaged++;
    }
  }

  isere_raft_store_close(s);
  raft_configuration_close(&conf);
  wipe();
  printf("store: %u rounds, %u power cuts mid-change, %u failed operations, %u damaged files: ok\n",
    rounds, cuts, fails, damaged);
  return 0;
}
