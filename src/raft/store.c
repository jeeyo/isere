#include "store.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "src/raft/byte.h"
#include "src/raft/configuration.h"
#include "storage.h"

#define STORE_MAGIC 0x54524153u   // "SART" on disk
#define STORE_VERSION 1

#define NAME_SIZE (ISERE_STORAGE_NAME_MAX + 1)
#define META_NAME "raft-meta"
#define SNAPSHOT_NAME "raft-snapshot"

enum { FILE_META = 1, FILE_SNAPSHOT, FILE_LOG };

// Integers are little-endian: byteFlip*() leaves them alone on every target isère has.
typedef struct {
  uint32_t magic;
  uint16_t version;
  uint16_t kind;
  uint64_t len;       // of the content after the header
  uint32_t crc;       // of the content
  uint32_t head_crc;  // of the fields above
} file_head_t;

typedef struct {
  uint64_t id;
  uint64_t term;
  uint64_t voted_for;
} file_meta_t;

typedef struct {
  uint64_t index;
  uint64_t term;
  uint64_t conf_index;
  uint64_t epoch;
  uint64_t conf_len;
  uint64_t data_len;
  // then the configuration and the data
} file_snapshot_t;

typedef struct {
  uint64_t first;
  uint64_t epoch;
  uint64_t n;
  // then n file_entry_t, then the entries' data
} file_log_t;

typedef struct {
  uint64_t term;
  uint32_t type;
  uint32_t len;
} file_entry_t;

// a log file, as the store remembers it
typedef struct {
  raft_index first;
  raft_index last;
} segment_t;

struct isere_raft_store {
  raft_id id;
  raft_term term;
  raft_id voted_for;
  segment_t *segments;  // in order, without gaps
  unsigned n_segments;
  unsigned cap_segments;
  raft_index snapshot_index;
  // Counts the times a snapshot replaced the whole log. Log files of an earlier epoch are
  // left over from before it, whether or not their removal reached the disk.
  uint64_t epoch;
  int broken;
  char error[128];
};

static int __fail(isere_raft_store_t *s, int rv, const char *fmt, ...)
{
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(s->error, sizeof(s->error), fmt, ap);
  va_end(ap);
  return rv;
}

// ---------------------------------------------------------------------------
// files

static int __raft_code(int rv)
{
  switch (rv) {
    case ISERE_STORAGE_OK: return 0;
    case ISERE_STORAGE_NOT_FOUND: return RAFT_NOTFOUND;
    case ISERE_STORAGE_NO_SPACE: return RAFT_NOSPACE;
    case ISERE_STORAGE_NO_MEMORY: return RAFT_NOMEM;
    case ISERE_STORAGE_DAMAGED: return RAFT_CORRUPT;
    default: return RAFT_IOERR;
  }
}

static void __log_name(char name[NAME_SIZE], raft_index first)
{
  // in halves: the C library of a board has no 64-bit formats
  snprintf(name, NAME_SIZE, "raft-log-%08lx%08lx", (unsigned long)(first >> 32),
    (unsigned long)(first & 0xffffffffu));
}

// parts[0] is left for the header
static int __write(isere_raft_store_t *s, const char *name, int kind, isere_storage_part_t *parts, unsigned n)
{
  file_head_t head;
  memset(&head, 0, sizeof(head));
  head.magic = STORE_MAGIC;
  head.version = STORE_VERSION;
  head.kind = (uint16_t)kind;
  for (unsigned i = 1; i < n; i++) {
    head.len += parts[i].len;
    head.crc = byteCrc32(parts[i].base, parts[i].len, head.crc);
  }
  head.head_crc = byteCrc32(&head, offsetof(file_head_t, head_crc), 0);
  parts[0].base = &head;
  parts[0].len = sizeof(head);

  int rv = isere_storage_write(name, parts, n);
  if (rv != 0) {
    s->broken = 1;
    return __fail(s, __raft_code(rv), "can't write %s: %s", name, isere_storage_strerror(rv));
  }
  return 0;
}

