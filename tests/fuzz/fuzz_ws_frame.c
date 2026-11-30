// libFuzzer target for src/ws.c, built with AddressSanitizer:
//   tools/fuzz.sh [seconds]
//
// Feeds the input to the frame parser the way httpd does: frame after frame from
// one buffer. Besides crashes and sanitizer reports, it checks that every frame the
// parser accepts lies inside the input, obeys the limit and the control-frame rules,
// and that a frame header written by ws_frame_header() parses back (after masking).

#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "ws.h"

#define MAX_PAYLOAD 4096

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
  // a private copy, so writing outside the input is caught by ASan
  uint8_t *buf = malloc(size ? size : 1);
  memcpy(buf, data, size);

  size_t off = 0;
  while (off < size) {
    ws_frame_t f;
    long n = ws_parse_frame(buf + off, size - off, MAX_PAYLOAD, &f);
    if (n <= 0) {
      assert(n == WS_INCOMPLETE || n == WS_ERR_PROTOCOL || n == WS_ERR_TOO_BIG);
      break;
    }
    assert((size_t)n <= size - off);
    assert(f.header_len + f.payload_len == (size_t)n);
    assert(f.payload_len <= MAX_PAYLOAD);
    if (f.opcode & 0x8) {
      assert(f.fin && f.payload_len <= 125);
    }
    ws_utf8_valid(buf + off + f.header_len, f.payload_len);
    off += (size_t)n;
  }

  // round trip: a server header plus a zero mask is a valid client frame
  size_t len = size % (MAX_PAYLOAD + 1);
  uint8_t *out = malloc(14 + len);
  size_t h = ws_frame_header(out, WS_OP_BINARY, len);
  out[1] |= 0x80;
  memset(out + h, 0, 4);
  memset(out + h + 4, 'x', len);
  ws_frame_t f;
  long n = ws_parse_frame(out, h + 4 + len, MAX_PAYLOAD, &f);
  assert(n == (long)(h + 4 + len) && f.payload_len == len && f.fin && f.opcode == WS_OP_BINARY);
  free(out);

  free(buf);
  return 0;
}
