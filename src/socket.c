#include "socket.h"

#include <string.h>

#include "loop.h"
#include "mem.h"
#include "outbound.h"

typedef struct {
  struct uv__queue node;
  uint32_t id;
  js_vm_t *vm;
  uint32_t request_id;
  isere_outbound_t conn;
  isere_timer_t timer;          // reports a failure before connecting, from the loop
  const char *early_error;
  js_ref_t open_fn;             // each NULL unless that operation is waiting
  js_ref_t write_fn;
  js_ref_t read_fn;
  char *wbuf;                   // the write in progress, copied from JS
  char *key;                    // set while parked: the runtime holds it, no request does
  size_t key_len;
  isere_timer_t idle;           // closes it if it stays parked this long
} socket_t;

static struct {
  struct uv__queue sockets;
  uint32_t next_id;
  size_t count;
  uint8_t chunk[ISERE_SOCKET_READ_CHUNK];   // what a read hands to the binding
} __s;

void isere_socket_init(void)
{
  memset(&__s, 0, sizeof(__s));
  uv__queue_init(&__s.sockets);
}

static socket_t *__find(uint32_t id)
{
  struct uv__queue *q;
  uv__queue_foreach(q, &__s.sockets) {
    socket_t *s = uv__queue_data(q, socket_t, node);
    if (s->id == id) {
      return s;
    }
  }
  return NULL;
}

static void __release(socket_t *s, js_ref_t *fn)
{
  if (*fn != NULL && s->vm != NULL) {
    js_vm_release(s->vm, *fn);
    *fn = NULL;
  }
}

// closes and frees it; callbacks still waiting are released without being called
static void __free(socket_t *s)
{
  isere_outbound_close(&s->conn);
  isere_timer_stop(&s->timer);
  isere_timer_stop(&s->idle);
  isere_free(s->key);
  uv__queue_remove(&s->node);
  __release(s, &s->open_fn);
  __release(s, &s->write_fn);
  __release(s, &s->read_fn);
  isere_free(s->wbuf);
  isere_free(s);
  __s.count--;
}

void isere_socket_deinit(void)
{
  while (!uv__queue_empty(&__s.sockets)) {
    __free(uv__queue_data(uv__queue_head(&__s.sockets), socket_t, node));
  }
}

// hands one waiting callback its result; the socket may be gone afterwards (look it up by id)
static void __deliver(socket_t *s, js_ref_t *slot, const char *error, const uint8_t *data, size_t len, int kind)
{
  js_ref_t fn = *slot;
  if (fn == NULL) {
    return;
  }
  *slot = NULL;
  isere_engine_callback(s->vm, s->request_id, fn, error, data, len, kind);
}

// tells everything waiting that the socket failed, then frees it
static void __fail(uint32_t id, const char *error)
{
  socket_t *s;
  if ((s = __find(id)) != NULL) __deliver(s, &s->open_fn, error, NULL, 0, JS_CB_NONE);
  if ((s = __find(id)) != NULL) __deliver(s, &s->write_fn, error, NULL, 0, JS_CB_NONE);
  if ((s = __find(id)) != NULL) __deliver(s, &s->read_fn, error, NULL, 0, JS_CB_NONE);
  if ((s = __find(id)) != NULL) __free(s);
}

static void __on_early_error(isere_timer_t *timer)
{
  socket_t *s = (socket_t *)timer->opaque;
  __fail(s->id, s->early_error);
}

// a parked socket must stay silent: anything from the peer (data, its close) closes it
static void __check_parked(socket_t *s)
{
  int n = isere_outbound_read(&s->conn, (char *)__s.chunk, sizeof(__s.chunk));
  if (n != ISERE_OUTBOUND_AGAIN) {
    __free(s);
  }
}

static void __on_idle(isere_timer_t *timer)
{
  __free((socket_t *)timer->opaque);
}

// a read that was waiting can go on: hand what arrived to its callback
static void __readable(socket_t *s)
{
  if (s->key != NULL) {
    __check_parked(s);
    return;
  }
  // no read waiting (it was cancelled, or the socket was just unparked): leave the data
  // where it is for the next read
  if (s->read_fn == NULL) {
    return;
  }
  int n = isere_outbound_read(&s->conn, (char *)__s.chunk, sizeof(__s.chunk));
  if (n == ISERE_OUTBOUND_AGAIN) {
    return;
  }
  if (n < 0) {
    __fail(s->id, "receive failed");
    return;
  }
  __deliver(s, &s->read_fn, NULL, __s.chunk, (size_t)n, n > 0 ? JS_CB_BYTES : JS_CB_END);
}