static int __sync(isere_raft_store_t *s)
{
  int rv = isere_storage_sync();
  if (rv != 0) {
    s->broken = 1;
    return __fail(s, __raft_code(rv), "can't sync the storage: %s", isere_storage_strerror(rv));
  }
  return 0;
}

static int __remove(isere_raft_store_t *s, const char *name)
{
  int rv = isere_storage_remove(name);
  if (rv != 0) {
    s->broken = 1;
    return __fail(s, __raft_code(rv), "can't remove %s: %s", name, isere_storage_strerror(rv));
  }
  return 0;
}

// the whole file in *file (raft_malloc), its content at *content
static int __read(isere_raft_store_t *s, const char *name, int kind, void **file, uint8_t **content, size_t *len)
{
  size_t size;
  *file = NULL;
  int rv = isere_storage_size(name, &size);
  if (rv == ISERE_STORAGE_NOT_FOUND) {
    return RAFT_NOTFOUND;
  }
  if (rv == 0) {
    *file = raft_malloc(size > 0 ? size : 1);
    rv = *file == NULL ? ISERE_STORAGE_NO_MEMORY : isere_storage_read(name, 0, *file, size);
  }
  if (rv != 0) {
    raft_free(*file);
    *file = NULL;
    return __fail(s, __raft_code(rv), "can't read %s: %s", name, isere_storage_strerror(rv));
  }

  file_head_t head;
  if (size >= sizeof(head)) {
    memcpy(&head, *file, sizeof(head));
    *content = (uint8_t *)*file + sizeof(head);
    *len = size - sizeof(head);
    if (head.magic == STORE_MAGIC && head.version == STORE_VERSION && head.kind == kind &&
        head.head_crc == byteCrc32(&head, offsetof(file_head_t, head_crc), 0) &&
        head.len == *len && head.crc == byteCrc32(*content, *len, 0)) {
      return 0;
    }
  }
  raft_free(*file);
  *file = NULL;
  return __fail(s, RAFT_CORRUPT, "%s is damaged", name);
}

// ---------------------------------------------------------------------------
// segments

static int __segment_reserve(isere_raft_store_t *s)
{
  if (s->n_segments < s->cap_segments) {
    return 0;
  }
  unsigned cap = s->cap_segments > 0 ? s->cap_segments * 2 : 16;
  segment_t *segments = raft_realloc(s->segments, cap * sizeof(*segments));
  if (segments == NULL) {
    return __fail(s, RAFT_NOMEM, "out of memory");
  }
  s->segments = segments;
  s->cap_segments = cap;
  return 0;
}

// Reads a log file. With entries NULL, only its extent and epoch; otherwise its entries go
// to entries[] and their data to *data, which it advances.
static int __read_segment(isere_raft_store_t *s, raft_index first, file_log_t *log, size_t *data_len,
  struct raft_entry *entries, uint8_t **data)
{
  char name[NAME_SIZE];
  __log_name(name, first);

  void *file;
  uint8_t *content;
  size_t len;
  int rv = __read(s, name, FILE_LOG, &file, &content, &len);
  if (rv != 0) {
    return rv;
  }

  rv = RAFT_CORRUPT;
  if (len < sizeof(*log)) {
    goto done;
  }
  memcpy(log, content, sizeof(*log));
  content += sizeof(*log);
  len -= sizeof(*log);
  if (log->first != first || log->n == 0 || log->n > len / sizeof(file_entry_t)) {
    goto done;
  }

