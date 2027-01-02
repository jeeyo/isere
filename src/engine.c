#include "engine.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "mem.h"
#include "platform.h"
#include "fetch.h"
#include "socket.h"
#include "ws.h"
#include "watchdog.h"

// Every stretch of JS work for a request goes through __run(): it sets the
// request as current (for CPU and allocation accounting, and so setTimeout and
// fetch know who called them), runs the work, then drains the promise jobs it
// queued. A reaction restores the request that registered it, even if a
// different request resolved the promise.
//
// Every stretch also has a deadline, after which the bindings' interrupt
// handlers stop the script: the request's own, or ISERE_HANDLER_TIMEOUT_MS from
// the start of a stretch no request owns (a timer or fetch callback after its
// request finished, a WebSocket event).

#ifndef ISERE_HANDLER_TIMEOUT_MS
#define ISERE_HANDLER_TIMEOUT_MS 5000
#endif

// for tests: how many engine instances there may ever be, the first one included; 0 for any
// number. For a board, which has no environment: CFLAGS=-DISERE_TEST_ENGINES=1 when configuring.
#ifndef ISERE_TEST_ENGINES
#define ISERE_TEST_ENGINES 0
#endif

typedef struct {
  isere_request_t *req;
  js_vm_t *vm;
  struct uv__queue node;  // __inflight
} js_request_t;

static struct {
  js_vm_t *warm;
  uint64_t timeout_ms;
  struct uv__queue inflight;
  struct uv__queue timers;
  uint32_t next_timer_id;
  isere_request_t *current;
  uint64_t deadline_us;   // of the running stretch; 0 when no JS is running
  uint32_t generation;    // of the warm instance; sockets belong to one
  isere_timer_t completed;  // finalize crons settled in another request's stretch
  struct {
    isere_request_t *prev;
    isere_request_metrics_t *metrics;
    uint64_t deadline_us;
    int switched;
  } job;
  char *overrides;
  size_t overrides_len;
} __e;

static void __finalize(js_request_t *st);
static int __after_run(js_vm_t *vm);

int isere_js_lazy(void)
{
  const char *v = getenv("ISERE_JS_LAZY");
  return v == NULL || v[0] != '0';
}

const isere_app_module_t *isere_js_prelude_part(const char *name, size_t len)
{
  for (uint32_t i = 0; i < isere_app.num_prelude_parts; i++) {
    const isere_app_module_t *p = &isere_app.prelude_parts[i];
    if (strncmp(p->name, name, len) == 0 && p->name[len] == '\0') {
      return p;
    }
  }
  return NULL;
}

const char *isere_js_config(size_t *len)
{
  *len = isere_app.config_len;
  return isere_app.config;
}

const char *isere_js_config_overrides(size_t *len)
{
  *len = __e.overrides_len;
  return __e.overrides;
}

void isere_js_log(int level, const char *msg, size_t len)
{
  FILE *fp = level >= 2 ? stderr : stdout;
  fputs(level >= 2 ? "[js:error] " : (level == 1 ? "[js:warn] " : "[js] "), fp);
  fwrite(msg, 1, len, fp);
  fputc('\n', fp);
  fflush(fp);
}

void isere_js_spin(double ms)
{
  uint64_t until = platform_now_us() + (uint64_t)(ms * 1000.0);
  volatile uint64_t x = 0;
  while (platform_now_us() < until) {
    x++;
  }
}

void isere_js_alloc(size_t bytes)
{
  // touch the block so the allocation is real
  volatile char *p = isere_malloc(bytes);
  if (p != NULL) {
    for (size_t i = 0; i < bytes; i += 64) p[i] = (char)i;
    isere_free((void *)p);
  }
}

isere_request_t *isere_js_current_request(void)
{
  return __e.current;
}

isere_request_t *isere_js_find_request(uint32_t id)
{
  struct uv__queue *q;
  uv__queue_foreach(q, &__e.inflight) {
    js_request_t *st = uv__queue_data(q, js_request_t, node);
    if (st->req->id == id) {
      return st->req;
    }
  }
  return NULL;
}

