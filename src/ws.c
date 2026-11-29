// RFC 6455 frame parsing and building. Pure: no allocation, no I/O.

#include "ws.h"

long ws_parse_frame(uint8_t *buf, size_t len, size_t max_payload, ws_frame_t *f)
{
  if (len < 2) {
    return WS_INCOMPLETE;
  }

  uint8_t b0 = buf[0];
  uint8_t b1 = buf[1];
  if (b0 & 0x70) {
    // no extension is negotiated, so the reserved bits must be clear
    return WS_ERR_PROTOCOL;
  }
  int opcode = b0 & 0x0F;
  int fin = (b0 & 0x80) != 0;
  int control = opcode & 0x8;
  if (!(opcode <= WS_OP_BINARY || (opcode >= WS_OP_CLOSE && opcode <= WS_OP_PONG))) {
    return WS_ERR_PROTOCOL;
  }
  if ((b1 & 0x80) == 0) {
    // every frame from a client is masked
    return WS_ERR_PROTOCOL;
  }

  uint64_t plen = b1 & 0x7F;
  size_t hlen = 2;
  if (control && (!fin || plen > 125)) {
    return WS_ERR_PROTOCOL;
  }
  if (plen == 126) {
    if (len < 4) return WS_INCOMPLETE;
    plen = ((uint64_t)buf[2] << 8) | buf[3];
    if (plen < 126) return WS_ERR_PROTOCOL;  // not the shortest encoding
    hlen = 4;
  } else if (plen == 127) {
    if (len < 10) return WS_INCOMPLETE;
    if (buf[2] & 0x80) return WS_ERR_PROTOCOL;  // the top bit must be 0
    plen = 0;
    for (int i = 2; i < 10; i++) {
      plen = (plen << 8) | buf[i];
    }
    if (plen <= 0xFFFF) return WS_ERR_PROTOCOL;
    hlen = 10;
  }
  if (plen > max_payload) {
    return WS_ERR_TOO_BIG;
  }

  hlen += 4;  // masking key
  if (len < hlen || len - hlen < plen) {
    return WS_INCOMPLETE;
  }

  const uint8_t *key = buf + hlen - 4;
  uint8_t *p = buf + hlen;
  for (size_t i = 0; i < (size_t)plen; i++) {
    p[i] ^= key[i & 3];
  }

  f->fin = fin;
  f->opcode = opcode;
  f->header_len = hlen;
  f->payload_len = (size_t)plen;
  return (long)(hlen + (size_t)plen);
}

size_t ws_frame_header(uint8_t out[10], int opcode, size_t payload_len)
{
  out[0] = (uint8_t)(0x80 | (opcode & 0x0F));
  if (payload_len < 126) {
    out[1] = (uint8_t)payload_len;
    return 2;
  }
  if (payload_len <= 0xFFFF) {
    out[1] = 126;
    out[2] = (uint8_t)(payload_len >> 8);
    out[3] = (uint8_t)payload_len;
    return 4;
  }
  out[1] = 127;
  uint64_t n = (uint64_t)payload_len;
  for (int i = 9; i >= 2; i--) {
    out[i] = (uint8_t)n;
    n >>= 8;
  }
  return 10;
}

int ws_utf8_valid(const uint8_t *s, size_t len)
{
  size_t i = 0;
  while (i < len) {
    uint8_t c = s[i];
    if (c < 0x80) {
      i++;
      continue;
    }
    size_t n;
    uint32_t cp;
    if ((c & 0xE0) == 0xC0) { n = 1; cp = c & 0x1F; }
    else if ((c & 0xF0) == 0xE0) { n = 2; cp = c & 0x0F; }
    else if ((c & 0xF8) == 0xF0) { n = 3; cp = c & 0x07; }
    else return 0;
    if (len - i <= n) return 0;
    for (size_t k = 1; k <= n; k++) {
      uint8_t cc = s[i + k];
      if ((cc & 0xC0) != 0x80) return 0;
      cp = (cp << 6) | (cc & 0x3F);
    }
    // overlong forms, surrogates and code points past U+10FFFF are invalid
    if ((n == 1 && cp < 0x80) || (n == 2 && cp < 0x800) || (n == 3 && cp < 0x10000) ||
        (cp >= 0xD800 && cp <= 0xDFFF) || cp > 0x10FFFF) {
      return 0;
    }
    i += n + 1;
  }
  return 1;
}

int ws_close_code_valid(int code)
{
  if (code >= 3000 && code <= 4999) return 1;
  switch (code) {
    case 1000: case 1001: case 1002: case 1003: case 1007: case 1008:
    case 1009: case 1010: case 1011: case 1012: case 1013: case 1014:
      return 1;
    default:
      return 0;
  }
}
