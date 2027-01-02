#ifndef ISERE_ENGINE_H_
#define ISERE_ENGINE_H_

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>
#include <stdint.h>

#include "app.h"
#include "request.h"
#include "metrics.h"
#include "loop.h"
#include "libuv/queue.h"

// ---------------------------------------------------------------------------
// What httpd sees: src/engine.c, the same for both engines.
//
// One engine instance for the whole process: index.js and everything it imports is
// evaluated once at boot, and each request is a fresh call into it. The instance is
// replaced only when JerryScript runs out of heap.

int isere_engine_init(void);
void isere_engine_deinit(void);
// starts an instance if there is none because the last one left no room for the next
void isere_engine_ensure(void);
// runs the garbage collector of the warm instance (for /__metrics?gc=1)
void isere_engine_gc(void);
// bytes the instance's engine holds on its heap
size_t isere_engine_heap_used(void);

// starts handling a request for index.js; the engine queues a response and calls
// isere_request_complete() later, or for a cron's run only req->ended(), which can be before
// this returns. Returns <0 if it could not start.
int isere_engine_dispatch(isere_request_t *req);

// ---------------------------------------------------------------------------
// What each engine binding provides (src/runtimes/<engine>/vm.c)

typedef struct js_vm js_vm_t;

// a stored reference to a JS function, owned by the binding
typedef void *js_ref_t;

// a new instance with the prelude and index.js (and what it imports) loaded
js_vm_t *js_vm_new(uint32_t phase_us[ISERE_PHASE_COUNT]);
// returns the number of objects still alive when the runtime was freed (QuickJS)
uint32_t js_vm_free(js_vm_t *vm);
// heap a module instance keeps, measured while loading it
size_t js_vm_module_resident(js_vm_t *vm, int module);

// an instance the engine had to abandon (JerryScript ran out of its heap); src/engine.c
// fails its requests and replaces it
int js_vm_dead(js_vm_t *vm);

void js_vm_enter(js_vm_t *vm);
void js_vm_leave(js_vm_t *vm);

// builds the request object and calls the module's handler through the prelude
int js_vm_dispatch(js_vm_t *vm, isere_request_t *req);
// calls the handler's scheduled() through the prelude, for a cron's run
int js_vm_scheduled(js_vm_t *vm, isere_request_t *req);
// runs one pending promise job: 1 if one ran, 0 if none was pending, <0 on a fatal error
int js_vm_run_job(js_vm_t *vm);
int js_vm_call(js_vm_t *vm, js_ref_t fn);
void js_vm_release(js_vm_t *vm, js_ref_t fn);
void js_vm_gc(js_vm_t *vm);
// bytes the engine holds (QuickJS: its allocations; JerryScript: used part of its arena)
size_t js_vm_heap_used(js_vm_t *vm);

// a WebSocket event for the prelude's socket with this id: a text or binary
// message (data), or the socket's close (data: the reason, code: its code)
#define JS_WS_TEXT   0
#define JS_WS_BINARY 1
#define JS_WS_CLOSE  2
int js_vm_ws_event(js_vm_t *vm, uint32_t id, int type, const uint8_t *data, size_t len, int code);

struct isere_fetch_result_s;
// hands a finished fetch (or its error) to the JS callback `fn`
void js_vm_fetch_done(js_vm_t *vm, js_ref_t fn, const struct isere_fetch_result_s *result);

// calls `fn` with an operation's result: (error) when error is set, else () for
// JS_CB_NONE, (undefined, Uint8Array of data) for JS_CB_BYTES, (undefined, null) for JS_CB_END
#define JS_CB_NONE  0
#define JS_CB_BYTES 1
#define JS_CB_END   2
void js_vm_callback(js_vm_t *vm, js_ref_t fn, const char *error, const uint8_t *data, size_t len, int kind);

// ---------------------------------------------------------------------------
// What src/engine.c provides to the bindings' natives

typedef struct {
  uint32_t id;
  js_vm_t *vm;
  uint32_t request_id;    // 0 when not started by a request
  js_ref_t fn;
  uint64_t interval_ms;   // 0 for setTimeout
  isere_timer_t timer;
  struct uv__queue node;
} js_timer_t;

uint32_t isere_js_set_timer(js_vm_t *vm, js_ref_t fn, uint64_t delay_ms, int repeat);
void isere_js_clear_timer(js_vm_t *vm, uint32_t id);

// the request whose code is running now, or NULL
isere_request_t *isere_js_current_request(void);
uint32_t isere_js_job_owner(void);
void isere_js_job_enter(uint32_t owner);
void isere_js_job_leave(void);
// looks up a request that is still waiting for its response
isere_request_t *isere_js_find_request(uint32_t id);

// a cron's run is over: scheduled() and what it gave to waitUntil() have settled
void isere_js_run_ended(uint32_t id, int ok);

// polled by the bindings' interrupt handlers: stop the running script
int isere_js_should_interrupt(void);

// whether the prelude's parts are compiled on first use (ISERE_JS_LAZY, default on)
int isere_js_lazy(void);
// a prelude part by name, or NULL
const isere_app_module_t *isere_js_prelude_part(const char *name, size_t len);

// the app's config (JSON) and the overrides from ISERE_CONFIG (JSON or empty)
const char *isere_js_config(size_t *len);
const char *isere_js_config_overrides(size_t *len);

// console output from JS
void isere_js_log(int level, const char *msg, size_t len);

// runs `fn` (js_vm_callback) for the request that is waiting on it, as a fetch result
// is run, and releases it (src/socket.c)
void isere_engine_callback(js_vm_t *vm, uint32_t request_id, js_ref_t fn, const char *error,
  const uint8_t *data, size_t len, int kind);

// A request's headers the way the prelude's Headers holds them: names lower-cased,
// a repeated name merged into one value joined with ", " in the order sent. Returns a
// block (isere_free it) with *count of them, the strings inside the same block; NULL
// with *count 0 when there are none, NULL with *count 1 when out of memory.
typedef struct {
  const char *name;
  size_t name_len;
  const char *value;
  size_t value_len;
} isere_js_header_t;
isere_js_header_t *isere_js_request_headers(const isere_request_t *req, size_t *count);

// The source of a module isère provides rather than the app ('isere:sockets'), or NULL; a module importing it by that name gets it.
const char *isere_js_builtin_module(const char *name, size_t len, size_t *source_len);

// Splits an absolute URL, scheme://authority path ?query #fragment, for the prelude's
// URL. parts: scheme with its ':', authority, path, query with its '?', fragment with
// its '#' (each may be empty except the scheme). Returns 0, or -1 if it isn't one.
int isere_js_url_split(const char *s, size_t len, http_span_t parts[5]);

// calibration helpers (criterion 6)
void isere_js_spin(double ms);
void isere_js_alloc(size_t bytes);

#ifdef __cplusplus
}
#endif

#endif /* ISERE_ENGINE_H_ */