int isere_js_should_interrupt(void)
{
  // JS that runs is no hang: it is stopped at its deadline, and that of a cron is a minute
  isere_watchdog_feed();
  return __e.deadline_us != 0 && platform_now_us() >= __e.deadline_us;
}

uint32_t isere_js_job_owner(void)
{
  return __e.current == NULL ? 0 : __e.current->id;
}

void isere_js_job_enter(uint32_t owner)
{
  if (owner == isere_js_job_owner()) {
    return;
  }
  __e.job.prev = __e.current;
  __e.job.metrics = isere_metrics_current();
  __e.job.deadline_us = __e.deadline_us;
  __e.job.switched = 1;
  __e.current = owner == 0 ? NULL : isere_js_find_request(owner);
  if (__e.current != NULL && __e.current->deadline_us < __e.deadline_us) {
    __e.deadline_us = __e.current->deadline_us;
  }
  isere_metrics_stretch_begin(__e.current == NULL ? NULL : &__e.current->metrics);
}

void isere_js_job_leave(void)
{
  if (!__e.job.switched) {
    return;
  }
  isere_metrics_stretch_begin(__e.job.metrics);
  __e.current = __e.job.prev;
  __e.deadline_us = __e.job.deadline_us;
  __e.job.switched = 0;
}

static void __drain(js_vm_t *vm)
{
  // once the deadline passes, the interrupt handler stops each job in turn
  while (js_vm_run_job(vm) > 0) {
  }
}

typedef int (*__work_fn)(js_vm_t *vm, void *arg);

// m: where the stretch's CPU and allocations are counted (NULL: nowhere)
static int __run_with(js_vm_t *vm, isere_request_t *req, isere_request_metrics_t *m, uint64_t deadline_us,
  __work_fn fn, void *arg)
{
  isere_request_t *prev = __e.current;
  uint64_t prev_deadline = __e.deadline_us;
  __e.current = req;
  __e.deadline_us = deadline_us;
  if (m != NULL) {
    isere_metrics_stretch_begin(m);
  }
  uint64_t start = platform_now_us();

  js_vm_enter(vm);
  int r = fn(vm, arg);
  __drain(vm);
  // JerryScript can leave a callback via its out-of-heap guard.
  isere_js_job_leave();
  js_vm_leave(vm);

  if (m != NULL) {
    m->phase_us[ISERE_PHASE_CALL] += (uint32_t)(platform_now_us() - start);
    isere_metrics_stretch_end();
  }
  __e.current = prev;
  __e.deadline_us = prev_deadline;
  return r;
}

// ends a request that has no answer yet, for a reason of isère's own
static void __fail(isere_request_t *req, int status, const char *msg)
{
  if (req->ended != NULL) {
    fprintf(stderr, "[cron] \"%s\": %s", req->cron, msg);
    req->status = status;
    req->responded = 1;
  } else {
    isere_response_simple(req, status, "text/plain", msg, strlen(msg));
  }
}

void isere_js_run_ended(uint32_t id, int ok)
{
  isere_request_t *req = isere_js_find_request(id);
  if (req != NULL && req->ended != NULL && !req->responded) {
    req->status = ok ? 200 : 500;
    req->responded = 1;
    isere_timer_start(&__e.completed, 1);
  }
}

static int __run(js_vm_t *vm, isere_request_t *req, __work_fn fn, void *arg)
{
  uint64_t deadline = platform_now_us() + __e.timeout_ms * 1000;
  if (req != NULL && (req->ended == NULL || req->deadline_us < deadline)) {
    deadline = req->deadline_us;
  }
  int r = __run_with(vm, req, req != NULL ? &req->metrics : NULL, deadline, fn, arg);
  if (req != NULL && req->ended != NULL && !req->responded && platform_now_us() >= deadline) {
    // interrupted, so what it was doing never settles
    __fail(req, 504, "scheduled() kept the engine busy for too long\n");
  }
  return r;
}

static js_request_t *__state(isere_request_t *req)
{
  return req != NULL ? (js_request_t *)req->engine : NULL;
}

// ---------------------------------------------------------------------------
// timers

