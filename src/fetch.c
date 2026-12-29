#include "fetch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "crypto.h"
#include "loop.h"
#include "mem.h"
#include "outbound.h"

#ifndef ISERE_FETCH_TIMEOUT_MS
#define ISERE_FETCH_TIMEOUT_MS 10000
#endif
// a response larger than this fails the fetch
#ifndef ISERE_FETCH_MAX_RESPONSE
#define ISERE_FETCH_MAX_RESPONSE (128 * 1024)
#endif

typedef struct {
  struct uv__queue node;
  js_vm_t *vm;
  uint32_t request_id;
  js_ref_t fn;

  isere_outbound_t conn;      // connecting, TLS, sending and receiving (src/outbound.c)
  isere_timer_t timer;
  int is_head;
  const char *early_error;    // failed before connecting; reported from a timer, never re-entrantly

  char *out;                  // the request, until it has been sent
  size_t out_len;

  char *in;
  size_t in_len;
  size_t in_cap;
  http_header_t *headers;
  size_t headers_cap;
} fetch_t;

static struct {
  struct uv__queue fetches;
} __f;

void isere_fetch_init(void)
{
  memset(&__f, 0, sizeof(__f));
  uv__queue_init(&__f.fetches);
}

static void __free(fetch_t *f)
{
  isere_outbound_close(&f->conn);
  isere_timer_stop(&f->timer);
  uv__queue_remove(&f->node);
  isere_free(f->out);
  isere_free(f->in);
  isere_free(f->headers);
  isere_free(f);
}

void isere_fetch_deinit(void)
{
  while (!uv__queue_empty(&__f.fetches)) {
    fetch_t *f = uv__queue_data(uv__queue_head(&__f.fetches), fetch_t, node);
    js_vm_release(f->vm, f->fn);
    __free(f);
  }
  isere_outbound_deinit();
  isere_crypto_deinit();
}

static void __cancel_where(js_vm_t *vm, uint32_t request_id)
{
  struct uv__queue *q = uv__queue_head(&__f.fetches);
  while (q != &__f.fetches) {
    fetch_t *f = uv__queue_data(q, fetch_t, node);
    q = uv__queue_next(q);
    if ((vm != NULL && f->vm == vm) || (request_id != 0 && f->request_id == request_id)) {
      js_vm_release(f->vm, f->fn);
      __free(f);
    }
  }
}

void isere_fetch_cancel_request(uint32_t request_id)
{
  // a fetch outlives the request that started it: another request
  // may be waiting on the same promise (the shared JWKS refresh). It keeps
  // running, but no longer counts against the finished request.
  struct uv__queue *q;
  uv__queue_foreach(q, &__f.fetches) {
    fetch_t *f = uv__queue_data(q, fetch_t, node);
    if (f->request_id == request_id) {
      f->request_id = 0;
    }
  }
}

void isere_fetch_cancel_vm(js_vm_t *vm)
{
  __cancel_where(vm, 0);
}

// finishes a fetch: its callback runs with the result, then it is freed
static void __finish(fetch_t *f, const char *error)
{
  isere_fetch_result_t result;
  memset(&result, 0, sizeof(result));
  result.error = error;

  http_response_head_t head;
  http_framing_t framing;
  if (error == NULL) {
    int r = http_parse_response(f->in, f->in_len, &head, f->headers, f->headers_cap);
    if (r < 0 || http_response_framing(f->in, f->headers, head.num_headers, head.minor_version,
        head.status, f->is_head, &framing) < 0) {
      result.error = "malformed response";
    } else {
      result.status = head.status;
      result.buf = f->in;
      result.headers = f->headers;
      result.num_headers = head.num_headers;
      result.body = f->in + r;
      result.body_len = f->in_len - (size_t)r;
      if (framing.kind == HTTP_BODY_LENGTH && result.body_len > framing.content_length) {
        result.body_len = (size_t)framing.content_length;
      } else if (framing.kind == HTTP_BODY_CHUNKED) {
        result.body_len = http_chunked_decode(f->in + r, result.body_len);
      }
    }
  }

  // the callback may start or cancel fetches, so take this one off the list first
  uv__queue_remove(&f->node);
  uv__queue_init(&f->node);
  isere_outbound_close(&f->conn);
  isere_timer_stop(&f->timer);

  isere_engine_fetch_done(f->vm, f->request_id, f->fn, &result);

  uv__queue_insert_tail(&__f.fetches, &f->node);
  __free(f);
}