  const uint8_t *from = content + log->n * sizeof(file_entry_t);
  size_t left = len - log->n * sizeof(file_entry_t);
  *data_len = left;
  for (uint64_t i = 0; i < log->n; i++) {
    file_entry_t e;
    memcpy(&e, content + i * sizeof(e), sizeof(e));
    if (e.len > left) {
      goto done;
    }
    if (entries != NULL) {
      memset(&entries[i], 0, sizeof(entries[i]));
      entries[i].term = e.term;
      entries[i].type = (unsigned short)e.type;
      entries[i].buf.len = e.len;
      entries[i].buf.base = e.len > 0 ? *data : NULL;
      if (e.len > 0) {
        memcpy(*data, from, e.len);
        *data += e.len;
      }
    }
    from += e.len;
    left -= e.len;
  }
  rv = left == 0 ? 0 : RAFT_CORRUPT;

done:
  raft_free(file);
  return rv == 0 ? 0 : __fail(s, rv, "%s is damaged", name);
}

static int __write_segment(isere_raft_store_t *s, raft_index first, const struct raft_entry *entries, unsigned n)
{
  file_log_t log = { .first = first, .epoch = s->epoch, .n = n };
  file_entry_t *heads = raft_calloc(n, sizeof(*heads));
  isere_storage_part_t *parts = raft_calloc((size_t)n + 3, sizeof(*parts));
  int rv = RAFT_NOMEM;
  if (heads == NULL || parts == NULL) {
    __fail(s, rv, "out of memory");
    goto done;
  }

  unsigned n_parts = 1;
  parts[n_parts++] = (isere_storage_part_t){ .base = &log, .len = sizeof(log) };
  parts[n_parts++] = (isere_storage_part_t){ .base = heads, .len = n * sizeof(*heads) };
  for (unsigned i = 0; i < n; i++) {
    heads[i].term = entries[i].term;
    heads[i].type = entries[i].type;
    heads[i].len = (uint32_t)entries[i].buf.len;
    if (entries[i].buf.len > 0) {
      parts[n_parts++] = (isere_storage_part_t){ .base = entries[i].buf.base, .len = entries[i].buf.len };
    }
  }

  char name[NAME_SIZE];
  __log_name(name, first);
  rv = __write(s, name, FILE_LOG, parts, n_parts);

done:
  raft_free(heads);
  raft_free(parts);
  return rv;
}

// ---------------------------------------------------------------------------
// term, vote and snapshot

static int __write_meta(isere_raft_store_t *s, raft_term term, raft_id voted_for)
{
  if (s->broken) {
    return RAFT_IOERR;
  }
  file_meta_t meta = { .id = s->id, .term = term, .voted_for = voted_for };
  isere_storage_part_t parts[2] = { { 0 }, { .base = &meta, .len = sizeof(meta) } };
  int rv = __write(s, META_NAME, FILE_META, parts, 2);
  if (rv == 0) {
    rv = __sync(s);
  }
  if (rv == 0) {
    s->term = term;
    s->voted_for = voted_for;
  }
  return rv;
}

static int __read_meta(isere_raft_store_t *s)
{
  void *file;
  uint8_t *content;
  size_t len;
  int rv = __read(s, META_NAME, FILE_META, &file, &content, &len);
  if (rv == RAFT_NOTFOUND) {
    return 0;
  }
  if (rv != 0) {
    return rv;
  }
  file_meta_t meta;
  int ok = len == sizeof(meta);
  if (ok) {
    memcpy(&meta, content, sizeof(meta));
  }
  raft_free(file);
  if (!ok) {
    return __fail(s, RAFT_CORRUPT, META_NAME " is damaged");
  }
  if (meta.id != s->id) {
    return __fail(s, RAFT_INVALID, "the storage belongs to node %lu, not %lu", (unsigned long)meta.id, (unsigned long)s->id);
  }
  s->term = meta.term;
  s->voted_for = meta.voted_for;
  return 0;
}