static void __timer_free(js_timer_t *t)
{
  isere_timer_stop(&t->timer);
  uv__queue_remove(&t->node);
  js_vm_release(t->vm, t->fn);
  isere_free(t);
}

static int __call_timer(js_vm_t *vm, void *arg)
{
  return js_vm_call(vm, (js_ref_t)arg);
}

static void __on_timer(isere_timer_t *timer)
{
  js_timer_t *t = (js_timer_t *)timer->opaque;
  isere_request_t *req = t->request_id ? isere_js_find_request(t->request_id) : NULL;
  js_vm_t *vm = t->vm;
  js_ref_t fn = t->fn;
  int one_shot = t->interval_ms == 0;

  if (one_shot) {
    // a fired timeout is gone; its function is released after the call
    t->fn = NULL;
    __timer_free(t);
  } else {
    // js_vm_call() holds its own reference, so clearInterval() inside the callback is safe
    isere_timer_start(&t->timer, t->interval_ms);
  }

  __run(vm, req, __call_timer, fn);
  if (one_shot) {
    js_vm_release(vm, fn);
  }
  if (__after_run(vm)) {
    // the instance died and took its requests with it; `req` may be gone
    return;
  }

  js_request_t *st = __state(req);
  if (st != NULL && req->responded) {
    __finalize(st);
  }
}

uint32_t isere_js_set_timer(js_vm_t *vm, js_ref_t fn, uint64_t delay_ms, int repeat)
{
  js_timer_t *t = isere_calloc(1, sizeof(js_timer_t));
  if (t == NULL) {
    js_vm_release(vm, fn);
    return 0;
  }
  if (++__e.next_timer_id == 0) {
    __e.next_timer_id = 1;
  }
  t->id = __e.next_timer_id;
  t->vm = vm;
  t->fn = fn;
  t->request_id = __e.current != NULL ? __e.current->id : 0;
  t->interval_ms = repeat ? (delay_ms > 0 ? delay_ms : 1) : 0;
  uv__queue_insert_tail(&__e.timers, &t->node);
  isere_timer_init(&t->timer, __on_timer, t);
  isere_timer_start(&t->timer, delay_ms);
  return t->id;
}

void isere_js_clear_timer(js_vm_t *vm, uint32_t id)
{
  struct uv__queue *q;
  uv__queue_foreach(q, &__e.timers) {
    js_timer_t *t = uv__queue_data(q, js_timer_t, node);
    if (t->id == id && t->vm == vm) {
      __timer_free(t);
      return;
    }
  }
}

// cancels timers belonging to a request (request_id) or to a whole instance (vm)
static void __clear_timers(js_vm_t *vm, uint32_t request_id)
{
  struct uv__queue *q = uv__queue_head(&__e.timers);
  while (q != &__e.timers) {
    js_timer_t *t = uv__queue_data(q, js_timer_t, node);
    q = uv__queue_next(q);
    if ((vm != NULL && t->vm == vm) || (request_id != 0 && t->request_id == request_id)) {
      __timer_free(t);
    }
  }
}

// ---------------------------------------------------------------------------
// requests

static void __finalize(js_request_t *st)
{
  isere_request_t *req = st->req;
  uint64_t start = platform_now_us();
  isere_metrics_stretch_begin(&req->metrics);

  isere_timer_stop(&req->deadline);
  uv__queue_remove(&st->node);
  // what a request leaves running is cancelled when it completes
  __clear_timers(NULL, req->id);
  isere_fetch_cancel_request(req->id);
  isere_socket_cancel_request(req->id);

  req->engine = NULL;
  isere_free(st);

  isere_metrics_stretch_end();
  req->metrics.phase_us[ISERE_PHASE_TEARDOWN] += (uint32_t)(platform_now_us() - start);
  if (req->ended != NULL) {
    req->metrics.wall_us = platform_now_us() - req->metrics.start_us;
    req->ended(req);
  } else {
    isere_request_complete(req);
  }
}

static void __finalize_completed(isere_timer_t *timer)
{
  struct uv__queue *q = uv__queue_head(&__e.inflight);
  while (q != &__e.inflight) {
    js_request_t *st = uv__queue_data(q, js_request_t, node);
    q = uv__queue_next(q);
    if (st->req->ended != NULL && st->req->responded) {
      __finalize(st);
    }
  }
}

