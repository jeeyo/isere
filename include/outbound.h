#ifndef ISERE_OUTBOUND_H_
#define ISERE_OUTBOUND_H_

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>
#include <stdint.h>

#include "loop.h"

// An outbound TCP connection, plain or TLS, driven by the event loop: what fetch()
// and the JS sockets are built on. It connects, does the TLS handshake (verifying the
// server against the CA chain), writes a caller's buffer without copying it, and reads
// without blocking. Timeouts, framing and who owns the connection are the caller's.
//
// The caller embeds an isere_outbound_t in its own state and hears about progress through
// one callback. A callback may close the connection or free its owner; it returns 1
// when it did, so the connection doesn't touch itself afterwards.

typedef struct isere_outbound_s isere_outbound_t;

typedef enum {
  ISERE_OUTBOUND_OPEN = 0,    // connected, and the TLS handshake done (after open or start_tls)
  ISERE_OUTBOUND_SENT,        // a write that didn't finish at once has gone out
  ISERE_OUTBOUND_READABLE,    // a read that returned ISERE_OUTBOUND_AGAIN can be retried
  ISERE_OUTBOUND_ERROR,       // failed; error says how. The connection is closed.
} isere_outbound_event_t;

// returns 1 if the connection was closed (or its owner freed) inside the callback
typedef int (*isere_outbound_cb)(isere_outbound_t *c, isere_outbound_event_t event, const char *error);

typedef enum {
  ISERE_OUTBOUND_IDLE = 0,
  ISERE_OUTBOUND_CONNECTING,
  ISERE_OUTBOUND_HANDSHAKE,
  ISERE_OUTBOUND_READY,
  ISERE_OUTBOUND_CLOSED,
} isere_outbound_state_t;

struct isere_outbound_s {
  // private
  struct uv__queue node;
  int fd;
  uint16_t local_port;
  uv__io_t w;
  isere_outbound_state_t state;
  void *ssl;                // mbedtls_ssl_context *, NULL for plain TCP
  char host[256];           // for SNI and certificate verification
  int any_name;             // the certificate need not name host (ISERE_OUTBOUND_ANY_NAME)
  isere_outbound_cb cb;
  const char *out;          // the pending write: the caller's buffer
  size_t out_len;
  size_t out_sent;
  int write_wants;          // poll events the pending write waits for
  int read_wants;           // poll events a waiting reader waits for
  void *opaque;             // the caller's
};

#define ISERE_OUTBOUND_AGAIN (-2)

// TLS configuration shared by every connection; isere_outbound_deinit() frees it
void isere_outbound_deinit(void);

// Readies an embedded connection; call it before anything else, close included.
void isere_outbound_init(isere_outbound_t *c);

// Resolves host (blocking), and starts connecting (and then the TLS handshake if tls):
// ISERE_OUTBOUND_OPEN when ready, ISERE_OUTBOUND_ERROR if not. Returns 0, or -1 with *error set
// when it failed before anything was under way (the connection is then closed).
int isere_outbound_open(isere_outbound_t *c, const char *host, uint16_t port, int tls,
  isere_outbound_cb cb, void *opaque, const char **error);

// Starts TLS over a ready plain connection (a protocol's STARTTLS): ISERE_OUTBOUND_OPEN
// again when the handshake is done. host is the name the certificate must carry.
// Returns 0, or -1 (nothing changed) if it can't start.
// flags: ISERE_OUTBOUND_ANY_NAME verifies the chain but not that it names host (which is still
// sent as SNI), as libpq's sslmode=verify-ca does
#define ISERE_OUTBOUND_ANY_NAME 1
int isere_outbound_start_tls(isere_outbound_t *c, const char *host, int flags);

// Writes len bytes from data, which must stay valid until the write is done: returns 1
// when it all went out at once, 0 when the rest goes out later (then ISERE_OUTBOUND_SENT),
// -1 on an error or while another write is pending.
int isere_outbound_write(isere_outbound_t *c, const char *data, size_t len);

// Reads up to cap bytes: the count, 0 at the end of the stream, ISERE_OUTBOUND_AGAIN when
// nothing is there yet (then ISERE_OUTBOUND_READABLE), or -1 on an error.
int isere_outbound_read(isere_outbound_t *c, char *buf, size_t cap);

// Closes it and releases its TLS state; safe to call twice, and on one never opened
// (after isere_outbound_init).
void isere_outbound_close(isere_outbound_t *c);

// whether a local TCP port is that of an outbound connection, so httpd can tell
// connections this server opened to itself
int isere_outbound_is_own_port(uint16_t port);

#ifdef __cplusplus
}
#endif

#endif /* ISERE_OUTBOUND_H_ */