// *snapshot may be NULL to read only where it ends
static int __read_snapshot(isere_raft_store_t *s, file_snapshot_t *head, struct raft_snapshot **snapshot)
{
  void *file;
  uint8_t *content;
  size_t len;
  int rv = __read(s, SNAPSHOT_NAME, FILE_SNAPSHOT, &file, &content, &len);
  if (rv != 0) {
    return rv;
  }

  struct raft_snapshot *snap = NULL;
  rv = RAFT_CORRUPT;
  if (len < sizeof(*head)) {
    goto fail;
  }
  memcpy(head, content, sizeof(*head));
  content += sizeof(*head);
  len -= sizeof(*head);
  if (head->index == 0 || head->conf_len > len || head->data_len != len - head->conf_len) {
    goto fail;
  }
  if (snapshot == NULL) {
    raft_free(file);
    return 0;
  }

  rv = RAFT_NOMEM;
  snap = raft_calloc(1, sizeof(*snap));
  if (snap == NULL) {
    goto fail;
  }
  snap->index = head->index;
  snap->term = head->term;
  snap->configuration_index = head->conf_index;
  snap->bufs = raft_calloc(1, sizeof(*snap->bufs));
  if (snap->bufs == NULL) {
    goto fail;
  }
  snap->n_bufs = 1;
  snap->bufs[0].len = head->data_len;
  snap->bufs[0].base = raft_malloc(head->data_len > 0 ? head->data_len : 1);
  if (snap->bufs[0].base == NULL) {
    goto fail;
  }
  memcpy(snap->bufs[0].base, content + head->conf_len, head->data_len);
  struct raft_buffer conf = { .base = content, .len = head->conf_len };
  rv = configurationDecode(&conf, &snap->configuration);
  if (rv != 0) {
    goto fail;
  }
  raft_free(file);
  *snapshot = snap;
  return 0;

fail:
  if (snap != NULL) {
    if (snap->bufs != NULL) {
      raft_free(snap->bufs[0].base);
    }
    raft_free(snap->bufs);
    raft_free(snap);
  }
  raft_free(file);
  return __fail(s, rv, rv == RAFT_NOMEM ? "out of memory" : SNAPSHOT_NAME " is damaged");
}

// ---------------------------------------------------------------------------
// opening

typedef struct {
  isere_raft_store_t *store;
  int rv;
} scan_t;

// the index in a log file's name (__log_name()), 0 if it isn't one. Not with sscanf(), which
// takes 44 KB of a board's flash.
static raft_index __first_of(const char *name)
{
  static const char prefix[] = "raft-log-";
  if (strncmp(name, prefix, sizeof(prefix) - 1) != 0) {
    return 0;
  }
  const char *digits = name + sizeof(prefix) - 1;
  raft_index first = 0;
  int n = 0;
  for (; digits[n] != '\0'; n++) {
    char c = digits[n];
    int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
    if (digit < 0 || n == 16) {
      return 0;
    }
    first = first << 4 | (raft_index)digit;
  }
  return n == 16 ? first : 0;
}

static void __on_file(void *arg, const char *name)
{
  scan_t *scan = arg;
  isere_raft_store_t *s = scan->store;
  raft_index first = __first_of(name);
  if (scan->rv != 0 || first == 0) {
    return;
  }
  if ((scan->rv = __segment_reserve(s)) != 0) {
    return;
  }
  unsigned i = s->n_segments++;
  for (; i > 0 && s->segments[i - 1].first > first; i--) {
    s->segments[i] = s->segments[i - 1];
  }
  s->segments[i] = (segment_t){ .first = first };
}