// 1 when the whole response is in f->in, 0 to keep reading, -1 if it is malformed
static int __response_complete(fetch_t *f, int eof)
{
  http_response_head_t head;
  int r;
  for (;;) {
    r = http_parse_response(f->in, f->in_len, &head, f->headers, f->headers_cap);
    if (r != HTTP_PARSE_TOO_MANY) {
      break;
    }
    size_t cap = f->headers_cap * 2;
    http_header_t *headers = isere_realloc(f->headers, cap * sizeof(http_header_t));
    if (headers == NULL) {
      return -1;
    }
    f->headers = headers;
    f->headers_cap = cap;
  }
  if (r == HTTP_PARSE_INCOMPLETE) {
    return eof ? -1 : 0;
  }
  if (r < 0) {
    return -1;
  }
  if (head.status >= 100 && head.status < 200) {
    // an interim response (100 Continue): drop it and wait for the real one
    memmove(f->in, f->in + r, f->in_len - (size_t)r);
    f->in_len -= (size_t)r;
    return __response_complete(f, eof);
  }

  http_framing_t framing;
  if (http_response_framing(f->in, f->headers, head.num_headers, head.minor_version, head.status,
      f->is_head, &framing) < 0) {
    return -1;
  }
  size_t have = f->in_len - (size_t)r;
  switch (framing.kind) {
    case HTTP_BODY_NONE:
      return 1;
    case HTTP_BODY_LENGTH:
      if (have >= framing.content_length) return 1;
      return eof ? -1 : 0;
    case HTTP_BODY_CHUNKED: {
      int64_t n = http_chunked_length(f->in + r, have);
      if (n >= 0) return 1;
      if (n == HTTP_PARSE_ERROR) return -1;
      return eof ? -1 : 0;
    }
    case HTTP_BODY_UNTIL_CLOSE:
      return eof ? 1 : 0;
  }
  return -1;
}

static void __on_timeout(isere_timer_t *timer)
{
  fetch_t *f = (fetch_t *)timer->opaque;
  __finish(f, f->early_error != NULL ? f->early_error : "timed out");
}

// the JS caller is still on the stack: report the failure on the next loop turn
static int __fail_later(fetch_t *f, const char *error)
{
  f->early_error = error;
  isere_timer_start(&f->timer, 0);
  return 0;
}

// reads what has arrived; 1 when the fetch finished (and is freed), 0 to wait for more
static int __receive(fetch_t *f)
{
  for (;;) {
    if (f->in_len == f->in_cap) {
      if (f->in_cap >= ISERE_FETCH_MAX_RESPONSE) {
        __finish(f, "response too large");
        return 1;
      }
      size_t cap = f->in_cap * 2;
      if (cap > ISERE_FETCH_MAX_RESPONSE) cap = ISERE_FETCH_MAX_RESPONSE;
      char *in = isere_realloc(f->in, cap);
      if (in == NULL) {
        __finish(f, "out of memory");
        return 1;
      }
      f->in = in;
      f->in_cap = cap;
    }

    int n = isere_outbound_read(&f->conn, f->in + f->in_len, f->in_cap - f->in_len);
    if (n == ISERE_OUTBOUND_AGAIN) {
      return 0;
    }
    if (n < 0) {
      __finish(f, "receive failed");
      return 1;
    }
    int eof = n == 0;
    f->in_len += (size_t)n;

    int done = __response_complete(f, eof);
    if (done < 0) {
      __finish(f, "malformed response");
      return 1;
    }
    if (done > 0) {
      __finish(f, NULL);
      return 1;
    }
    if (eof) {
      __finish(f, "connection closed early");
      return 1;
    }
  }
}