static void __on_deadline(isere_timer_t *timer)
{
  isere_request_t *req = (isere_request_t *)timer->opaque;
  js_request_t *st = __state(req);
  if (st == NULL) {
    return;
  }
  if (!req->responded) {
    __fail(req, 504, "handler timed out\n");
  }
  __finalize(st);
}

static js_vm_t *__new_warm(void)
{
  uint32_t phases[ISERE_PHASE_COUNT] = { 0 };
  static int started = 1;
  const char *set = getenv("ISERE_TEST_ENGINES");
  int limit = set != NULL ? atoi(set) : ISERE_TEST_ENGINES;
  js_vm_t *vm = limit > 0 && started >= limit ? NULL : js_vm_new(phases);
  if (vm != NULL) {
    started++;
    isere_metrics_js_instance(1);
  }
  // sockets of an earlier instance never reach this one
  if (++__e.generation == 0) {
    __e.generation = 1;
  }
  return vm;
}

void isere_engine_ensure(void)
{
  if (__e.warm == NULL) {
    __e.warm = __new_warm();
  }
  // Without an engine every handler answers 500. If memory is too fragmented for one, a reset
  // is the only way out.
  isere_watchdog_set_working(__e.warm != NULL);
}

// After every stretch: if the instance died (JerryScript out of heap), fail every
// request that was running on it, drop its timers and fetches, and replace it.
// Returns 1 if it did; callers must not touch their request afterwards.
static int __after_run(js_vm_t *vm)
{
  if (!js_vm_dead(vm)) {
    return 0;
  }
  isere_metrics_js_restart();

  int warm = vm == __e.warm;
  uint32_t generation = __e.generation;
  if (warm) {
    // new requests go to a fresh instance straight away
    __e.warm = __new_warm();
    // its sockets lived in the dead instance's heap
    isere_ws_close_owner(generation, WS_CLOSE_INTERNAL);
  }
  __clear_timers(vm, 0);
  isere_fetch_cancel_vm(vm);
  isere_socket_cancel_vm(vm);

  struct uv__queue *q = uv__queue_head(&__e.inflight);
  while (q != &__e.inflight) {
    js_request_t *st = uv__queue_data(q, js_request_t, node);
    q = uv__queue_next(q);
    if (st->vm != vm) {
      continue;
    }
    if (!st->req->responded) {
      __fail(st->req, 500, "the JS engine ran out of memory\n");
    }
    // finalizing may complete other requests and change the list, so start over
    __finalize(st);
    q = uv__queue_head(&__e.inflight);
  }

  if (warm) {
    js_vm_free(vm);
    isere_metrics_js_instance(0);
    // a board may not have had room for both. Take the place of the one just freed now: once
    // anything else is allocated in it, no piece large enough may ever be free again
    isere_engine_ensure();
  }
  return 1;
}

static int __dispatch(js_vm_t *vm, void *arg)
{
  isere_request_t *req = (isere_request_t *)arg;
  return req->ended != NULL ? js_vm_scheduled(vm, req) : js_vm_dispatch(vm, req);
}

int isere_engine_dispatch(isere_request_t *req)
{
  js_request_t *st = isere_calloc(1, sizeof(js_request_t));
  if (st == NULL) {
    return -1;
  }
  st->req = req;
  req->engine = st;
  uint64_t limit_ms = req->ended != NULL ? req->limit_ms : __e.timeout_ms;
  req->deadline_us = platform_now_us() + limit_ms * 1000;

  isere_engine_ensure();
  if (__e.warm == NULL) {
    req->engine = NULL;
    isere_free(st);
    return -1;
  }
  st->vm = __e.warm;

  uv__queue_insert_tail(&__e.inflight, &st->node);
  isere_timer_init(&req->deadline, __on_deadline, req);
  isere_timer_start(&req->deadline, limit_ms);

  int r = __run(st->vm, req, __dispatch, req);
  if (__after_run(st->vm)) {
    return 0;
  }
  if (!req->responded && platform_now_us() >= req->deadline_us) {
    // the handler ran past its deadline and was interrupted
    __fail(req, 504, "handler timed out\n");
  } else if (!req->responded && r < 0) {
    __fail(req, 500, "handler failed\n");
  }

  if (req->responded) {
    __finalize(st);
  }
  return 0;
}

