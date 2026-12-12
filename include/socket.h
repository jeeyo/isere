#ifndef ISERE_SOCKET_H_
#define ISERE_SOCKET_H_

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>
#include <stdint.h>

#include "isere_config.h"
#include "engine.h"

// Outbound TCP sockets for JS: connect() from 'isere:sockets' (src/prelude/sockets.js),
// over src/outbound.c. A socket belongs to the request that opened it and is closed when
// that request completes. Engine-neutral: the bindings' natives call these and hand
// results back through isere_engine_callback().

#ifndef ISERE_SOCKET_MAX
#define ISERE_SOCKET_MAX 8
#endif
// the most a single read hands to JS
#ifndef ISERE_SOCKET_READ_CHUNK
#define ISERE_SOCKET_READ_CHUNK 4096
#endif

// what isere_socket_read() returns when the data comes later, through fn
#define ISERE_SOCKET_PENDING (-2)

void isere_socket_init(void);
void isere_socket_deinit(void);

// Starts connecting for the running request; fn gets (error) or () once open. Returns the
// socket's id, or 0 with *error set if it could not start (fn is then released).
uint32_t isere_socket_open(js_vm_t *vm, const char *host, uint16_t port, int tls, js_ref_t fn,
  const char **error);

// Copies and sends data: 1 when it all went out now (fn released), 0 when fn hears later,
// -1 with *error (fn released).
int isere_socket_write(js_vm_t *vm, uint32_t id, const uint8_t *data, size_t len, js_ref_t fn,
  const char **error);

// Reads what has arrived: the number of bytes at *data (valid until the next call), 0 at
// the end of the stream, ISERE_SOCKET_PENDING when fn gets it later, or -1 with *error.
// fn is released unless the result is ISERE_SOCKET_PENDING.
int isere_socket_read(js_vm_t *vm, uint32_t id, js_ref_t fn, const uint8_t **data, const char **error);

// Starts TLS over an open plain socket (a protocol's STARTTLS), verifying the server as
// host: fn gets (error) or () once the handshake is done. Returns 0, or -1 with *error
// (fn released) if it can't start: not open, or a read or write in progress.
// any_name: verify the certificate's chain but not that it names host
int isere_socket_start_tls(js_vm_t *vm, uint32_t id, const char *host, int any_name, js_ref_t fn,
  const char **error);

// Parking: an idle open socket handed to the runtime under key, so it outlives the request
// that opened it (a connection pool). While parked it belongs to no request or engine
// instance; it is closed if the peer sends anything or closes, after idle_ms, or when another
// socket is parked under the same key. Returns 0, or -1 with *error: not open, a read or
// write in progress, or a key over ISERE_SOCKET_KEY_MAX bytes.
#ifndef ISERE_SOCKET_KEY_MAX
#define ISERE_SOCKET_KEY_MAX 256
#endif
int isere_socket_park(js_vm_t *vm, uint32_t id, const char *key, size_t key_len, uint32_t idle_ms,
  const char **error);

// The socket parked under key, now the running request's (its id), or 0 if there is none.
uint32_t isere_socket_unpark(js_vm_t *vm, const char *key, size_t key_len);

// Closes it; pending callbacks are released without being called. Unknown ids are ignored.
void isere_socket_close(uint32_t id);

// the sockets a request opened, or an engine instance holds, are closed
void isere_socket_cancel_request(uint32_t request_id);
void isere_socket_cancel_vm(js_vm_t *vm);

#ifdef __cplusplus
}
#endif

#endif /* ISERE_SOCKET_H_ */
