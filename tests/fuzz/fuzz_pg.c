// libFuzzer target for src/pg.c, built with AddressSanitizer: tools/fuzz.sh [seconds]
//
// Reads the input the way lib/postgres.js reads what a server sends: message after message
// from one buffer, each as every kind of body, checking that nothing returned lies outside
// the message. The same bytes then go through the date, number and SCRAM parsers, and into
// messages that must read back the same.

#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "pg.h"

// src/mem.c's, without isère behind them
void *isere_malloc(size_t n) { return malloc(n); }
void *isere_realloc(void *p, size_t n) { return realloc(p, n); }
void isere_free(void *p) { free(p); }

static void check(const isere_pg_reader_t *m, const void *p, size_t len)
{
  assert((const uint8_t *)p >= m->b && (const uint8_t *)p + len <= m->b + m->end);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
  uint8_t *buf = malloc(size ? size : 1);
  memcpy(buf, data, size);

  size_t pos = 0;
  isere_pg_reader_t m;
  while (isere_pg_next(buf, size, pos, &m) == 1) {
    assert(m.end > pos && m.end <= size && m.pos <= m.end);
    size_t len;

    isere_pg_reader_t r = m;                              // DataRow
    uint32_t n = isere_pg_get16(&r);
    for (uint32_t i = 0; i < n && !r.bad; i++) {
      const uint8_t *v = isere_pg_value(&r, &len);
      if (v == NULL) continue;
      check(&m, v, len);
      int32_t number;
      isere_pg_integer(v, len, &number);
      isere_pg_date((const char *)v, len);
      uint8_t *out = malloc(len / 2 + 1);
      long k = isere_pg_bytea(v, len, out);
      assert(k >= -1 && k <= (long)(len / 2));
      free(out);
    }

    r = m;                                                // RowDescription
    n = isere_pg_get16(&r);
    for (uint32_t i = 0; i < n && !r.bad; i++) {
      const char *s = isere_pg_get_string(&r, &len);
      if (!r.bad) check(&m, s, len);
      isere_pg_take(&r, 6);
      isere_pg_get32(&r);
      isere_pg_take(&r, 8);
    }

    r = m;                                                // ErrorResponse and the like
    while (r.pos < r.end && !r.bad) isere_pg_get_string(&r, &len);
    pos = m.end;
  }

  size_t nonce = size > 4 ? 4 : size;
  isere_pg_scram_t scram;
  if (isere_pg_scram_parse((const char *)buf, size, "abcd", nonce, &scram) == 0) {
    assert((const uint8_t *)scram.nonce + scram.nonce_len <= buf + size);
    assert((const uint8_t *)scram.salt + scram.salt_len <= buf + size);
  }
  double date = isere_pg_date((const char *)buf, size);
  assert(isnan(date) || (date > -63e12 && date < 254e12));

  // what the writer writes reads back
  isere_pg_writer_t w = { 0 };
  isere_pg_begin(&w, 'D');
  isere_pg_int16(&w, 2);
  isere_pg_int32(&w, (uint32_t)size);
  isere_pg_bytes(&w, buf, size);
  isere_pg_int32(&w, UINT32_MAX);
  isere_pg_end(&w);
  assert(w.error == NULL && isere_pg_next(w.b, w.len, 0, &m) == 1 && m.end == w.len);
  assert(isere_pg_get16(&m) == 2);
  size_t len;
  const uint8_t *v = isere_pg_value(&m, &len);
  assert(v != NULL && len == size && memcmp(v, buf, size) == 0);
  assert(isere_pg_value(&m, &len) == NULL && !m.bad && m.pos == m.end);
  isere_pg_string(&w, (const char *)buf, size);
  assert((w.error != NULL) == (size > 0 && memchr(buf, 0, size) != NULL));
  free(w.b);

  free(buf);
  return 0;
}