int isere_raft_store_open(isere_raft_store_t **store, raft_id id)
{
  isere_raft_store_t *s = raft_calloc(1, sizeof(*s));
  if (s == NULL) {
    *store = NULL;
    return RAFT_NOMEM;
  }
  s->id = id;
  *store = s;

  int rv = __read_meta(s);
  if (rv != 0) {
    goto fail;
  }

  file_snapshot_t snapshot;
  rv = __read_snapshot(s, &snapshot, NULL);
  if (rv == 0) {
    s->snapshot_index = snapshot.index;
    s->epoch = snapshot.epoch;
  } else if (rv != RAFT_NOTFOUND) {
    goto fail;
  }

  scan_t scan = { .store = s };
  rv = isere_storage_list(__on_file, &scan);
  if (rv != 0) {
    rv = __fail(s, __raft_code(rv), "can't list the storage: %s", isere_storage_strerror(rv));
    goto fail;
  }
  if ((rv = scan.rv) != 0) {
    goto fail;
  }

  // From the newest file back: what a snapshot replaced is dropped, whatever remains must
  // be without gaps. Only files a snapshot covers can be missing in between.
  unsigned keep = s->n_segments;
  for (unsigned i = s->n_segments; i-- > 0;) {
    segment_t *seg = &s->segments[i];
    file_log_t log;
    size_t data_len;
    rv = __read_segment(s, seg->first, &log, &data_len, NULL, NULL);
    if (rv != 0) {
      goto fail;
    }
    seg->last = seg->first + log.n - 1;
    int stale = log.epoch != s->epoch;
    if (!stale && keep < s->n_segments && seg->last + 1 != s->segments[keep].first) {
      if (s->segments[keep].first > s->snapshot_index + 1) {
        rv = __fail(s, RAFT_CORRUPT, "log entries %lu to %lu are missing",
          (unsigned long)seg->last + 1, (unsigned long)s->segments[keep].first - 1);
        goto fail;
      }
      stale = 1;  // before a gap that the snapshot covers
    }
    if (stale) {
      char name[NAME_SIZE];
      __log_name(name, seg->first);
      if ((rv = __remove(s, name)) != 0) {
        goto fail;
      }
      memmove(seg, seg + 1, (s->n_segments - i - 1) * sizeof(*seg));
      s->n_segments--;
      keep--;
      continue;
    }
    keep = i;
  }

  if (s->n_segments > 0 && s->segments[0].first > s->snapshot_index + 1) {
    rv = __fail(s, RAFT_CORRUPT, "log entries before %lu are missing", (unsigned long)s->segments[0].first);
    goto fail;
  }
  if (s->n_segments > 0 && s->segments[s->n_segments - 1].last < s->snapshot_index) {
    // a snapshot is only taken of entries in the log, and only trims up to itself
    rv = __fail(s, RAFT_CORRUPT, "log entries up to the snapshot at %lu are missing", (unsigned long)s->snapshot_index);
    goto fail;
  }
  if (!isere_raft_store_is_empty(s) && s->term == 0) {
    rv = __fail(s, RAFT_CORRUPT, "the term and vote are missing");
    goto fail;
  }
  rv = __sync(s);

fail:
  return rv;
}

void isere_raft_store_close(isere_raft_store_t *s)
{
  if (s == NULL) {
    return;
  }
  raft_free(s->segments);
  raft_free(s);
}

const char *isere_raft_store_error(const isere_raft_store_t *s)
{
  return s == NULL ? "out of memory" : s->error;
}

int isere_raft_store_is_empty(const isere_raft_store_t *s)
{
  return s->n_segments == 0 && s->snapshot_index == 0;
}

raft_term isere_raft_store_term(const isere_raft_store_t *s)
{
  return s->term;
}

int isere_raft_store_load(isere_raft_store_t *s, raft_term *term, raft_id *voted_for,
  struct raft_snapshot **snapshot, raft_index *start_index, struct raft_entry **entries, size_t *n)
{
  *term = s->term;
  *voted_for = s->voted_for;
  *snapshot = NULL;
  *entries = NULL;
  *n = 0;
  *start_index = s->snapshot_index + 1;

  int rv;
  if (s->snapshot_index > 0) {
    file_snapshot_t head;
    if ((rv = __read_snapshot(s, &head, snapshot)) != 0) {
      return rv;
    }
  }
  if (s->n_segments == 0) {
    return 0;
  }
  *start_index = s->segments[0].first;
  *n = (size_t)(s->segments[s->n_segments - 1].last - s->segments[0].first + 1);

