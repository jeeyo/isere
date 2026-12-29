#ifndef ISERE_PG_H_
#define ISERE_PG_H_

#include <stddef.h>
#include <stdint.h>

// The parts of the Postgres client (lib/postgres.js) that are in C: the wire protocol (v3) to
// and from bytes, dates, and SCRAM-SHA-256. The engines' bindings expose them as one native,
// isere._pg(op, ...). Nothing the server sends is trusted: every length is checked.

#ifdef __cplusplus
extern "C" {
#endif

// isere._pg's operations; lib/postgres.js has the same numbers
#define ISERE_PG_MESSAGE 0   // (type, ...parts) -> Uint8Array: strings (NUL-terminated), Int32s, bytes
#define ISERE_PG_QUERY   1   // (text, [value, type, ...]) -> Uint8Array: Parse, Bind, Describe, Execute, Sync
#define ISERE_PG_NEXT    2   // (buffer, pos) -> end of the message at pos, 0 if it isn't whole yet
#define ISERE_PG_ROWS    3   // (buffer, pos, names, types, rows, arrays) -> pos after the DataRows there
#define ISERE_PG_COLUMNS 4   // (buffer, pos, end) -> [{ name, type }] of a RowDescription's body
#define ISERE_PG_STRINGS 5   // (buffer, pos, end) -> the NUL-terminated strings there
#define ISERE_PG_DATE    6   // (text) -> ms since 1970, NaN for what a Date can't hold
#define ISERE_PG_SCRAM   7   // (password, nonce, server-first) -> [client-final, server-final]

// ---------------------------------------------------------------- writing

// messages into one growing block (isere_free(w->b)); check w->error at the end
typedef struct {
  uint8_t *b;
  size_t len;
  size_t cap;
  size_t at;              // where the current message's length goes
  const char *error;
} isere_pg_writer_t;

void isere_pg_begin(isere_pg_writer_t *w, char type);   // type 0: the startup message has none
void isere_pg_end(isere_pg_writer_t *w);
void isere_pg_int16(isere_pg_writer_t *w, uint32_t n);
void isere_pg_int32(isere_pg_writer_t *w, uint32_t n);
void isere_pg_bytes(isere_pg_writer_t *w, const void *p, size_t len);
// a NUL-terminated string; one with a NUL inside is an error
void isere_pg_string(isere_pg_writer_t *w, const char *s, size_t len);

// ---------------------------------------------------------------- reading

typedef struct {
  const uint8_t *b;
  size_t pos;
  size_t end;
  int bad;                // read past the end: what was returned is zero or empty
} isere_pg_reader_t;

uint32_t isere_pg_get16(isere_pg_reader_t *r);
int32_t isere_pg_get32(isere_pg_reader_t *r);
const uint8_t *isere_pg_take(isere_pg_reader_t *r, size_t len);
const char *isere_pg_get_string(isere_pg_reader_t *r, size_t *len);

// The message at pos: 1 with its body in *r, 0 if it isn't all there yet, -1 if its length
// is impossible. r->end is where the next one starts.
int isere_pg_next(const uint8_t *b, size_t len, size_t pos, isere_pg_reader_t *r);
// a DataRow's next value: its bytes with *len, or NULL for null (or when r->bad)
const uint8_t *isere_pg_value(isere_pg_reader_t *r, size_t *len);

// what a type's text becomes in C; everything else stays text
typedef enum { ISERE_PG_AS_TEXT, ISERE_PG_AS_BOOL, ISERE_PG_AS_NUMBER, ISERE_PG_AS_BYTES } isere_pg_kind_t;
isere_pg_kind_t isere_pg_kind(uint32_t oid);
// 1 with the number, or 0 for the engine to convert: over 9 digits, a fraction, NaN, Infinity
// (strtod() would add 6 KB to a firmware)
int isere_pg_integer(const uint8_t *p, size_t len, int32_t *out);
// \xdeadbeef into out (room for len / 2); the length, or -1
long isere_pg_bytea(const uint8_t *p, size_t len, uint8_t *out);
// 2026-01-31 12:34:56.789012+07 (time and offset optional; without one it is UTC)
double isere_pg_date(const char *s, size_t len);

// ---------------------------------------------------------------- SCRAM-SHA-256

// the attributes of a server-first message, r=...,s=...,i=...; 0, or -1 when it isn't one
// whose nonce starts with ours
typedef struct {
  const char *nonce, *salt;
  size_t nonce_len, salt_len;
  uint32_t iterations;
} isere_pg_scram_t;
int isere_pg_scram_parse(const char *first, size_t len, const char *nonce, size_t nonce_len, isere_pg_scram_t *out);

// The answer to it (into final, NUL-terminated) and what the server must then say to prove
// that it knows the password ("v=..." into verifier). NULL, or what went wrong.
// Runs PBKDF2 on the caller's thread (see isere_crypto_pbkdf2).
#define ISERE_PG_SCRAM_FINAL 512
#define ISERE_PG_SCRAM_VERIFIER 48
#define ISERE_PG_SCRAM_MAX_ITERATIONS 10000
const char *isere_pg_scram(const char *password, size_t password_len, const char *nonce, size_t nonce_len,
  const char *first, size_t first_len, char final[ISERE_PG_SCRAM_FINAL], char verifier[ISERE_PG_SCRAM_VERIFIER]);

#ifdef __cplusplus
}
#endif

#endif /* ISERE_PG_H_ */
