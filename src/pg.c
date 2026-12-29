// The Postgres wire protocol to and from bytes, for lib/postgres.js. Only the C library and
// isère's allocator, so tests/fuzz/fuzz_pg.c can build it alone.

#include "pg.h"

#include <math.h>
#include <string.h>

#include "mem.h"

// ---------------------------------------------------------------- writing

static uint8_t *__room(isere_pg_writer_t *w, size_t n)
{
  if (w->error != NULL) {
    return NULL;
  }
  if (n > w->cap - w->len) {
    size_t cap = w->cap > 0 ? w->cap : 128;
    while (cap - w->len < n) {
      if (cap > SIZE_MAX / 2) {
        w->error = "out of memory";
        return NULL;
      }
      cap *= 2;
    }
    uint8_t *b = isere_realloc(w->b, cap);
    if (b == NULL) {
      w->error = "out of memory";
      return NULL;
    }
    w->b = b;
    w->cap = cap;
  }
  uint8_t *p = w->b + w->len;
  w->len += n;
  return p;
}

static void __put32(uint8_t *p, uint32_t n)
{
  p[0] = (uint8_t)(n >> 24);
  p[1] = (uint8_t)(n >> 16);
  p[2] = (uint8_t)(n >> 8);
  p[3] = (uint8_t)n;
}

void isere_pg_bytes(isere_pg_writer_t *w, const void *p, size_t len)
{
  uint8_t *to = __room(w, len);
  if (to != NULL && len > 0) {
    memcpy(to, p, len);
  }
}

void isere_pg_int16(isere_pg_writer_t *w, uint32_t n)
{
  uint8_t b[2] = { (uint8_t)(n >> 8), (uint8_t)n };
  isere_pg_bytes(w, b, 2);
}

void isere_pg_int32(isere_pg_writer_t *w, uint32_t n)
{
  uint8_t b[4];
  __put32(b, n);
  isere_pg_bytes(w, b, 4);
}

void isere_pg_string(isere_pg_writer_t *w, const char *s, size_t len)
{
  if (len > 0 && memchr(s, 0, len) != NULL) {
    w->error = "a string for Postgres can't contain a NUL";
    return;
  }
  isere_pg_bytes(w, s, len);
  isere_pg_bytes(w, "", 1);
}

void isere_pg_begin(isere_pg_writer_t *w, char type)
{
  if (type != 0) {
    isere_pg_bytes(w, &type, 1);
  }
  w->at = w->len;
  isere_pg_int32(w, 0);
}

void isere_pg_end(isere_pg_writer_t *w)
{
  if (w->error == NULL) {
    __put32(w->b + w->at, (uint32_t)(w->len - w->at));
  }
}

// ---------------------------------------------------------------- reading