// the request is out: free it and read the response
static int __sent(fetch_t *f)
{
  isere_free(f->out);
  f->out = NULL;
  return __receive(f);
}

static int __on_conn(isere_outbound_t *c, isere_outbound_event_t event, const char *error)
{
  fetch_t *f = (fetch_t *)c->opaque;
  switch (event) {
    case ISERE_OUTBOUND_OPEN: {
      int r = isere_outbound_write(c, f->out, f->out_len);
      if (r < 0) {
        __finish(f, "send failed");
        return 1;
      }
      return r == 1 ? __sent(f) : 0;
    }
    case ISERE_OUTBOUND_SENT:
      return __sent(f);
    case ISERE_OUTBOUND_READABLE:
      return __receive(f);
    case ISERE_OUTBOUND_ERROR:
    default:
      __finish(f, error != NULL ? error : "connection failed");
      return 1;
  }
}

static int __is_token(const char *s, size_t len)
{
  if (len == 0) return 0;
  for (size_t i = 0; i < len; i++) {
    unsigned char c = (unsigned char)s[i];
    if (c <= 0x20 || c >= 0x7f || c == ':' || c == '"' || c == '(' || c == ')' || c == ',' ||
        c == '/' || c == ';' || c == '<' || c == '=' || c == '>' || c == '?' || c == '@' ||
        c == '[' || c == '\\' || c == ']' || c == '{' || c == '}') {
      return 0;
    }
  }
  return 1;
}

static int __is_value(const char *s, size_t len)
{
  for (size_t i = 0; i < len; i++) {
    unsigned char c = (unsigned char)s[i];
    if (c == '\r' || c == '\n' || c == '\0') return 0;
  }
  return 1;
}

static int __append(fetch_t *f, size_t *cap, const char *data, size_t len)
{
  if (f->out_len + len > *cap) {
    size_t n = *cap * 2 + len;
    char *out = isere_realloc(f->out, n);
    if (out == NULL) return -1;
    f->out = out;
    *cap = n;
  }
  memcpy(f->out + f->out_len, data, len);
  f->out_len += len;
  return 0;
}

#define APPEND_LITERAL(f, cap, s) __append(f, cap, s, sizeof(s) - 1)