// a fetch the engine started has finished; deliver it on behalf of its request
typedef struct {
  js_ref_t fn;
  const isere_fetch_result_t *result;
} __fetch_arg_t;

static int __deliver_fetch(js_vm_t *vm, void *arg)
{
  __fetch_arg_t *a = (__fetch_arg_t *)arg;
  js_vm_fetch_done(vm, a->fn, a->result);
  return 0;
}

typedef struct {
  js_ref_t fn;
  const char *error;
  const uint8_t *data;
  size_t len;
  int kind;
} __callback_arg_t;

static int __deliver_callback(js_vm_t *vm, void *arg)
{
  __callback_arg_t *a = (__callback_arg_t *)arg;
  js_vm_callback(vm, a->fn, a->error, a->data, a->len, a->kind);
  return 0;
}

void isere_engine_callback(js_vm_t *vm, uint32_t request_id, js_ref_t fn, const char *error,
  const uint8_t *data, size_t len, int kind)
{
  isere_request_t *req = request_id ? isere_js_find_request(request_id) : NULL;
  __callback_arg_t arg = { fn, error, data, len, kind };
  __run(vm, req, __deliver_callback, &arg);
  js_vm_release(vm, fn);
  if (__after_run(vm)) {
    return;
  }

  js_request_t *st = __state(req);
  if (st != NULL && req->responded) {
    __finalize(st);
  }
}

void isere_engine_fetch_done(js_vm_t *vm, uint32_t request_id, js_ref_t fn, const isere_fetch_result_t *result)
{
  isere_request_t *req = request_id ? isere_js_find_request(request_id) : NULL;
  __fetch_arg_t arg = { fn, result };
  __run(vm, req, __deliver_fetch, &arg);
  js_vm_release(vm, fn);
  if (__after_run(vm)) {
    return;
  }

  js_request_t *st = __state(req);
  if (st != NULL && req->responded) {
    __finalize(st);
  }
}

// ---------------------------------------------------------------------------
// WebSockets

uint32_t isere_engine_generation(void)
{
  return __e.generation;
}

typedef struct {
  uint32_t id;
  int type;
  const uint8_t *data;
  size_t len;
  int code;
} __ws_arg_t;

static int __deliver_ws(js_vm_t *vm, void *arg)
{
  __ws_arg_t *a = (__ws_arg_t *)arg;
  return js_vm_ws_event(vm, a->id, a->type, a->data, a->len, a->code);
}

static void __ws_event(uint32_t owner, __ws_arg_t *a)
{
  js_vm_t *vm = __e.warm;
  if (vm == NULL || owner != __e.generation) {
    // the instance that opened the socket is gone
    return;
  }
  // a socket event is a stretch of its own: counted, and stopped at its deadline
  isere_request_metrics_t m;
  memset(&m, 0, sizeof(m));
  uint64_t start = platform_now_us();
  uint64_t deadline = start + __e.timeout_ms * 1000;
  __run_with(vm, NULL, &m, deadline, __deliver_ws, a);
  uint64_t now = platform_now_us();
  int timed_out = now >= deadline;
  isere_metrics_ws_handler(m.cpu_ns, now - start, timed_out);
  if (__after_run(vm)) {
    return;
  }
  if (timed_out && a->type != JS_WS_CLOSE) {
    // a listener that runs away loses its socket, not the server
    static const char reason[] = "handler timed out";
    isere_ws_close(a->id, WS_CLOSE_INTERNAL, reason, sizeof(reason) - 1);
  }
}

void isere_engine_ws_message(uint32_t owner, uint32_t id, int text, const uint8_t *data, size_t len)
{
  __ws_arg_t a = { id, text ? JS_WS_TEXT : JS_WS_BINARY, data, len, 0 };
  __ws_event(owner, &a);
}

