#ifndef ISERE_WS_H_
#define ISERE_WS_H_

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>
#include <stdint.h>

// ---------------------------------------------------------------------------
// RFC 6455 frames (src/ws.c). Pure functions with no FreeRTOS or engine
// dependency, so they can be fuzzed like the HTTP parser.

#define WS_OP_CONTINUATION 0x0
#define WS_OP_TEXT         0x1
#define WS_OP_BINARY       0x2
#define WS_OP_CLOSE        0x8
#define WS_OP_PING         0x9
#define WS_OP_PONG         0xA

// close codes isère sends
#define WS_CLOSE_NORMAL        1000
#define WS_CLOSE_GOING_AWAY    1001
#define WS_CLOSE_PROTOCOL      1002
#define WS_CLOSE_NO_STATUS     1005  // never sent: reported when a close frame has no code
#define WS_CLOSE_ABNORMAL      1006  // never sent: reported when the TCP connection just ends
#define WS_CLOSE_INVALID_DATA  1007
#define WS_CLOSE_POLICY        1008
#define WS_CLOSE_TOO_BIG       1009
#define WS_CLOSE_INTERNAL      1011

typedef struct {
  int fin;
  int opcode;
  size_t header_len;     // the payload starts here
  size_t payload_len;
} ws_frame_t;

#define WS_INCOMPLETE      0
#define WS_ERR_PROTOCOL   (-1)  // close with 1002
#define WS_ERR_TOO_BIG    (-2)  // close with 1009

// Parses the client frame at the start of buf. When the whole frame is there it
// unmasks the payload in place and returns the frame's total length; otherwise
// WS_INCOMPLETE, or an error. Client frames must be masked; control frames must
// be final and at most 125 bytes; reserved bits and opcodes are refused.
long ws_parse_frame(uint8_t *buf, size_t len, size_t max_payload, ws_frame_t *f);

// writes an unmasked server frame header (2, 4 or 10 bytes) and returns its length
size_t ws_frame_header(uint8_t out[10], int opcode, size_t payload_len);

// 1 if s is valid UTF-8 (text messages and close reasons must be)
int ws_utf8_valid(const uint8_t *s, size_t len);

// 1 if a peer may send this close code (RFC 6455 section 7.4)
int ws_close_code_valid(int code);

// ---------------------------------------------------------------------------
// Server side (src/httpd.c): a JS handler answers an upgrade request with
// `new Response(null, { status: 101, webSocket })`, and the connection becomes
// a WebSocket whose id is that request's id.

struct isere_request_s;

// Starts a 101 answer to `req` and marks its connection for the switch (made
// once the 101 has been sent). `owner` is the engine generation the socket
// belongs to. Handler headers may follow with isere_response_header(), then
// isere_response_upgrade_end(). Returns -1, with a complete error response
// queued (426 if the request wasn't an upgrade, 503 if there is no room for
// another socket), when it can't.
int isere_response_upgrade(struct isere_request_s *req, uint32_t owner);
void isere_response_upgrade_end(struct isere_request_s *req);

// sends a message on a socket; -1 if the socket is gone or closing
int isere_ws_send(uint32_t id, int text, const uint8_t *data, size_t len);
// starts the closing handshake; the engine hears isere_engine_ws_closed() when it ends
void isere_ws_close(uint32_t id, int code, const char *reason, size_t reason_len);
// closes every socket of an engine generation at once, without telling the engine
void isere_ws_close_owner(uint32_t owner, int code);

// What httpd tells the engine (src/engine.c). A message's bytes are only valid
// during the call.
void isere_engine_ws_message(uint32_t owner, uint32_t id, int text, const uint8_t *data, size_t len);
void isere_engine_ws_closed(uint32_t owner, uint32_t id, int code, const char *reason, size_t reason_len);
// the engine generation sockets opened now belong to
uint32_t isere_engine_generation(void);

#ifdef __cplusplus
}
#endif

#endif /* ISERE_WS_H_ */
