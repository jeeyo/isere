#ifndef ISERE_CRYPTO_H_
#define ISERE_CRYPTO_H_

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>
#include <stdint.h>

// Native side of the crypto.subtle subset in src/prelude.js, backed by mbedTLS.
// Engine-neutral: the bindings only pass bytes in and out.

int isere_crypto_init(void);
void isere_crypto_deinit(void);

typedef enum { ISERE_KEY_RSA = 0, ISERE_KEY_EC_P256 } isere_key_kind_t;

// hash: 256, 384 or 512 (SHA-2)
// RSA: a = modulus n, b = exponent e; EC P-256: a = x, b = y. Both base64url, as in a JWK.
// For ECDSA the signature is r || s (the WebCrypto and JWS format).
// Returns 1 if the signature is valid, 0 if not, and <0 if the key is unusable (*error says why).
int isere_crypto_verify(isere_key_kind_t kind, int hash,
  const char *a, size_t a_len, const char *b, size_t b_len,
  const uint8_t *sig, size_t sig_len, const uint8_t *data, size_t data_len,
  const char **error);

// SHA-2 digest into out (64 bytes room); returns the digest length or <0
int isere_crypto_digest(int hash, const uint8_t *data, size_t len, uint8_t *out);

// HMAC with SHA-2 (hash 256, 384 or 512) into out (64 bytes room); returns the MAC length or <0
int isere_crypto_hmac(int hash, const uint8_t *key, size_t key_len,
  const uint8_t *data, size_t len, uint8_t *out);

// PBKDF2 with HMAC-SHA-2: out_len bytes into out; returns 0 or <0.
// Runs on the caller's thread: 4096 iterations of SHA-256 take ~650 ms on the FRDM-K64F.
int isere_crypto_pbkdf2(int hash, const uint8_t *password, size_t password_len,
  const uint8_t *salt, size_t salt_len, uint32_t iterations, uint8_t *out, size_t out_len);

int isere_crypto_random(uint8_t *buf, size_t len);

// the DRBG, for TLS (an mbedtls_ctr_drbg_context *)
void *isere_crypto_drbg(void);

// base64url (or base64) without padding requirements; returns the decoded length or <0
int isere_base64url_decode(const char *in, size_t in_len, uint8_t *out, size_t out_cap);

// atob()/btoa() on "binary strings" (one byte per code point 0-255), which the
// engines take and give as UTF-8: these convert between that and raw bytes.
// atob: base64 text -> the UTF-8 form of the binary string; returns its length or <0
int isere_atob_utf8(const char *in, size_t in_len, char *out, size_t out_cap);
// btoa: the UTF-8 form of a binary string -> base64 text; returns its length, or <0
// if a code point is above 255
int isere_btoa_utf8(const char *in, size_t in_len, char *out, size_t out_cap);

// Uint8Array.fromBase64 / toBase64 / fromHex / toHex, for engines without them.
// The options by name: alphabet "base64" (0) or "base64url" (1); lastChunkHandling
// "loose" (0), "strict" (1) or "stop-before-partial" (2); NULL is the default, and
// anything else -1 (a TypeError).
int isere_base64_alphabet(const char *name);
int isere_base64_last_chunk(const char *name);
//
// alphabet: 0 base64, 1 base64url. last: lastChunkHandling, 0 'loose', 1 'strict',
// 2 'stop-before-partial'. ASCII whitespace is skipped. Decoding returns the length
// written to out (room for len * 3 / 4 + 3) or -1 on a SyntaxError.
int isere_base64_decode(const char *in, size_t len, int alphabet, int last, uint8_t *out);
// writes (len + 2) / 3 * 4 characters at most; returns how many
size_t isere_base64_encode(const uint8_t *in, size_t len, int alphabet, int pad, char *out);
// len must be even; returns len / 2, or -1 on a bad digit
int isere_hex_decode(const char *in, size_t len, uint8_t *out);
// writes 2 * len lower-case digits
void isere_hex_encode(const uint8_t *in, size_t len, char *out);

// Sec-WebSocket-Accept for a Sec-WebSocket-Key: 28 characters and a NUL into out
int isere_ws_accept_key(const char *key, size_t key_len, char out[29]);

#ifdef __cplusplus
}
#endif

#endif /* ISERE_CRYPTO_H_ */