void isere_engine_ws_closed(uint32_t owner, uint32_t id, int code, const char *reason, size_t reason_len)
{
  __ws_arg_t a = { id, JS_WS_CLOSE, (const uint8_t *)(reason != NULL ? reason : ""), reason != NULL ? reason_len : 0, code };
  __ws_event(owner, &a);
}

void isere_engine_gc(void)
{
  if (__e.warm != NULL) {
    js_vm_gc(__e.warm);
  }
}

size_t isere_engine_heap_used(void)
{
  return __e.warm != NULL ? js_vm_heap_used(__e.warm) : 0;
}

int isere_engine_init(void)
{
  memset(&__e, 0, sizeof(__e));
  uv__queue_init(&__e.inflight);
  uv__queue_init(&__e.timers);
  isere_timer_init(&__e.completed, __finalize_completed, NULL);

  __e.timeout_ms = ISERE_HANDLER_TIMEOUT_MS;
  const char *timeout = getenv("ISERE_HANDLER_TIMEOUT_MS");
  if (timeout != NULL && atol(timeout) > 0) {
    __e.timeout_ms = (uint64_t)atol(timeout);
  }

  const char *overrides = getenv("ISERE_CONFIG");
  if (overrides != NULL) {
    size_t len = 0;
    while (overrides[len] != '\0') len++;
    __e.overrides = isere_malloc(len + 1);
    if (__e.overrides != NULL) {
      memcpy(__e.overrides, overrides, len + 1);
      __e.overrides_len = len;
    }
  }

  uint32_t phases[ISERE_PHASE_COUNT] = { 0 };
  __e.warm = js_vm_new(phases);
  if (__e.warm == NULL) {
    return -1;
  }
  __e.generation = 1;
  isere_metrics_js_instance(1);
  for (int i = 0; i < ISERE_PHASE_COUNT; i++) {
    isere_metrics_mark_phase_boot((isere_phase_t)i, phases[i]);
  }
  for (uint32_t i = 0; i < isere_app.num_routes; i++) {
    if (isere_app.routes[i].kind == ISERE_ROUTE_JS) {
      isere_metrics_route_resident((int)i, js_vm_module_resident(__e.warm, isere_app.routes[i].module));
    }
  }
  return 0;
}

void isere_engine_deinit(void)
{
  isere_timer_stop(&__e.completed);
  // requests still in flight at shutdown are dropped without an answer
  while (!uv__queue_empty(&__e.inflight)) {
    js_request_t *st = uv__queue_data(uv__queue_head(&__e.inflight), js_request_t, node);
    if (!st->req->responded) {
      __fail(st->req, 503, "shutting down\n");
    }
    __finalize(st);
  }

  // open sockets are told the server is going away; their engine won't hear back
  isere_ws_close_owner(__e.generation, WS_CLOSE_GOING_AWAY);
  __e.generation = 0;

  if (__e.warm != NULL) {
    __clear_timers(__e.warm, 0);
    isere_fetch_cancel_vm(__e.warm);
    isere_socket_cancel_vm(__e.warm);
    uint32_t leftovers = js_vm_free(__e.warm);
    isere_metrics_js_leftover_objects(leftovers);
    isere_metrics_js_instance(0);
    __e.warm = NULL;
    if (leftovers > 0) {
      fprintf(stderr, "[js] %u objects were still alive when the runtime was freed\n", leftovers);
    }
  }

  isere_free(__e.overrides);
  __e.overrides = NULL;
}

const isere_app_module_t *isere_app_asset(const char *name, size_t name_len)
{
  for (uint32_t i = 0; i < isere_app.num_assets; i++) {
    const isere_app_module_t *a = &isere_app.assets[i];
    if (strlen(a->name) == name_len && memcmp(a->name, name, name_len) == 0) {
      return a;
    }
  }
  return NULL;
}

// ------------------------------------------------------------- for the bindings