int isere_fetch_start(js_vm_t *vm, const isere_fetch_request_t *request, js_ref_t fn)
{
  // scheme://host[:port][/path]
  const char *url = request->url;
  size_t url_len = request->url_len;
  int tls;
  size_t pos;
  if (url_len > 7 && memcmp(url, "http://", 7) == 0) {
    tls = 0;
    pos = 7;
  } else if (url_len > 8 && memcmp(url, "https://", 8) == 0) {
    tls = 1;
    pos = 8;
  } else {
    js_vm_release(vm, fn);
    return -1;
  }

  size_t host_start = pos;
  while (pos < url_len && url[pos] != '/' && url[pos] != '?' && url[pos] != ':' && url[pos] != '#') pos++;
  size_t host_len = pos - host_start;
  uint32_t port = tls ? 443 : 80;
  if (pos < url_len && url[pos] == ':') {
    port = 0;
    pos++;
    while (pos < url_len && url[pos] >= '0' && url[pos] <= '9') {
      port = port * 10 + (uint32_t)(url[pos] - '0');
      pos++;
    }
  }
  size_t path_start = pos;
  size_t path_end = pos;
  while (path_end < url_len && url[path_end] != '#') path_end++;
  if (host_len == 0 || host_len >= 256 || port == 0 || port > 65535) {
    js_vm_release(vm, fn);
    return -1;
  }

  fetch_t *f = isere_calloc(1, sizeof(fetch_t));
  if (f == NULL) {
    js_vm_release(vm, fn);
    return -1;
  }
  isere_outbound_init(&f->conn);
  f->vm = vm;
  f->fn = fn;
  isere_request_t *req = isere_js_current_request();
  f->request_id = req != NULL ? req->id : 0;
  char host[256];
  memcpy(host, url + host_start, host_len);
  host[host_len] = '\0';
  f->is_head = request->method_len == 4 && memcmp(request->method, "HEAD", 4) == 0;
  uv__queue_insert_tail(&__f.fetches, &f->node);
  isere_timer_init(&f->timer, __on_timeout, f);

  // the request, written once into f->out
  size_t cap = 256 + request->body_len;
  f->out = isere_malloc(cap);
  f->in_cap = 1024;
  f->in = isere_malloc(f->in_cap);
  f->headers_cap = 16;
  f->headers = isere_malloc(f->headers_cap * sizeof(http_header_t));
  if (f->out == NULL || f->in == NULL || f->headers == NULL || !__is_token(request->method, request->method_len)) {
    goto fail;
  }

  char num[16];
  int ok = __append(f, &cap, request->method, request->method_len) == 0 &&
    APPEND_LITERAL(f, &cap, " ") == 0 &&
    (path_end > path_start && url[path_start] == '/' ? 0 : APPEND_LITERAL(f, &cap, "/")) == 0 &&
    __append(f, &cap, url + path_start, path_end - path_start) == 0 &&
    APPEND_LITERAL(f, &cap, " HTTP/1.1\r\nHost: ") == 0 &&
    __append(f, &cap, host, host_len) == 0;
  if (ok && port != (tls ? 443u : 80u)) {
    int n = snprintf(num, sizeof(num), ":%u", (unsigned)port);
    ok = __append(f, &cap, num, (size_t)n) == 0;
  }
  ok = ok && APPEND_LITERAL(f, &cap, "\r\nConnection: close\r\nUser-Agent: isere\r\n") == 0;

  for (size_t i = 0; ok && i < request->num_headers; i++) {
    const char *name = request->header_names[i];
    size_t name_len = request->header_name_lens[i];
    const char *value = request->header_values[i];
    size_t value_len = request->header_value_lens[i];
    if (name == NULL || value == NULL || !__is_token(name, name_len) || !__is_value(value, value_len)) {
      continue;
    }
    http_span_t span = { 0, (uint32_t)name_len };
    if (http_span_equals(name, span, "host") || http_span_equals(name, span, "connection") ||
        http_span_equals(name, span, "content-length") || http_span_equals(name, span, "transfer-encoding")) {
      continue;
    }
    ok = __append(f, &cap, name, name_len) == 0 && APPEND_LITERAL(f, &cap, ": ") == 0 &&
      __append(f, &cap, value, value_len) == 0 && APPEND_LITERAL(f, &cap, "\r\n") == 0;
  }
  if (ok && request->body != NULL) {
    int n = snprintf(num, sizeof(num), "%zu", request->body_len);
    ok = APPEND_LITERAL(f, &cap, "Content-Length: ") == 0 && __append(f, &cap, num, (size_t)n) == 0 &&
      APPEND_LITERAL(f, &cap, "\r\n") == 0;
  }
  ok = ok && APPEND_LITERAL(f, &cap, "\r\n") == 0;
  if (ok && request->body != NULL && request->body_len > 0) {
    ok = __append(f, &cap, request->body, request->body_len) == 0;
  }
  if (!ok) {
    goto fail;
  }

  // a network failure (an unknown host, a refused connect) reaches the callback like
  // any other, on the next loop turn
  const char *error = NULL;
  if (isere_outbound_open(&f->conn, host, (uint16_t)port, tls, __on_conn, f, &error) < 0) {
    return __fail_later(f, error);
  }
  isere_timer_start(&f->timer, ISERE_FETCH_TIMEOUT_MS);
  return 0;

fail:
  js_vm_release(vm, f->fn);
  __free(f);
  return -1;
}