static uint32_t __get32(const uint8_t *p)
{
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

const uint8_t *isere_pg_take(isere_pg_reader_t *r, size_t len)
{
  if (r->bad || len > r->end - r->pos) {
    r->bad = 1;
    return NULL;
  }
  const uint8_t *p = r->b + r->pos;
  r->pos += len;
  return p;
}

uint32_t isere_pg_get16(isere_pg_reader_t *r)
{
  const uint8_t *p = isere_pg_take(r, 2);
  return p != NULL ? ((uint32_t)p[0] << 8) | p[1] : 0;
}

int32_t isere_pg_get32(isere_pg_reader_t *r)
{
  const uint8_t *p = isere_pg_take(r, 4);
  return p != NULL ? (int32_t)__get32(p) : 0;
}

const char *isere_pg_get_string(isere_pg_reader_t *r, size_t *len)
{
  const uint8_t *s = r->b + r->pos;
  const uint8_t *nul = r->bad || r->pos >= r->end ? NULL : memchr(s, 0, r->end - r->pos);
  if (nul == NULL) {
    r->bad = 1;
    *len = 0;
    return "";
  }
  *len = (size_t)(nul - s);
  r->pos += *len + 1;
  return (const char *)s;
}

int isere_pg_next(const uint8_t *b, size_t len, size_t pos, isere_pg_reader_t *r)
{
  if (pos > len || len - pos < 5) {
    return 0;
  }
  uint32_t n = __get32(b + pos + 1);
  if (n < 4 || n > INT32_MAX) {
    return -1;
  }
  if (len - pos - 1 < n) {
    return 0;
  }
  r->b = b;
  r->pos = pos + 5;
  r->end = pos + 1 + n;
  r->bad = 0;
  return 1;
}

const uint8_t *isere_pg_value(isere_pg_reader_t *r, size_t *len)
{
  int32_t n = isere_pg_get32(r);
  *len = 0;
  if (n < 0 || r->bad) {
    return NULL;
  }
  *len = (size_t)n;
  return isere_pg_take(r, (size_t)n);
}

isere_pg_kind_t isere_pg_kind(uint32_t oid)
{
  switch (oid) {
    case 16: return ISERE_PG_AS_BOOL;
    case 17: return ISERE_PG_AS_BYTES;
    case 21: case 23: case 26: case 700: case 701: return ISERE_PG_AS_NUMBER;   // int2, int4, oid, float4, float8
    default: return ISERE_PG_AS_TEXT;
  }
}

int isere_pg_integer(const uint8_t *p, size_t len, int32_t *out)
{
  size_t i = len > 0 && p[0] == '-' ? 1 : 0;
  if (len == i || len - i > 9) {
    return 0;
  }
  int32_t n = 0;
  for (size_t j = i; j < len; j++) {
    if (p[j] < '0' || p[j] > '9') {
      return 0;
    }
    n = n * 10 + (p[j] - '0');
  }
  *out = i ? -n : n;
  return 1;
}

static int __hex(uint8_t c)
{
  return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

long isere_pg_bytea(const uint8_t *p, size_t len, uint8_t *out)
{
  if (len < 2 || len % 2 != 0 || p[0] != '\\' || p[1] != 'x') {
    return -1;
  }
  for (size_t i = 2; i < len; i += 2) {
    int hi = __hex(p[i]), lo = __hex(p[i + 1]);
    if (hi < 0 || lo < 0) {
      return -1;
    }
    out[i / 2 - 1] = (uint8_t)(hi << 4 | lo);
  }
  return (long)(len / 2 - 1);
}

// n digits at *s, or -1
static int __digits(const char **s, const char *end, int n)
{
  int v = 0;
  if (end - *s < n) {
    return -1;
  }
  for (int i = 0; i < n; i++, (*s)++) {
    if (**s < '0' || **s > '9') {
      return -1;
    }
    v = v * 10 + (**s - '0');
  }
  return v;
}

static int __char(const char **s, const char *end, char c)
{
  if (*s < end && **s == c) {
    (*s)++;
    return 1;
  }
  return 0;
}

double isere_pg_date(const char *s, size_t len)
{
  const char *end = s + len;
  int y = __digits(&s, end, 4);
  int m = y >= 0 && __char(&s, end, '-') ? __digits(&s, end, 2) : -1;
  int d = m >= 0 && __char(&s, end, '-') ? __digits(&s, end, 2) : -1;
  if (m < 1 || m > 12 || d < 1 || d > 31) {
    return NAN;
  }
  int time = 0, ms = 0, offset = 0;
  if (__char(&s, end, ' ')) {
    int hh = __digits(&s, end, 2);
    int mm = hh >= 0 && __char(&s, end, ':') ? __digits(&s, end, 2) : -1;
    int ss = mm >= 0 && __char(&s, end, ':') ? __digits(&s, end, 2) : -1;
    if (ss < 0 || hh > 24 || mm > 59 || ss > 60) {
      return NAN;
    }
    time = (hh * 60 + mm) * 60 + ss;
    if (__char(&s, end, '.')) {
      for (int unit = 100; s < end && *s >= '0' && *s <= '9'; s++, unit /= 10) {
        ms += (*s - '0') * unit;
      }
    }
    if (s < end && (*s == '+' || *s == '-')) {
      int sign = *s++ == '-' ? -1 : 1;
      int part = 3600;
      do {
        int v = __digits(&s, end, 2);
        if (v < 0 || part == 0) {
          return NAN;
        }
        offset += v * part;
        part /= 60;
      } while (__char(&s, end, ':'));
      offset *= sign;
    }
  }
  if (s != end) {
    return NAN;                     // " BC", a fifth digit in the year, "infinity"
  }
  // days from 1970-01-01 (Howard Hinnant's days_from_civil), with the year starting in March
  int yy = m <= 2 ? y - 1 : y;
  int era = (yy >= 0 ? yy : yy - 399) / 400;
  int yoe = yy - era * 400;
  int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  int days = era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
  return ((double)days * 86400 + time - offset) * 1000 + ms;
}

// ---------------------------------------------------------------- SCRAM-SHA-256

int isere_pg_scram_parse(const char *first, size_t len, const char *nonce, size_t nonce_len, isere_pg_scram_t *out)
{
  memset(out, 0, sizeof(*out));
  const char *end = first + len;
  for (const char *p = first; p < end;) {
    const char *comma = memchr(p, ',', (size_t)(end - p));
    const char *stop = comma != NULL ? comma : end;
    if (stop - p >= 2 && p[1] == '=') {
      const char *v = p + 2;
      size_t n = (size_t)(stop - v);
      if (p[0] == 'r') {
        out->nonce = v;
        out->nonce_len = n;
      } else if (p[0] == 's') {
        out->salt = v;
        out->salt_len = n;
      } else if (p[0] == 'i') {
        uint32_t i = 0;
        for (size_t k = 0; k < n; k++) {
          if (v[k] < '0' || v[k] > '9' || i > 100000000) {
            return -1;
          }
          i = i * 10 + (uint32_t)(v[k] - '0');
        }
        out->iterations = i;
      }
    }
    p = comma != NULL ? comma + 1 : end;
  }
  // the server's nonce is ours and then some of its own
  return out->iterations > 0 && out->salt_len > 0 && out->nonce_len > nonce_len &&
    memcmp(out->nonce, nonce, nonce_len) == 0 ? 0 : -1;
}