static inline char __lower(char c)
{
  return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

static int __same_name(const char *buf, const http_header_t *a, const http_header_t *b)
{
  if (a->name.len != b->name.len) {
    return 0;
  }
  for (uint32_t i = 0; i < a->name.len; i++) {
    if (__lower(buf[a->name.off + i]) != __lower(buf[b->name.off + i])) {
      return 0;
    }
  }
  return 1;
}

isere_js_header_t *isere_js_request_headers(const isere_request_t *req, size_t *count)
{
  const char *buf = req->buf;
  const http_header_t *h = req->headers;
  size_t n = req->head->num_headers;
  *count = 0;
  if (n == 0) {
    return NULL;
  }

  size_t text = 0;
  for (size_t i = 0; i < n; i++) {
    text += h[i].name.len + h[i].value.len + 2;
  }
  isere_js_header_t *out = isere_malloc(n * sizeof(isere_js_header_t) + text);
  if (out == NULL) {
    *count = 1;
    return NULL;
  }
  char *t = (char *)(out + n);

  // a few dozen headers at most (the head is 8 KB), so comparing pairs is cheap
  size_t m = 0;
  for (size_t i = 0; i < n; i++) {
    int seen = 0;
    for (size_t k = 0; k < i && !seen; k++) {
      seen = __same_name(buf, &h[k], &h[i]);
    }
    if (seen) {
      continue;
    }
    out[m].name = t;
    out[m].name_len = h[i].name.len;
    for (uint32_t c = 0; c < h[i].name.len; c++) {
      *t++ = __lower(buf[h[i].name.off + c]);
    }
    out[m].value = t;
    memcpy(t, buf + h[i].value.off, h[i].value.len);
    t += h[i].value.len;
    for (size_t j = i + 1; j < n; j++) {
      if (__same_name(buf, &h[i], &h[j])) {
        *t++ = ',';
        *t++ = ' ';
        memcpy(t, buf + h[j].value.off, h[j].value.len);
        t += h[j].value.len;
      }
    }
    out[m].value_len = (size_t)(t - out[m].value);
    m++;
  }
  *count = m;
  return out;
}

static int __is_alpha(char c)
{
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

int isere_js_url_split(const char *s, size_t len, http_span_t parts[5])
{
  // as /^([a-zA-Z][a-zA-Z0-9+.-]*:)\/\/([^/?#]*)([^?#]*)(\?[^#]*)?(#.*)?$/
  size_t i = 0;
  if (len == 0 || !__is_alpha(s[0])) {
    return -1;
  }
  while (i < len && (__is_alpha(s[i]) || (s[i] >= '0' && s[i] <= '9') || s[i] == '+' || s[i] == '.' || s[i] == '-')) {
    i++;
  }
  if (i >= len || s[i] != ':' || i + 2 >= len || s[i + 1] != '/' || s[i + 2] != '/') {
    return -1;
  }
  parts[0].off = 0;
  parts[0].len = (uint32_t)(i + 1);
  i += 3;

  size_t start = i;
  while (i < len && s[i] != '/' && s[i] != '?' && s[i] != '#') i++;
  parts[1].off = (uint32_t)start;
  parts[1].len = (uint32_t)(i - start);

  start = i;
  while (i < len && s[i] != '?' && s[i] != '#') i++;
  parts[2].off = (uint32_t)start;
  parts[2].len = (uint32_t)(i - start);

  start = i;
  if (i < len && s[i] == '?') {
    while (i < len && s[i] != '#') i++;
  }
  parts[3].off = (uint32_t)start;
  parts[3].len = (uint32_t)(i - start);

  start = i;
  for (; i < len; i++) {
    // '.' in the regex doesn't match line terminators
    if (s[i] == '\n' || s[i] == '\r') {
      return -1;
    }
  }
  parts[4].off = (uint32_t)start;
  parts[4].len = (uint32_t)(len - start);
  return 0;
}

const char *isere_js_builtin_module(const char *name, size_t len, size_t *source_len)
{
  // connect(), shaped like Workers' but under isère's own name; the prelude builds it the
  // first time it is imported
  static const char sockets[] =
    "const s = isere._sockets();\nexport const connect = s.connect;\nexport const park = s.park;\nexport const unpark = s.unpark;\n";
  if (len == 13 && memcmp(name, "isere:sockets", 13) == 0) {
    *source_len = sizeof(sockets) - 1;
    return sockets;
  }
  return NULL;
}