static int __on_conn(isere_outbound_t *c, isere_outbound_event_t event, const char *error)
{
  socket_t *s = (socket_t *)c->opaque;
  uint32_t id = s->id;
  switch (event) {
    case ISERE_OUTBOUND_OPEN:
      __deliver(s, &s->open_fn, NULL, NULL, 0, JS_CB_NONE);
      break;
    case ISERE_OUTBOUND_SENT:
      isere_free(s->wbuf);
      s->wbuf = NULL;
      __deliver(s, &s->write_fn, NULL, NULL, 0, JS_CB_NONE);
      break;
    case ISERE_OUTBOUND_READABLE:
      __readable(s);
      break;
    case ISERE_OUTBOUND_ERROR:
    default:
      __fail(id, error != NULL ? error : "connection failed");
      return 1;
  }
  // the callback may have closed it
  return __find(id) == NULL;
}

uint32_t isere_socket_open(js_vm_t *vm, const char *host, uint16_t port, int tls, js_ref_t fn,
  const char **error)
{
  isere_request_t *req = isere_js_current_request();
  if (req == NULL) {
    *error = "sockets can only be opened while handling a request";
    js_vm_release(vm, fn);
    return 0;
  }
  if (__s.count >= ISERE_SOCKET_MAX) {
    *error = "too many open sockets";
    js_vm_release(vm, fn);
    return 0;
  }
  socket_t *s = isere_calloc(1, sizeof(socket_t));
  if (s == NULL) {
    *error = "out of memory";
    js_vm_release(vm, fn);
    return 0;
  }
  isere_outbound_init(&s->conn);
  if (++__s.next_id == 0) {
    __s.next_id = 1;
  }
  s->id = __s.next_id;
  s->vm = vm;
  s->request_id = req->id;
  s->open_fn = fn;
  isere_timer_init(&s->timer, __on_early_error, s);
  isere_timer_init(&s->idle, __on_idle, s);
  uv__queue_insert_tail(&__s.sockets, &s->node);
  __s.count++;

  const char *open_error = NULL;
  if (isere_outbound_open(&s->conn, host, port, tls, __on_conn, s, &open_error) < 0) {
    // like any network failure, from the loop: the caller gets its socket first
    s->early_error = open_error;
    isere_timer_start(&s->timer, 0);
  }
  return s->id;
}

int isere_socket_write(js_vm_t *vm, uint32_t id, const uint8_t *data, size_t len, js_ref_t fn,
  const char **error)
{
  socket_t *s = __find(id);
  if (s == NULL || s->vm != vm || s->conn.state != ISERE_OUTBOUND_READY) {
    *error = s == NULL || s->vm != vm ? "the socket is closed" : "the socket is not open";
    js_vm_release(vm, fn);
    return -1;
  }
  if (s->wbuf != NULL || s->write_fn != NULL) {
    *error = "a write is already in progress";
    js_vm_release(s->vm, fn);
    return -1;
  }
  if (len == 0) {
    js_vm_release(s->vm, fn);
    return 1;
  }
  // JS may change or collect its buffer while this waits, so it is copied
  s->wbuf = isere_malloc(len);
  if (s->wbuf == NULL) {
    *error = "out of memory";
    js_vm_release(s->vm, fn);
    return -1;
  }
  memcpy(s->wbuf, data, len);
  int r = isere_outbound_write(&s->conn, s->wbuf, len);
  if (r != 0) {
    isere_free(s->wbuf);
    s->wbuf = NULL;
    js_vm_release(s->vm, fn);
    if (r < 0) {
      *error = "send failed";
      return -1;
    }
    return 1;
  }
  s->write_fn = fn;
  return 0;
}

int isere_socket_read(js_vm_t *vm, uint32_t id, js_ref_t fn, const uint8_t **data, const char **error)
{
  socket_t *s = __find(id);
  if (s == NULL || s->vm != vm || s->conn.state != ISERE_OUTBOUND_READY) {
    *error = s == NULL || s->vm != vm ? "the socket is closed" : "the socket is not open";
    js_vm_release(vm, fn);
    return -1;
  }
  if (s->read_fn != NULL) {
    *error = "a read is already in progress";
    js_vm_release(s->vm, fn);
    return -1;
  }
  int n = isere_outbound_read(&s->conn, (char *)__s.chunk, sizeof(__s.chunk));
  if (n == ISERE_OUTBOUND_AGAIN) {
    s->read_fn = fn;
    return ISERE_SOCKET_PENDING;
  }
  js_vm_release(s->vm, fn);
  if (n < 0) {
    *error = "receive failed";
    return -1;
  }
  *data = __s.chunk;
  return n;
}