  // all data goes in one allocation, which Raft frees with the last entry that uses it
  uint8_t *data = NULL;
  size_t total = 0;
  for (unsigned i = 0; i < s->n_segments; i++) {
    file_log_t log;
    size_t len;
    if ((rv = __read_segment(s, s->segments[i].first, &log, &len, NULL, NULL)) != 0) {
      goto fail;
    }
    total += len;
  }
  rv = RAFT_NOMEM;
  *entries = raft_calloc(*n, sizeof(**entries));
  data = raft_malloc(total > 0 ? total : 1);
  if (*entries == NULL || data == NULL) {
    __fail(s, rv, "out of memory");
    goto fail;
  }
  uint8_t *cursor = data;
  size_t at = 0;
  for (unsigned i = 0; i < s->n_segments; i++) {
    file_log_t log;
    size_t len;
    if ((rv = __read_segment(s, s->segments[i].first, &log, &len, *entries + at, &cursor)) != 0) {
      goto fail;
    }
    at += log.n;
  }
  for (size_t i = 0; i < *n; i++) {
    (*entries)[i].batch = data;
  }
  return 0;

fail:
  raft_free(data);
  raft_free(*entries);
  *entries = NULL;
  *n = 0;
  if (*snapshot != NULL) {
    raft_free((*snapshot)->bufs[0].base);
    raft_free((*snapshot)->bufs);
    raft_configuration_close(&(*snapshot)->configuration);
    raft_free(*snapshot);
    *snapshot = NULL;
  }
  return rv;
}

// ---------------------------------------------------------------------------
// changes

int isere_raft_store_bootstrap(isere_raft_store_t *s, const struct raft_configuration *conf)
{
  // a term past the first without a log: the node took part in a cluster and lost its log
  if (!isere_raft_store_is_empty(s) || s->term > 1 || s->voted_for != 0) {
    return __fail(s, RAFT_CANTBOOTSTRAP, "the storage has been used");
  }
  int rv = __write_meta(s, 1, 0);
  if (rv != 0) {
    return rv;
  }
  struct raft_entry entry = { .term = 1, .type = RAFT_CHANGE };
  if ((rv = configurationEncode(conf, &entry.buf)) != 0) {
    return __fail(s, rv, "can't encode the configuration: %s", raft_strerror(rv));
  }
  rv = isere_raft_store_append(s, &entry, 1);
  raft_free(entry.buf.base);
  return rv;
}

int isere_raft_store_set_term(isere_raft_store_t *s, raft_term term)
{
  return __write_meta(s, term, 0);
}

int isere_raft_store_set_vote(isere_raft_store_t *s, raft_id voted_for)
{
  return __write_meta(s, s->term, voted_for);
}

int isere_raft_store_append(isere_raft_store_t *s, const struct raft_entry *entries, unsigned n)
{
  if (s->broken) {
    return RAFT_IOERR;
  }
  int rv = __segment_reserve(s);
  if (rv != 0) {
    return rv;
  }
  raft_index first = s->n_segments > 0 ? s->segments[s->n_segments - 1].last + 1 : s->snapshot_index + 1;
  if ((rv = __write_segment(s, first, entries, n)) != 0 || (rv = __sync(s)) != 0) {
    return rv;
  }
  s->segments[s->n_segments++] = (segment_t){ .first = first, .last = first + n - 1 };
  return 0;
}

