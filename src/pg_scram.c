// SCRAM-SHA-256 (RFC 5802, RFC 7677) for lib/postgres.js: the client's side of a login,
// without channel binding.

#include "pg.h"

#include <stdio.h>
#include <string.h>

#include "crypto.h"
#include "mem.h"

#define SHA 32

static int __hmac(const uint8_t *key, const void *data, size_t len, uint8_t out[64])
{
  return isere_crypto_hmac(256, key, SHA, (const uint8_t *)data, len, out) == SHA ? 0 : -1;
}

const char *isere_pg_scram(const char *password, size_t password_len, const char *nonce, size_t nonce_len,
  const char *first, size_t first_len, char final[ISERE_PG_SCRAM_FINAL], char verifier[ISERE_PG_SCRAM_VERIFIER])
{
  isere_pg_scram_t s;
  uint8_t salt[195];
  if (isere_pg_scram_parse(first, first_len, nonce, nonce_len, &s) != 0) {
    return "SCRAM: the server answered with a bad nonce, salt or iteration count";
  }
  if (s.iterations > ISERE_PG_SCRAM_MAX_ITERATIONS) {
    return "SCRAM: the server asks for more than 10000 iterations";
  }
  // room for the proof: "c=biws,r=" nonce ",p=" 44 characters
  if (s.salt_len > 256 || s.nonce_len > ISERE_PG_SCRAM_FINAL - 64) {
    return "SCRAM: the server's salt or nonce is too long";
  }
  int salt_len = isere_base64_decode(s.salt, s.salt_len, 0, 0, salt);
  if (salt_len <= 0) {
    return "SCRAM: the server's salt is not base64";
  }

  int final_len = snprintf(final, ISERE_PG_SCRAM_FINAL, "c=biws,r=%.*s", (int)s.nonce_len, s.nonce);
  // what both sides sign: client-first-bare "," server-first "," client-final-without-proof
  size_t cap = nonce_len + first_len + (size_t)final_len + 16;
  char *message = isere_malloc(cap);
  if (message == NULL) {
    return "out of memory";
  }
  int message_len = snprintf(message, cap, "n=,r=%.*s,%.*s,%s", (int)nonce_len, nonce, (int)first_len, first, final);

  uint8_t salted[SHA], key[64], stored[64], mac[64];
  int bad = isere_crypto_pbkdf2(256, (const uint8_t *)password, password_len, salt, (size_t)salt_len,
    s.iterations, salted, SHA) != 0
    || __hmac(salted, "Client Key", 10, key) != 0
    || isere_crypto_digest(256, key, SHA, stored) != SHA
    || __hmac(stored, message, (size_t)message_len, mac) != 0;
  if (!bad) {
    for (int i = 0; i < SHA; i++) {
      mac[i] ^= key[i];
    }
    memcpy(final + final_len, ",p=", 3);
    final_len += 3;
    final_len += (int)isere_base64_encode(mac, SHA, 0, 1, final + final_len);
    final[final_len] = '\0';
    bad = __hmac(salted, "Server Key", 10, key) != 0 || __hmac(key, message, (size_t)message_len, mac) != 0;
  }
  if (!bad) {
    memcpy(verifier, "v=", 2);
    verifier[2 + isere_base64_encode(mac, SHA, 0, 1, verifier + 2)] = '\0';
  }
  isere_free(message);
  memset(salted, 0, sizeof(salted));
  memset(key, 0, sizeof(key));
  return bad ? "SCRAM: the hash failed" : NULL;
}