int isere_socket_start_tls(js_vm_t *vm, uint32_t id, const char *host, int any_name, js_ref_t fn,
  const char **error)
{
  socket_t *s = __find(id);
  if (s == NULL || s->vm != vm || s->conn.state != ISERE_OUTBOUND_READY) {
    *error = s == NULL || s->vm != vm ? "the socket is closed" : "the socket is not open";
    js_vm_release(vm, fn);
    return -1;
  }
  if (s->wbuf != NULL || s->write_fn != NULL || s->read_fn != NULL || s->open_fn != NULL) {
    *error = "a read or write is in progress";
    js_vm_release(vm, fn);
    return -1;
  }
  if (isere_outbound_start_tls(&s->conn, host, any_name ? ISERE_OUTBOUND_ANY_NAME : 0) < 0) {
    *error = s->conn.ssl != NULL ? "the socket already uses TLS" : "TLS setup failed";
    js_vm_release(vm, fn);
    return -1;
  }
  // the handshake ends with ISERE_OUTBOUND_OPEN, as a TLS connect does
  s->open_fn = fn;
  return 0;
}

static socket_t *__find_parked(const char *key, size_t key_len)
{
  struct uv__queue *q;
  uv__queue_foreach(q, &__s.sockets) {
    socket_t *s = uv__queue_data(q, socket_t, node);
    if (s->key != NULL && s->key_len == key_len && memcmp(s->key, key, key_len) == 0) {
      return s;
    }
  }
  return NULL;
}

int isere_socket_park(js_vm_t *vm, uint32_t id, const char *key, size_t key_len, uint32_t idle_ms,
  const char **error)
{
  socket_t *s = __find(id);
  if (s == NULL || s->vm != vm || s->key != NULL || s->conn.state != ISERE_OUTBOUND_READY) {
    *error = s == NULL || s->vm != vm || s->key != NULL ? "the socket is closed" : "the socket is not open";
    return -1;
  }
  if (s->wbuf != NULL || s->write_fn != NULL || s->read_fn != NULL || s->open_fn != NULL) {
    *error = "a read or write is in progress";
    return -1;
  }
  if (key_len == 0 || key_len > ISERE_SOCKET_KEY_MAX) {
    *error = "bad key";
    return -1;
  }
  char *k = isere_malloc(key_len);
  if (k == NULL) {
    *error = "out of memory";
    return -1;
  }
  memcpy(k, key, key_len);
  socket_t *old = __find_parked(key, key_len);
  if (old != NULL) {
    __free(old);
  }
  s->key = k;
  s->key_len = key_len;
  s->vm = NULL;
  s->request_id = 0;
  if (idle_ms > 0) {
    isere_timer_start(&s->idle, idle_ms);
  }
  // anything already there, or the peer closing, means it can't be handed on
  uint32_t sid = s->id;
  __check_parked(s);
  if (__find(sid) == NULL) {
    *error = "the peer sent data or closed";
    return -1;
  }
  return 0;
}

uint32_t isere_socket_unpark(js_vm_t *vm, const char *key, size_t key_len)
{
  isere_request_t *req = isere_js_current_request();
  socket_t *s = req != NULL ? __find_parked(key, key_len) : NULL;
  if (s == NULL) {
    return 0;
  }
  isere_timer_stop(&s->idle);
  isere_free(s->key);
  s->key = NULL;
  s->key_len = 0;
  s->vm = vm;
  s->request_id = req->id;
  return s->id;
}

void isere_socket_close(uint32_t id)
{
  socket_t *s = __find(id);
  if (s != NULL) {
    __free(s);
  }
}

static void __cancel_where(js_vm_t *vm, uint32_t request_id)
{
  struct uv__queue *q = uv__queue_head(&__s.sockets);
  while (q != &__s.sockets) {
    socket_t *s = uv__queue_data(q, socket_t, node);
    q = uv__queue_next(q);
    if ((vm != NULL && s->vm == vm) || (request_id != 0 && s->request_id == request_id)) {
      __free(s);
    }
  }
}

void isere_socket_cancel_request(uint32_t request_id)
{
  __cancel_where(NULL, request_id);
}

void isere_socket_cancel_vm(js_vm_t *vm)
{
  __cancel_where(vm, 0);
}