int isere_raft_store_truncate(isere_raft_store_t *s, raft_index index)
{
  if (s->broken) {
    return RAFT_IOERR;
  }
  // The newest first, each saved before the next, so that losing power leaves no gap.
  while (s->n_segments > 0 && s->segments[s->n_segments - 1].last >= index) {
    segment_t *seg = &s->segments[s->n_segments - 1];
    int rv;
    if (seg->first >= index) {
      char name[NAME_SIZE];
      __log_name(name, seg->first);
      if ((rv = __remove(s, name)) != 0 || (rv = __sync(s)) != 0) {
        return rv;
      }
      s->n_segments--;
      continue;
    }

    // it starts before the cut: write it again without the entries after that
    file_log_t log;
    size_t len;
    unsigned keep = (unsigned)(index - seg->first);
    if ((rv = __read_segment(s, seg->first, &log, &len, NULL, NULL)) != 0) {
      return rv;
    }
    struct raft_entry *entries = raft_calloc(log.n, sizeof(*entries));
    uint8_t *data = raft_malloc(len > 0 ? len : 1);
    uint8_t *cursor = data;
    if (entries == NULL || data == NULL) {
      rv = __fail(s, RAFT_NOMEM, "out of memory");
    } else if ((rv = __read_segment(s, seg->first, &log, &len, entries, &cursor)) == 0 &&
               (rv = __write_segment(s, seg->first, entries, keep)) == 0) {
      rv = __sync(s);
    }
    raft_free(entries);
    raft_free(data);
    if (rv != 0) {
      return rv;
    }
    seg->last = index - 1;
  }
  return 0;
}

int isere_raft_store_snapshot_put(isere_raft_store_t *s, unsigned trailing, const struct raft_snapshot *snapshot)
{
  if (s->broken) {
    return RAFT_IOERR;
  }
  struct raft_buffer conf;
  int rv = configurationEncode(&snapshot->configuration, &conf);
  if (rv != 0) {
    return __fail(s, rv, "can't encode the configuration: %s", raft_strerror(rv));
  }
  file_snapshot_t head = {
    .index = snapshot->index,
    .term = snapshot->term,
    .conf_index = snapshot->configuration_index,
    .epoch = trailing == 0 ? s->epoch + 1 : s->epoch,
    .conf_len = conf.len,
  };
  isere_storage_part_t *parts = raft_calloc((size_t)snapshot->n_bufs + 3, sizeof(*parts));
  if (parts == NULL) {
    raft_free(conf.base);
    return __fail(s, RAFT_NOMEM, "out of memory");
  }
  unsigned n = 1;
  parts[n++] = (isere_storage_part_t){ .base = &head, .len = sizeof(head) };
  parts[n++] = (isere_storage_part_t){ .base = conf.base, .len = conf.len };
  for (unsigned i = 0; i < snapshot->n_bufs; i++) {
    if (snapshot->bufs[i].len > 0) {
      head.data_len += snapshot->bufs[i].len;
      parts[n++] = (isere_storage_part_t){ .base = snapshot->bufs[i].base, .len = snapshot->bufs[i].len };
    }
  }
  rv = __write(s, SNAPSHOT_NAME, FILE_SNAPSHOT, parts, n);
  raft_free(parts);
  raft_free(conf.base);
  if (rv != 0 || (rv = __sync(s)) != 0) {
    return rv;
  }
  s->snapshot_index = head.index;
  s->epoch = head.epoch;

  // From here the snapshot counts, and what follows only frees space: if power goes, opening
  // the store does it again. The newest file stays unless the whole log goes.
  unsigned drop = 0;
  if (trailing == 0) {
    drop = s->n_segments;
  } else {
    while (drop + 1 < s->n_segments && s->segments[drop].last + trailing <= snapshot->index) {
      drop++;
    }
  }
  for (unsigned i = 0; i < drop; i++) {
    char name[NAME_SIZE];
    __log_name(name, s->segments[i].first);
    if ((rv = __remove(s, name)) != 0) {
      return rv;
    }
  }
  if (drop > 0) {
    s->n_segments -= drop;
    memmove(s->segments, s->segments + drop, s->n_segments * sizeof(*s->segments));
    rv = __sync(s);
  }
  return rv;
}

int isere_raft_store_snapshot_get(isere_raft_store_t *s, struct raft_snapshot **snapshot)
{
  file_snapshot_t head;
  return __read_snapshot(s, &head, snapshot);
}
