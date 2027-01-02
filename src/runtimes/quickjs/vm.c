// QuickJS (quickjs-ng) binding: the natives behind src/prelude.js, module loading
// from the app bundle, and the instance lifecycle used by src/engine.c.

#include "engine.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "quickjs.h"

#include "app.h"
#include "crypto.h"
#include "fetch.h"
#include "pg.h"
#include "socket.h"
#include "mem.h"
#include "platform.h"
#include "ws.h"

#ifndef ISERE_JS_STACK_SIZE
#define ISERE_JS_STACK_SIZE (96 * 1024)
#endif

struct js_vm {
  JSRuntime *rt;
  JSContext *ctx;
  JSValue dispatch;
  JSValue ws_dispatch;  // __isere_dispatch.ws: socket events
  JSValue scheduled;    // __isere_dispatch.scheduled: crons
  size_t *resident;     // per app module, measured while loading it
  size_t gc_limit;      // the JS heap at which garbage is collected, at the latest
};

typedef struct {
  JSValue value;
} qjs_ref_t;


// ------------------------------------------------------------------ memory

static void *__js_calloc(void *opaque, size_t count, size_t size)
{
  return isere_calloc(count, size);
}

static void *__js_malloc(void *opaque, size_t size)
{
  return isere_malloc(size);
}

static void __js_free(void *opaque, void *ptr)
{
  isere_free(ptr);
}

static void *__js_realloc(void *opaque, void *ptr, size_t size)
{
  return isere_realloc(ptr, size);
}

static size_t __js_usable_size(const void *ptr)
{
  return isere_malloc_usable_size(ptr);
}

static const JSMallocFunctions __mf = {
  __js_calloc,
  __js_malloc,
  __js_free,
  __js_realloc,
  __js_usable_size,
};

// ------------------------------------------------------------------ errors

static void __dump_exception(JSContext *ctx, const char *where)
{
  JSValue exc = JS_GetException(ctx);
  const char *msg = JS_ToCString(ctx, exc);
  JSValue stack = JS_IsError(exc) ? JS_GetPropertyStr(ctx, exc, "stack") : JS_UNDEFINED;
  const char *st = JS_IsString(stack) ? JS_ToCString(ctx, stack) : NULL;
  fprintf(stderr, "[js:error] %s: %s\n%s", where, msg != NULL ? msg : "(unknown)", st != NULL ? st : "");
  fflush(stderr);
  if (st != NULL) JS_FreeCString(ctx, st);
  if (msg != NULL) JS_FreeCString(ctx, msg);
  JS_FreeValue(ctx, stack);
  JS_FreeValue(ctx, exc);
}

static int __interrupt(JSRuntime *rt, void *opaque)
{
  return isere_js_should_interrupt();
}

// ------------------------------------------------------------------ modules

static int __find_module(const char *name)
{
  for (uint32_t i = 0; i < isere_app.num_modules; i++) {
    if (strcmp(isere_app.modules[i].name, name) == 0) {
      return (int)i;
    }
  }
  return -1;
}

static char *__normalize(JSContext *ctx, const char *base, const char *name, void *opaque)
{
  // app modules live in one flat namespace: "./jwt.js" and "jwt.js" are the same module
  while (name[0] == '.' && name[1] == '/') {
    name += 2;
  }
  return js_strdup(ctx, name);
}

static JSValue __compile_module(JSContext *ctx, int index)
{
  const isere_app_module_t *m = &isere_app.modules[index];
  return JS_Eval(ctx, m->source, m->source_len, m->name, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
}

static JSModuleDef *__load_module(JSContext *ctx, const char *name, void *opaque)
{
  int index = __find_module(name);
  size_t builtin_len = 0;
  const char *builtin = index < 0 ? isere_js_builtin_module(name, strlen(name), &builtin_len) : NULL;
  if (index < 0 && builtin == NULL) {
    JS_ThrowReferenceError(ctx, "module '%s' is not in the app", name);
    return NULL;
  }

  JSValue fn = builtin != NULL
    ? JS_Eval(ctx, builtin, builtin_len, name, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY)
    : __compile_module(ctx, index);
  if (JS_IsException(fn)) {
    return NULL;
  }
  JSModuleDef *def = JS_VALUE_GET_PTR(fn);
  JS_FreeValue(ctx, fn);
  return def;
}

// ------------------------------------------------------------------ natives

static js_vm_t *__vm(JSContext *ctx)
{
  return (js_vm_t *)JS_GetContextOpaque(ctx);
}

static js_ref_t __ref(JSValueConst v, JSContext *ctx)
{
  qjs_ref_t *ref = isere_malloc(sizeof(qjs_ref_t));
  if (ref != NULL) {
    ref->value = JS_DupValue(ctx, v);
  }
  return ref;
}

static JSValue __n_log(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  int32_t level = 0;
  JS_ToInt32(ctx, &level, argv[0]);
  size_t len = 0;
  const char *msg = JS_ToCStringLen(ctx, &len, argv[1]);
  if (msg != NULL) {
    isere_js_log(level, msg, len);
    JS_FreeCString(ctx, msg);
  }
  return JS_UNDEFINED;
}

static JSValue __n_set_timer(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  double delay = 0;
  if (!JS_IsFunction(ctx, argv[0])) {
    return JS_ThrowTypeError(ctx, "callback is not a function");
  }
  JS_ToFloat64(ctx, &delay, argv[1]);
  js_ref_t fn = __ref(argv[0], ctx);
  if (fn == NULL) {
    return JS_ThrowOutOfMemory(ctx);
  }
  uint32_t id = isere_js_set_timer(__vm(ctx), fn, delay > 0 ? (uint64_t)delay : 0, JS_ToBool(ctx, argv[2]));
  if (id == 0) {
    return JS_ThrowInternalError(ctx, "could not create timer");
  }
  return JS_NewUint32(ctx, id);
}

static JSValue __n_clear_timer(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  uint32_t id = 0;
  if (JS_ToUint32(ctx, &id, argv[0]) == 0) {
    isere_js_clear_timer(__vm(ctx), id);
  }
  return JS_UNDEFINED;
}

static JSValue __n_now(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  return JS_NewFloat64(ctx, (double)platform_now_us() / 1000.0);
}

static JSValue __n_utf8_encode(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  size_t len = 0;
  const char *s = JS_ToCStringLen(ctx, &len, argv[0]);
  if (s == NULL) {
    return JS_EXCEPTION;
  }
  JSValue out = JS_NewUint8ArrayCopy(ctx, (const uint8_t *)s, len);
  JS_FreeCString(ctx, s);
  return out;
}

static JSValue __n_utf8_decode(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  size_t len = 0;
  uint8_t *p = JS_GetUint8Array(ctx, &len, argv[0]);
  if (p == NULL) {
    return JS_EXCEPTION;
  }
  return JS_NewStringLen(ctx, (const char *)p, len);
}

static JSValue __n_base64(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv, int decode)
{
  size_t len = 0;
  const char *in = JS_ToCStringLen(ctx, &len, argv[0]);
  if (in == NULL) {
    return JS_EXCEPTION;
  }
  size_t cap = decode ? len * 2 + 4 : len * 2 + 8;
  char *out = isere_malloc(cap);
  if (out == NULL) {
    JS_FreeCString(ctx, in);
    return JS_ThrowOutOfMemory(ctx);
  }
  int n = decode ? isere_atob_utf8(in, len, out, cap) : isere_btoa_utf8(in, len, out, cap);
  JS_FreeCString(ctx, in);
  JSValue r = n < 0 ? JS_ThrowTypeError(ctx, "InvalidCharacterError") : JS_NewStringLen(ctx, out, (size_t)n);
  isere_free(out);
  return r;
}

static JSValue __n_atob(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  return __n_base64(ctx, this_val, argc, argv, 1);
}

static JSValue __n_btoa(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  return __n_base64(ctx, this_val, argc, argv, 0);
}

// compiles a prelude part (src/prelude/<name>.js) and returns its factory function
static JSValue __n_part(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  size_t len = 0;
  const char *name = JS_ToCStringLen(ctx, &len, argv[0]);
  if (name == NULL) {
    return JS_EXCEPTION;
  }
  const isere_app_module_t *part = isere_js_prelude_part(name, len);
  JS_FreeCString(ctx, name);
  if (part == NULL) {
    return JS_ThrowReferenceError(ctx, "no such prelude part");
  }
  size_t index = (size_t)(part - isere_app.prelude_parts);

  JSValue fn = JS_Eval(ctx, part->source, part->source_len, part->name, JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
  if (JS_IsException(fn)) {
    return fn;
  }
  return JS_EvalFunction(ctx, fn);
}

static JSValue __n_respond(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  uint32_t id = 0;
  int32_t status = 500;
  JS_ToUint32(ctx, &id, argv[0]);
  JS_ToInt32(ctx, &status, argv[1]);

  isere_request_t *req = isere_js_find_request(id);
  if (req == NULL || req->responded) {
    // the request timed out or was already answered
    return JS_FALSE;
  }

  // 101 with a WebSocketPair: the connection becomes the pair's server end
  int upgrade = status == 101 && argc > 4 && JS_ToBool(ctx, argv[4]);
  if (status == 101 && !upgrade) {
    status = 500;
  }
  if (upgrade) {
    if (isere_response_upgrade(req, isere_engine_generation()) < 0) {
      return JS_FALSE;
    }
  } else {
    isere_response_start(req, status);
  }

  int64_t n = 0;
  JS_GetLength(ctx, argv[2], &n);
  for (int64_t i = 0; i + 1 < n; i += 2) {
    JSValue name = JS_GetPropertyUint32(ctx, argv[2], (uint32_t)i);
    JSValue value = JS_GetPropertyUint32(ctx, argv[2], (uint32_t)i + 1);
    size_t name_len = 0, value_len = 0;
    const char *name_s = JS_ToCStringLen(ctx, &name_len, name);
    const char *value_s = JS_ToCStringLen(ctx, &value_len, value);
    if (name_s != NULL && value_s != NULL) {
      isere_response_header(req, name_s, name_len, value_s, value_len);
    }
    if (name_s != NULL) JS_FreeCString(ctx, name_s);
    if (value_s != NULL) JS_FreeCString(ctx, value_s);
    JS_FreeValue(ctx, name);
    JS_FreeValue(ctx, value);
  }

  if (upgrade) {
    isere_response_upgrade_end(req);
    return JS_TRUE;
  }
  if (JS_IsString(argv[3])) {
    size_t len = 0;
    const char *body = JS_ToCStringLen(ctx, &len, argv[3]);
    isere_response_finish(req, body, body != NULL ? len : 0);
    if (body != NULL) JS_FreeCString(ctx, body);
  } else if (JS_IsObject(argv[3])) {
    size_t len = 0;
    uint8_t *body = JS_GetUint8Array(ctx, &len, argv[3]);
    if (body == NULL) {
      JS_FreeValue(ctx, JS_GetException(ctx));
    }
    isere_response_finish(req, (const char *)body, body != NULL ? len : 0);
  } else {
    isere_response_finish(req, NULL, 0);
  }
  return JS_TRUE;
}

static JSValue __n_run_ended(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  uint32_t id = 0;
  JS_ToUint32(ctx, &id, argv[0]);
  isere_js_run_ended(id, JS_ToBool(ctx, argv[1]));
  return JS_UNDEFINED;
}

// wsSend(id, data, isText): data is a string (text) or a Uint8Array; false if the socket is gone
static JSValue __n_ws_send(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  uint32_t id = 0;
  JS_ToUint32(ctx, &id, argv[0]);
  int r = -1;
  if (JS_IsString(argv[1])) {
    size_t len = 0;
    const char *s = JS_ToCStringLen(ctx, &len, argv[1]);
    if (s == NULL) {
      return JS_EXCEPTION;
    }
    r = isere_ws_send(id, 1, (const uint8_t *)s, len);
    JS_FreeCString(ctx, s);
  } else {
    size_t len = 0;
    uint8_t *p = JS_GetUint8Array(ctx, &len, argv[1]);
    if (p == NULL) {
      return JS_EXCEPTION;
    }
    r = isere_ws_send(id, 0, p, len);
  }
  return JS_NewBool(ctx, r == 0);
}

// wsClose(id, code, reason)
static JSValue __n_ws_close(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  uint32_t id = 0;
  int32_t code = WS_CLOSE_NORMAL;
  JS_ToUint32(ctx, &id, argv[0]);
  JS_ToInt32(ctx, &code, argv[1]);
  size_t len = 0;
  const char *reason = JS_ToCStringLen(ctx, &len, argv[2]);
  if (reason == NULL) {
    return JS_EXCEPTION;
  }
  isere_ws_close(id, code, reason, len);
  JS_FreeCString(ctx, reason);
  return JS_UNDEFINED;
}

static JSValue __n_verify(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  const char *kind = JS_ToCString(ctx, argv[0]);
  const char *hash = JS_ToCString(ctx, argv[1]);
  size_t a_len = 0, b_len = 0, sig_len = 0, data_len = 0;
  const char *a = JS_ToCStringLen(ctx, &a_len, argv[2]);
  const char *b = JS_ToCStringLen(ctx, &b_len, argv[3]);
  uint8_t *sig = JS_GetUint8Array(ctx, &sig_len, argv[4]);
  uint8_t *data = JS_GetUint8Array(ctx, &data_len, argv[5]);

  JSValue result;
  if (kind == NULL || hash == NULL || a == NULL || b == NULL || sig == NULL || data == NULL) {
    result = JS_EXCEPTION;
  } else {
    const char *error = NULL;
    int r = isere_crypto_verify(kind[0] == 'R' ? ISERE_KEY_RSA : ISERE_KEY_EC_P256, atoi(hash + 4),
      a, a_len, b, b_len, sig, sig_len, data, data_len, &error);
    result = r < 0 ? JS_ThrowTypeError(ctx, "%s", error != NULL ? error : "verify failed") : JS_NewBool(ctx, r == 1);
  }

  if (kind != NULL) JS_FreeCString(ctx, kind);
  if (hash != NULL) JS_FreeCString(ctx, hash);
  if (a != NULL) JS_FreeCString(ctx, a);
  if (b != NULL) JS_FreeCString(ctx, b);
  return result;
}

static JSValue __n_digest(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  const char *hash = JS_ToCString(ctx, argv[0]);
  size_t len = 0;
  uint8_t *data = JS_GetUint8Array(ctx, &len, argv[1]);
  if (hash == NULL || data == NULL) {
    if (hash != NULL) JS_FreeCString(ctx, hash);
    return JS_EXCEPTION;
  }
  uint8_t out[64];
  int n = isere_crypto_digest(atoi(hash + 4), data, len, out);
  JS_FreeCString(ctx, hash);
  if (n < 0) {
    return JS_ThrowTypeError(ctx, "digest failed");
  }
  return JS_NewUint8ArrayCopy(ctx, out, (size_t)n);
}

// a Uint8Array's bytes; an empty one may have no buffer, which is not an error
static uint8_t *__u8(JSContext *ctx, size_t *len, JSValueConst v)
{
  uint8_t *p = JS_GetUint8Array(ctx, len, v);
  if (p == NULL && !JS_HasException(ctx)) {
    *len = 0;
    return (uint8_t *)"";
  }
  return p;
}

static JSValue __n_hmac(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  const char *hash = JS_ToCString(ctx, argv[0]);
  size_t key_len = 0, len = 0;
  uint8_t *key = hash != NULL ? __u8(ctx, &key_len, argv[1]) : NULL;
  uint8_t *data = key != NULL ? __u8(ctx, &len, argv[2]) : NULL;
  if (data == NULL) {
    if (hash != NULL) JS_FreeCString(ctx, hash);
    return JS_EXCEPTION;
  }
  uint8_t out[64];
  int n = isere_crypto_hmac(atoi(hash + 4), key, key_len, data, len, out);
  JS_FreeCString(ctx, hash);
  if (n < 0) {
    return JS_ThrowTypeError(ctx, "hmac failed");
  }
  return JS_NewUint8ArrayCopy(ctx, out, (size_t)n);
}

static JSValue __n_pbkdf2(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  uint32_t iterations = 0, bytes = 0;
  if (JS_ToUint32(ctx, &iterations, argv[3]) < 0 || JS_ToUint32(ctx, &bytes, argv[4]) < 0) {
    return JS_EXCEPTION;
  }
  const char *hash = JS_ToCString(ctx, argv[0]);
  size_t password_len = 0, salt_len = 0;
  uint8_t *password = hash != NULL ? __u8(ctx, &password_len, argv[1]) : NULL;
  uint8_t *salt = password != NULL ? __u8(ctx, &salt_len, argv[2]) : NULL;
  if (salt == NULL) {
    if (hash != NULL) JS_FreeCString(ctx, hash);
    return JS_EXCEPTION;
  }
  uint8_t *out = bytes > 0 ? js_malloc(ctx, bytes) : NULL;
  if (out == NULL) {
    JS_FreeCString(ctx, hash);
    return bytes > 0 ? JS_EXCEPTION : JS_ThrowRangeError(ctx, "pbkdf2: no bytes asked for");
  }
  int r = isere_crypto_pbkdf2(atoi(hash + 4), password, password_len, salt, salt_len, iterations, out, bytes);
  JS_FreeCString(ctx, hash);
  JSValue result = r < 0 ? JS_ThrowTypeError(ctx, "pbkdf2 failed") : JS_NewUint8ArrayCopy(ctx, out, bytes);
  js_free(ctx, out);
  return result;
}

// a request's body, read from the receive buffer (valid until its response is sent):
// kind 0 as text, 1 as bytes
static JSValue __n_request_body(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  uint32_t id = 0, kind = 0;
  if (JS_ToUint32(ctx, &id, argv[0]) < 0 || JS_ToUint32(ctx, &kind, argv[1]) < 0) {
    return JS_EXCEPTION;
  }
  isere_request_t *req = isere_js_find_request(id);
  if (req == NULL || req->responded) {
    return JS_ThrowTypeError(ctx, "the request's body is gone: its response was sent");
  }
  const char *body = req->buf + req->body.off;
  return kind == 0 ? JS_NewStringLen(ctx, body, req->body.len)
    : JS_NewUint8ArrayCopy(ctx, (const uint8_t *)body, req->body.len);
}

// sockets (src/socket.c), for src/prelude/sockets.js
static JSValue __n_socket_open(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  uint32_t port = 0;
  if (JS_ToUint32(ctx, &port, argv[1]) < 0) {
    return JS_EXCEPTION;
  }
  if (port < 1 || port > 65535 || !JS_IsFunction(ctx, argv[3])) {
    return JS_ThrowTypeError(ctx, "connect: bad arguments");
  }
  const char *host = JS_ToCString(ctx, argv[0]);
  if (host == NULL) {
    return JS_EXCEPTION;
  }
  js_ref_t fn = __ref(argv[3], ctx);
  if (fn == NULL) {
    JS_FreeCString(ctx, host);
    return JS_ThrowOutOfMemory(ctx);
  }
  const char *error = NULL;
  uint32_t id = isere_socket_open(__vm(ctx), host, (uint16_t)port, JS_ToBool(ctx, argv[2]), fn, &error);
  JS_FreeCString(ctx, host);
  return id == 0 ? JS_ThrowTypeError(ctx, "%s", error) : JS_NewUint32(ctx, id);
}

static JSValue __n_socket_write(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  uint32_t id = 0;
  if (JS_ToUint32(ctx, &id, argv[0]) < 0) {
    return JS_EXCEPTION;
  }
  size_t len = 0;
  uint8_t *data = __u8(ctx, &len, argv[1]);
  if (data == NULL) {
    return JS_EXCEPTION;
  }
  if (!JS_IsFunction(ctx, argv[2])) {
    return JS_ThrowTypeError(ctx, "write: bad arguments");
  }
  js_ref_t fn = __ref(argv[2], ctx);
  if (fn == NULL) {
    return JS_ThrowOutOfMemory(ctx);
  }
  const char *error = NULL;
  int r = isere_socket_write(__vm(ctx), id, data, len, fn, &error);
  return r < 0 ? JS_ThrowTypeError(ctx, "%s", error) : JS_NewBool(ctx, r == 1);
}

static JSValue __n_socket_read(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  uint32_t id = 0;
  if (JS_ToUint32(ctx, &id, argv[0]) < 0) {
    return JS_EXCEPTION;
  }
  if (!JS_IsFunction(ctx, argv[1])) {
    return JS_ThrowTypeError(ctx, "read: bad arguments");
  }
  js_ref_t fn = __ref(argv[1], ctx);
  if (fn == NULL) {
    return JS_ThrowOutOfMemory(ctx);
  }
  const uint8_t *data = NULL;
  const char *error = NULL;
  int n = isere_socket_read(__vm(ctx), id, fn, &data, &error);
  if (n == ISERE_SOCKET_PENDING) return JS_UNDEFINED;
  if (n < 0) return JS_ThrowTypeError(ctx, "%s", error);
  return n == 0 ? JS_NULL : JS_NewUint8ArrayCopy(ctx, data, (size_t)n);
}

static JSValue __n_socket_start_tls(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  uint32_t id = 0;
  if (JS_ToUint32(ctx, &id, argv[0]) < 0) {
    return JS_EXCEPTION;
  }
  if (!JS_IsFunction(ctx, argv[2])) {
    return JS_ThrowTypeError(ctx, "startTls: bad arguments");
  }
  const char *host = JS_ToCString(ctx, argv[1]);
  if (host == NULL) {
    return JS_EXCEPTION;
  }
  js_ref_t fn = __ref(argv[2], ctx);
  if (fn == NULL) {
    JS_FreeCString(ctx, host);
    return JS_ThrowOutOfMemory(ctx);
  }
  // the 4th argument: true to skip checking that the certificate names host
  int any_name = argc > 3 && JS_ToBool(ctx, argv[3]) > 0;
  const char *error = NULL;
  int r = isere_socket_start_tls(__vm(ctx), id, host, any_name, fn, &error);
  JS_FreeCString(ctx, host);
  return r < 0 ? JS_ThrowTypeError(ctx, "%s", error) : JS_UNDEFINED;
}

static JSValue __n_socket_park(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  uint32_t id = 0, idle_ms = 0;
  if (JS_ToUint32(ctx, &id, argv[0]) < 0 || JS_ToUint32(ctx, &idle_ms, argv[2]) < 0) {
    return JS_EXCEPTION;
  }
  size_t len = 0;
  const char *key = JS_ToCStringLen(ctx, &len, argv[1]);
  if (key == NULL) {
    return JS_EXCEPTION;
  }
  const char *error = NULL;
  int r = isere_socket_park(__vm(ctx), id, key, len, idle_ms, &error);
  JS_FreeCString(ctx, key);
  return r < 0 ? JS_ThrowTypeError(ctx, "%s", error) : JS_UNDEFINED;
}

static JSValue __n_socket_unpark(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  size_t len = 0;
  const char *key = JS_ToCStringLen(ctx, &len, argv[0]);
  if (key == NULL) {
    return JS_EXCEPTION;
  }
  uint32_t id = isere_socket_unpark(__vm(ctx), key, len);
  JS_FreeCString(ctx, key);
  return JS_NewUint32(ctx, id);
}

static JSValue __n_socket_close(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  uint32_t id = 0;
  if (JS_ToUint32(ctx, &id, argv[0]) < 0) {
    return JS_EXCEPTION;
  }
  isere_socket_close(id);
  return JS_UNDEFINED;
}

static JSValue __n_url_split(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  size_t len = 0;
  const char *s = JS_ToCStringLen(ctx, &len, argv[0]);
  if (s == NULL) {
    return JS_EXCEPTION;
  }
  http_span_t parts[5];
  JSValue result;
  if (isere_js_url_split(s, len, parts) < 0) {
    result = JS_NULL;
  } else {
    char scheme[64];
    size_t n = parts[0].len < sizeof(scheme) ? parts[0].len : sizeof(scheme);
    for (size_t i = 0; i < n; i++) {
      scheme[i] = (s[i] >= 'A' && s[i] <= 'Z') ? (char)(s[i] - 'A' + 'a') : s[i];
    }
    result = JS_NewArray(ctx);
    JS_SetPropertyUint32(ctx, result, 0, parts[0].len <= sizeof(scheme)
      ? JS_NewStringLen(ctx, scheme, n) : JS_NewStringLen(ctx, s, parts[0].len));
    for (uint32_t i = 1; i < 5; i++) {
      JS_SetPropertyUint32(ctx, result, i, JS_NewStringLen(ctx, s + parts[i].off, parts[i].len));
    }
  }
  JS_FreeCString(ctx, s);
  return result;
}

static JSValue __n_random_fill(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  size_t len = 0;
  uint8_t *p = JS_GetUint8Array(ctx, &len, argv[0]);
  if (p == NULL) {
    return JS_EXCEPTION;
  }
  if (len > 65536) {
    return JS_ThrowRangeError(ctx, "getRandomValues: more than 65536 bytes");
  }
  if (isere_crypto_random(p, len) < 0) {
    return JS_ThrowInternalError(ctx, "no randomness available");
  }
  return JS_UNDEFINED;
}

static JSValue __n_fetch(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  isere_fetch_request_t r;
  memset(&r, 0, sizeof(r));
  JSValue result = JS_UNDEFINED;

  if (!JS_IsFunction(ctx, argv[4])) {
    return JS_ThrowTypeError(ctx, "callback is not a function");
  }

  r.method = JS_ToCStringLen(ctx, &r.method_len, argv[0]);
  r.url = JS_ToCStringLen(ctx, &r.url_len, argv[1]);

  int64_t n = 0;
  JS_GetLength(ctx, argv[2], &n);
  size_t count = (size_t)(n / 2);
  const char **names = isere_calloc(count + 1, sizeof(char *));
  const char **values = isere_calloc(count + 1, sizeof(char *));
  size_t *name_lens = isere_calloc(count + 1, sizeof(size_t));
  size_t *value_lens = isere_calloc(count + 1, sizeof(size_t));

  if (r.method == NULL || r.url == NULL || names == NULL || values == NULL || name_lens == NULL || value_lens == NULL) {
    result = JS_ThrowOutOfMemory(ctx);
    goto done;
  }

  for (size_t i = 0; i < count; i++) {
    JSValue name = JS_GetPropertyUint32(ctx, argv[2], (uint32_t)(2 * i));
    JSValue value = JS_GetPropertyUint32(ctx, argv[2], (uint32_t)(2 * i + 1));
    names[i] = JS_ToCStringLen(ctx, &name_lens[i], name);
    values[i] = JS_ToCStringLen(ctx, &value_lens[i], value);
    JS_FreeValue(ctx, name);
    JS_FreeValue(ctx, value);
  }
  r.header_names = names;
  r.header_name_lens = name_lens;
  r.header_values = values;
  r.header_value_lens = value_lens;
  r.num_headers = count;

  const char *body_s = NULL;
  if (JS_IsString(argv[3])) {
    body_s = JS_ToCStringLen(ctx, &r.body_len, argv[3]);
    r.body = body_s;
  } else if (JS_IsObject(argv[3])) {
    r.body = (const char *)JS_GetUint8Array(ctx, &r.body_len, argv[3]);
  }

  js_ref_t fn = __ref(argv[4], ctx);
  if (fn == NULL || isere_fetch_start(__vm(ctx), &r, fn) < 0) {
    result = JS_ThrowTypeError(ctx, "fetch could not start");
  }
  if (body_s != NULL) JS_FreeCString(ctx, body_s);

done:
  for (size_t i = 0; names != NULL && values != NULL && i < count; i++) {
    if (names[i] != NULL) JS_FreeCString(ctx, names[i]);
    if (values[i] != NULL) JS_FreeCString(ctx, values[i]);
  }
  isere_free(names);
  isere_free(values);
  isere_free(name_lens);
  isere_free(value_lens);
  if (r.method != NULL) JS_FreeCString(ctx, r.method);
  if (r.url != NULL) JS_FreeCString(ctx, r.url);
  return result;
}

static JSValue __n_spin(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  double ms = 0;
  JS_ToFloat64(ctx, &ms, argv[0]);
  isere_js_spin(ms);
  return JS_UNDEFINED;
}

static JSValue __n_alloc(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  double bytes = 0;
  JS_ToFloat64(ctx, &bytes, argv[0]);
  if (bytes > 0) {
    // through the engine's allocator, like any allocation a handler makes
    void *p = js_malloc(ctx, (size_t)bytes);
    if (p == NULL) {
      return JS_EXCEPTION;
    }
    memset(p, 1, (size_t)bytes);
    js_free(ctx, p);
  }
  return JS_UNDEFINED;
}

// isere.asset(): the size of an app asset, or -1
static JSValue __n_asset_size(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  size_t len = 0;
  const char *name = JS_ToCStringLen(ctx, &len, argv[0]);
  if (name == NULL) {
    return JS_EXCEPTION;
  }
  const isere_app_module_t *a = isere_app_asset(name, len);
  JS_FreeCString(ctx, name);
  return JS_NewFloat64(ctx, a != NULL ? (double)a->source_len : -1.0);
}

// isere.asset().read(): a copy of [offset, offset + length) of an asset, as a Uint8Array
static JSValue __n_asset_read(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  size_t len = 0;
  const char *name = JS_ToCStringLen(ctx, &len, argv[0]);
  if (name == NULL) {
    return JS_EXCEPTION;
  }
  const isere_app_module_t *a = isere_app_asset(name, len);
  JS_FreeCString(ctx, name);
  double offset = 0, length = 0;
  if (argc > 1 && JS_ToFloat64(ctx, &offset, argv[1]) < 0) return JS_EXCEPTION;
  if (argc > 2 && JS_ToFloat64(ctx, &length, argv[2]) < 0) return JS_EXCEPTION;
  if (a == NULL || !(offset >= 0) || !(length >= 0) || offset + length > (double)a->source_len) {
    return JS_ThrowRangeError(ctx, "asset read out of range");
  }
  return JS_NewUint8ArrayCopy(ctx, (const uint8_t *)a->source + (size_t)offset, (size_t)length);
}

// ------------------------------------------------------------------ Postgres (include/pg.h)

static JSValue __pg_error(JSContext *ctx, const char *error)
{
  return JS_ThrowTypeError(ctx, "%s", error);
}

// what was written, as a Uint8Array
static JSValue __pg_written(JSContext *ctx, isere_pg_writer_t *w)
{
  JSValue out = w->error != NULL ? __pg_error(ctx, w->error) : JS_NewUint8ArrayCopy(ctx, w->b, w->len);
  isere_free(w->b);
  return out;
}

static void __pg_put_string(JSContext *ctx, isere_pg_writer_t *w, JSValueConst v)
{
  size_t len = 0;
  const char *s = JS_ToCStringLen(ctx, &len, v);
  if (s == NULL) {
    w->error = "not a string";
    return;
  }
  isere_pg_string(w, s, len);
  JS_FreeCString(ctx, s);
}

static uint32_t __pg_u32(JSContext *ctx, JSValue v)       // frees v
{
  uint32_t n = 0;
  JS_ToUint32(ctx, &n, v);
  JS_FreeValue(ctx, v);
  return n;
}

static uint32_t __pg_length(JSContext *ctx, JSValueConst array)
{
  return __pg_u32(ctx, JS_GetPropertyStr(ctx, array, "length"));
}

static JSValue __pg_message(JSContext *ctx, int argc, JSValueConst *argv)
{
  isere_pg_writer_t w = { 0 };
  isere_pg_begin(&w, (char)__pg_u32(ctx, JS_DupValue(ctx, argv[1])));
  for (int i = 2; i < argc; i++) {
    if (JS_IsNumber(argv[i])) {
      isere_pg_int32(&w, __pg_u32(ctx, JS_DupValue(ctx, argv[i])));
    } else if (JS_IsObject(argv[i])) {
      size_t len = 0;
      uint8_t *p = JS_GetUint8Array(ctx, &len, argv[i]);
      if (p == NULL && len == 0) {
        JS_FreeValue(ctx, JS_GetException(ctx));
      }
      isere_pg_bytes(&w, p, p != NULL ? len : 0);
    } else {
      __pg_put_string(ctx, &w, argv[i]);
    }
  }
  isere_pg_end(&w);
  return __pg_written(ctx, &w);
}

static JSValue __pg_query(JSContext *ctx, JSValueConst text, JSValueConst params)
{
  isere_pg_writer_t w = { 0 };
  uint32_t n = __pg_length(ctx, params) / 2;
  if (n > 65535) {
    return __pg_error(ctx, "a query takes 65535 parameters at most");
  }
  isere_pg_begin(&w, 'P');
  isere_pg_string(&w, "", 0);
  __pg_put_string(ctx, &w, text);
  isere_pg_int16(&w, n);
  for (uint32_t i = 0; i < n; i++) {
    isere_pg_int32(&w, __pg_u32(ctx, JS_GetPropertyUint32(ctx, params, i * 2 + 1)));
  }
  isere_pg_end(&w);
  isere_pg_begin(&w, 'B');
  isere_pg_bytes(&w, "\0\0\0\0", 4);               // no names, every value as text
  isere_pg_int16(&w, n);
  for (uint32_t i = 0; i < n; i++) {
    JSValue v = JS_GetPropertyUint32(ctx, params, i * 2);
    size_t len = 0;
    const char *s = JS_IsNull(v) ? NULL : JS_ToCStringLen(ctx, &len, v);
    if (s == NULL && !JS_IsNull(v)) {
      w.error = "not a string";
    }
    isere_pg_int32(&w, s != NULL ? (uint32_t)len : UINT32_MAX);
    isere_pg_bytes(&w, s, len);
    JS_FreeCString(ctx, s);
    JS_FreeValue(ctx, v);
  }
  isere_pg_int16(&w, 0);
  isere_pg_end(&w);
  isere_pg_bytes(&w, "D\0\0\0\6P\0E\0\0\0\11\0\0\0\0\0S\0\0\0\4", 22);   // Describe, Execute, Sync
  return __pg_written(ctx, &w);
}

static JSValue __pg_value(JSContext *ctx, uint32_t type, const uint8_t *p, size_t len)
{
  switch (isere_pg_kind(type)) {
    case ISERE_PG_AS_BOOL: return JS_NewBool(ctx, len == 1 && p[0] == 't');
    case ISERE_PG_AS_NUMBER: {
      int32_t n;
      if (isere_pg_integer(p, len, &n)) {
        return JS_NewInt32(ctx, n);
      }
      double d = 0;
      JSValue s = JS_NewStringLen(ctx, (const char *)p, len);
      int failed = JS_ToFloat64(ctx, &d, s);
      JS_FreeValue(ctx, s);
      return failed ? JS_EXCEPTION : JS_NewFloat64(ctx, d);
    }
    case ISERE_PG_AS_BYTES: {
      if (len < 2 || p[0] != '\\' || p[1] != 'x') break;
      uint8_t *to = isere_malloc(len / 2);
      if (to == NULL) {
        return JS_ThrowOutOfMemory(ctx);
      }
      long n = isere_pg_bytea(p, len, to);
      JSValue out = n < 0 ? __pg_error(ctx, "bad bytea from the server") : JS_NewUint8ArrayCopy(ctx, to, (size_t)n);
      isere_free(to);
      return out;
    }
    default: break;
  }
  return JS_NewStringLen(ctx, (const char *)p, len);
}

// (buffer, pos, names, types, rows, arrays)
static JSValue __pg_rows(JSContext *ctx, const uint8_t *b, size_t len, size_t pos, JSValueConst *a)
{
  isere_pg_reader_t r;
  uint32_t columns = __pg_length(ctx, a[0]);
  uint32_t count = __pg_length(ctx, a[2]);
  int arrays = JS_ToBool(ctx, a[3]);
  while (pos < len && b[pos] == 'D' && isere_pg_next(b, len, pos, &r) == 1) {
    uint32_t n = isere_pg_get16(&r);
    JSValue row = arrays ? JS_NewArray(ctx) : JS_NewObject(ctx);
    for (uint32_t i = 0; i < n && i < columns; i++) {
      size_t size = 0;
      const uint8_t *p = isere_pg_value(&r, &size);
      JSValue v = p == NULL ? JS_NULL
        : __pg_value(ctx, __pg_u32(ctx, JS_GetPropertyUint32(ctx, a[1], i)), p, size);
      if (JS_IsException(v)) {
        JS_FreeValue(ctx, row);
        return v;
      }
      if (arrays) {
        JS_SetPropertyUint32(ctx, row, i, v);
      } else {
        JSValue name = JS_GetPropertyUint32(ctx, a[0], i);
        JSAtom atom = JS_ValueToAtom(ctx, name);
        JS_DefinePropertyValue(ctx, row, atom, v, JS_PROP_C_W_E);
        JS_FreeAtom(ctx, atom);
        JS_FreeValue(ctx, name);
      }
    }
    if (r.bad || n != columns) {
      JS_FreeValue(ctx, row);
      return __pg_error(ctx, "bad DataRow from the server");
    }
    if (JS_SetPropertyUint32(ctx, a[2], count++, row) < 0) {
      return JS_EXCEPTION;
    }
    pos = r.end;
  }
  return JS_NewUint32(ctx, (uint32_t)pos);
}

static JSValue __pg_columns(JSContext *ctx, isere_pg_reader_t *r)
{
  uint32_t n = isere_pg_get16(r);
  JSValue out = JS_NewArray(ctx);
  for (uint32_t i = 0; i < n && !r->bad; i++) {
    size_t len = 0;
    const char *name = isere_pg_get_string(r, &len);
    isere_pg_take(r, 6);                             // the table's OID, the column's number
    uint32_t type = (uint32_t)isere_pg_get32(r);
    isere_pg_take(r, 8);                             // size, modifier, format
    JSValue column = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, column, "name", JS_NewStringLen(ctx, name, len));
    JS_SetPropertyStr(ctx, column, "type", JS_NewUint32(ctx, type));
    JS_SetPropertyUint32(ctx, out, i, column);
  }
  if (r->bad) {
    JS_FreeValue(ctx, out);
    return __pg_error(ctx, "bad RowDescription from the server");
  }
  return out;
}

static JSValue __pg_strings(JSContext *ctx, isere_pg_reader_t *r)
{
  JSValue out = JS_NewArray(ctx);
  for (uint32_t i = 0; r->pos < r->end; i++) {
    size_t len = 0;
    const char *s = isere_pg_get_string(r, &len);
    if (r->bad) {
      break;
    }
    JS_SetPropertyUint32(ctx, out, i, JS_NewStringLen(ctx, s, len));
  }
  return out;
}

static JSValue __pg_scram(JSContext *ctx, JSValueConst *argv)
{
  size_t password_len = 0, nonce_len = 0, first_len = 0;
  const char *password = JS_ToCStringLen(ctx, &password_len, argv[1]);
  const char *nonce = JS_ToCStringLen(ctx, &nonce_len, argv[2]);
  const char *first = JS_ToCStringLen(ctx, &first_len, argv[3]);
  char final[ISERE_PG_SCRAM_FINAL], verifier[ISERE_PG_SCRAM_VERIFIER];
  const char *error = password == NULL || nonce == NULL || first == NULL ? "out of memory"
    : isere_pg_scram(password, password_len, nonce, nonce_len, first, first_len, final, verifier);
  JS_FreeCString(ctx, password);
  JS_FreeCString(ctx, nonce);
  JS_FreeCString(ctx, first);
  if (error != NULL) {
    return __pg_error(ctx, error);
  }
  JSValue out = JS_NewArray(ctx);
  JS_SetPropertyUint32(ctx, out, 0, JS_NewString(ctx, final));
  JS_SetPropertyUint32(ctx, out, 1, JS_NewString(ctx, verifier));
  return out;
}

// isere._pg isn't for apps, but one can reach it, so arguments are checked like any native's.
// (argv has 4 entries at least: QuickJS fills up to the declared count with undefined.)
static JSValue __n_pg(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  uint32_t op = __pg_u32(ctx, JS_DupValue(ctx, argv[0]));
  switch (op) {
    case ISERE_PG_MESSAGE: return __pg_message(ctx, argc, argv);
    case ISERE_PG_QUERY: return __pg_query(ctx, argv[1], argv[2]);
    case ISERE_PG_SCRAM: return __pg_scram(ctx, argv);
    case ISERE_PG_DATE: {
      size_t len = 0;
      const char *s = JS_ToCStringLen(ctx, &len, argv[1]);
      if (s == NULL) {
        return JS_EXCEPTION;
      }
      double ms = isere_pg_date(s, len);
      JS_FreeCString(ctx, s);
      return JS_NewFloat64(ctx, ms);
    }
    default: break;
  }
  // the rest read a buffer
  size_t len = 0;
  uint8_t *b = JS_GetUint8Array(ctx, &len, argv[1]);
  if (b == NULL) {
    return JS_EXCEPTION;
  }
  size_t pos = __pg_u32(ctx, JS_DupValue(ctx, argv[2]));
  if (pos > len) {
    return __pg_error(ctx, "pg: bad arguments");
  }
  isere_pg_reader_t r = { b, pos, 0, 0 };
  if (op == ISERE_PG_NEXT) {
    int n = isere_pg_next(b, len, pos, &r);
    return n < 0 ? __pg_error(ctx, "bad message from the server") : JS_NewUint32(ctx, n > 0 ? (uint32_t)r.end : 0);
  }
  if (op == ISERE_PG_ROWS && argc >= 7) {
    return __pg_rows(ctx, b, len, pos, argv + 3);
  }
  r.end = __pg_u32(ctx, JS_DupValue(ctx, argv[3]));
  if (r.end < pos || r.end > len) {
    return __pg_error(ctx, "pg: bad arguments");
  }
  return op == ISERE_PG_COLUMNS ? __pg_columns(ctx, &r) : __pg_strings(ctx, &r);
}

static const JSCFunctionListEntry __natives[] = {
  JS_CFUNC_DEF("log", 2, __n_log),
  JS_CFUNC_DEF("setTimer", 3, __n_set_timer),
  JS_CFUNC_DEF("clearTimer", 1, __n_clear_timer),
  JS_CFUNC_DEF("now", 0, __n_now),
  JS_CFUNC_DEF("utf8Encode", 1, __n_utf8_encode),
  JS_CFUNC_DEF("utf8Decode", 1, __n_utf8_decode),
  JS_CFUNC_DEF("atob", 1, __n_atob),
  JS_CFUNC_DEF("part", 1, __n_part),
  JS_CFUNC_DEF("btoa", 1, __n_btoa),
  JS_CFUNC_DEF("respond", 5, __n_respond),
  JS_CFUNC_DEF("runEnded", 2, __n_run_ended),
  JS_CFUNC_DEF("wsSend", 3, __n_ws_send),
  JS_CFUNC_DEF("wsClose", 3, __n_ws_close),
  JS_CFUNC_DEF("verify", 6, __n_verify),
  JS_CFUNC_DEF("digest", 2, __n_digest),
  JS_CFUNC_DEF("hmac", 3, __n_hmac),
  JS_CFUNC_DEF("pbkdf2", 5, __n_pbkdf2),
  JS_CFUNC_DEF("requestBody", 2, __n_request_body),
  JS_CFUNC_DEF("urlSplit", 1, __n_url_split),
  JS_CFUNC_DEF("socketOpen", 4, __n_socket_open),
  JS_CFUNC_DEF("socketWrite", 3, __n_socket_write),
  JS_CFUNC_DEF("socketRead", 2, __n_socket_read),
  JS_CFUNC_DEF("socketClose", 1, __n_socket_close),
  JS_CFUNC_DEF("socketStartTls", 4, __n_socket_start_tls),
  JS_CFUNC_DEF("socketPark", 3, __n_socket_park),
  JS_CFUNC_DEF("socketUnpark", 1, __n_socket_unpark),
  JS_CFUNC_DEF("randomFill", 1, __n_random_fill),
  JS_CFUNC_DEF("fetch", 5, __n_fetch),
  JS_CFUNC_DEF("spin", 1, __n_spin),
  JS_CFUNC_DEF("alloc", 1, __n_alloc),
  JS_CFUNC_DEF("assetSize", 1, __n_asset_size),
  JS_CFUNC_DEF("assetRead", 3, __n_asset_read),
  JS_CFUNC_DEF("pg", 4, __n_pg),
};

// ------------------------------------------------------------------ instance

size_t js_vm_heap_used(js_vm_t *vm);

static uint32_t __elapsed(uint64_t *since)
{
  uint64_t now = platform_now_us();
  uint32_t d = (uint32_t)(now - *since);
  *since = now;
  return d;
}

static int __drain_boot(js_vm_t *vm)
{
  JSContext *ctx1;
  int r;
  while ((r = JS_ExecutePendingJob(vm->rt, &ctx1)) != 0) {
    if (r < 0) {
      __dump_exception(ctx1, "job");
    }
  }
  return 0;
}

static int __eval_prelude(js_vm_t *vm)
{
  JSContext *ctx = vm->ctx;
  JSValue fn = JS_Eval(ctx, isere_app.prelude, isere_app.prelude_len, "prelude.js",
    JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
  if (JS_IsException(fn)) {
    __dump_exception(ctx, "prelude.js");
    return -1;
  }
  JSValue r = JS_EvalFunction(ctx, fn);
  if (JS_IsException(r)) {
    __dump_exception(ctx, "prelude.js");
    return -1;
  }
  JS_FreeValue(ctx, r);
  return 0;
}

static int __load_route_module(js_vm_t *vm, uint32_t route)
{
  JSContext *ctx = vm->ctx;
  const isere_app_route_t *r = &isere_app.routes[route];
  char src[160];
  int len = snprintf(src, sizeof(src), "import * as ns from '%s';\n__isere_register(%u, ns);\n",
    isere_app.modules[r->module].name, route);
  if (len <= 0 || (size_t)len >= sizeof(src)) {
    return -1;
  }

  JSValue p = JS_Eval(ctx, src, (size_t)len, "<isere>", JS_EVAL_TYPE_MODULE);
  if (JS_IsException(p)) {
    __dump_exception(ctx, isere_app.modules[r->module].name);
    return -1;
  }
  __drain_boot(vm);

  int ret = 0;
  if (JS_PromiseState(ctx, p) == JS_PROMISE_REJECTED) {
    JSValue reason = JS_PromiseResult(ctx, p);
    JS_Throw(ctx, reason);
    __dump_exception(ctx, isere_app.modules[r->module].name);
    ret = -1;
  }
  JS_FreeValue(ctx, p);
  return ret;
}

js_vm_t *js_vm_new(uint32_t phase_us[ISERE_PHASE_COUNT])
{
  static int crypto_ready = 0;
  if (!crypto_ready) {
    isere_crypto_init();
    crypto_ready = 1;
  }

  uint64_t t = platform_now_us();
  js_vm_t *vm = isere_calloc(1, sizeof(js_vm_t));
  if (vm == NULL) {
    return NULL;
  }
  vm->dispatch = JS_UNDEFINED;
  vm->ws_dispatch = JS_UNDEFINED;
  vm->scheduled = JS_UNDEFINED;
  vm->resident = isere_calloc(isere_app.num_modules + 1, sizeof(size_t));

  vm->rt = JS_NewRuntime2(&__mf, NULL);
  if (vm->rt == NULL || vm->resident == NULL) {
    isere_free(vm->resident);
    isere_free(vm);
    return NULL;
  }
  JS_SetMaxStackSize(vm->rt, ISERE_JS_STACK_SIZE);
  JS_SetInterruptHandler(vm->rt, __interrupt, NULL);
  JS_SetModuleLoaderFunc(vm->rt, __normalize, __load_module, vm);
  phase_us[ISERE_PHASE_RUNTIME] += __elapsed(&t);

  vm->ctx = JS_NewContextRaw(vm->rt);
  if (vm->ctx == NULL) {
    js_vm_free(vm);
    return NULL;
  }
  JS_SetContextOpaque(vm->ctx, vm);
  JS_AddIntrinsicBaseObjects(vm->ctx);
  JS_AddIntrinsicDate(vm->ctx);
  JS_AddIntrinsicEval(vm->ctx);
  JS_AddIntrinsicRegExpCompiler(vm->ctx);
  JS_AddIntrinsicRegExp(vm->ctx);
  JS_AddIntrinsicJSON(vm->ctx);
  JS_AddIntrinsicMapSet(vm->ctx);
  JS_AddIntrinsicTypedArrays(vm->ctx);
  JS_AddIntrinsicPromise(vm->ctx);
  phase_us[ISERE_PHASE_CONTEXT] += __elapsed(&t);

  JSContext *ctx = vm->ctx;
  JSValue global = JS_GetGlobalObject(ctx);
  JSValue natives = JS_NewObject(ctx);
  JS_SetPropertyFunctionList(ctx, natives, __natives, sizeof(__natives) / sizeof(__natives[0]));
  size_t config_len = 0, overrides_len = 0;
  const char *config = isere_js_config(&config_len);
  const char *overrides = isere_js_config_overrides(&overrides_len);
  JS_SetPropertyStr(ctx, natives, "config", JS_NewStringLen(ctx, config, config_len));
  JS_SetPropertyStr(ctx, natives, "overrides", overrides != NULL ? JS_NewStringLen(ctx, overrides, overrides_len) : JS_UNDEFINED);
  JS_SetPropertyStr(ctx, natives, "lazy", JS_NewBool(ctx, isere_js_lazy()));
  JS_SetPropertyStr(ctx, global, "__isere", natives);

  int ok = __eval_prelude(vm) == 0;
  if (ok) {
    vm->dispatch = JS_GetPropertyStr(ctx, global, "__isere_dispatch");
    ok = JS_IsFunction(ctx, vm->dispatch);
    if (ok) {
      vm->ws_dispatch = JS_GetPropertyStr(ctx, vm->dispatch, "ws");
      vm->scheduled = JS_GetPropertyStr(ctx, vm->dispatch, "scheduled");
      ok = JS_IsFunction(ctx, vm->ws_dispatch) && JS_IsFunction(ctx, vm->scheduled);
    }
  }
  JSAtom atom = JS_NewAtom(ctx, "__isere");
  JS_DeleteProperty(ctx, global, atom, 0);
  JS_FreeAtom(ctx, atom);
  atom = JS_NewAtom(ctx, "__isere_dispatch");
  JS_DeleteProperty(ctx, global, atom, 0);
  JS_FreeAtom(ctx, atom);
  phase_us[ISERE_PHASE_POLYFILLS] += __elapsed(&t);

  if (ok) {
    for (uint32_t i = 0; i < isere_app.num_routes; i++) {
      const isere_app_route_t *r = &isere_app.routes[i];
      if (r->kind != ISERE_ROUTE_JS) {
        continue;
      }
      // what the engine holds after loading the module, garbage collected on both sides
      JS_RunGC(vm->rt);
      size_t before = js_vm_heap_used(vm);
      __load_route_module(vm, i);
      JS_RunGC(vm->rt);
      size_t after = js_vm_heap_used(vm);
      if (vm->resident[r->module] == 0 && after > before) {
        vm->resident[r->module] = after - before;
      }
    }
  }
  atom = JS_NewAtom(ctx, "__isere_register");
  JS_DeleteProperty(ctx, global, atom, 0);
  JS_FreeAtom(ctx, atom);
  JS_FreeValue(ctx, global);
  phase_us[ISERE_PHASE_MODULE] += __elapsed(&t);

  if (!ok) {
    js_vm_free(vm);
    return NULL;
  }
  // at most half of what is free now may fill with garbage; the rest stays for connections, TLS
  // and what a request really uses
  vm->gc_limit = js_vm_heap_used(vm) + isere_mem_free() / 2;
  return vm;
}

// QuickJS collects when its heap has grown by half since the last collection (and not below
// 256 KB at first), which on a board can be more than there is. Each collection sets that
// threshold again, so this runs before every entry into JS.
static void __bound_garbage(js_vm_t *vm)
{
  if (vm->gc_limit != 0 && JS_GetGCThreshold(vm->rt) > vm->gc_limit) {
    JS_SetGCThreshold(vm->rt, vm->gc_limit);
  }
}

uint32_t js_vm_free(js_vm_t *vm)
{
  uint32_t leftovers = 0;
  if (vm->ctx != NULL) {
    JS_FreeValue(vm->ctx, vm->dispatch);
    JS_FreeValue(vm->ctx, vm->ws_dispatch);
    JS_FreeValue(vm->ctx, vm->scheduled);
    JS_FreeContext(vm->ctx);
  }
  if (vm->rt != NULL) {
    // count what survives the context before JS_FreeRuntime() asserts on it
    JS_RunGC(vm->rt);
    JSMemoryUsage usage;
    JS_ComputeMemoryUsage(vm->rt, &usage);
    leftovers = (uint32_t)usage.obj_count;
    if (leftovers == 0) {
      JS_FreeRuntime(vm->rt);
    } else {
      // leaked on purpose: freeing it would abort the process
      fprintf(stderr, "[js:error] %u objects outlived their context; runtime leaked\n", leftovers);
    }
  }
  isere_free(vm->resident);
  isere_free(vm);
  return leftovers;
}

size_t js_vm_module_resident(js_vm_t *vm, int module)
{
  return module >= 0 ? vm->resident[module] : 0;
}

int js_vm_dead(js_vm_t *vm)
{
  // QuickJS reports running out of memory as an exception
  return 0;
}

void js_vm_enter(js_vm_t *vm)
{
  // the stack limit counts from where this stretch of JS work starts
  JS_UpdateStackTop(vm->rt);
}

void js_vm_leave(js_vm_t *vm)
{
}

int js_vm_dispatch(js_vm_t *vm, isere_request_t *req)
{
  JSContext *ctx = vm->ctx;
  const char *buf = req->buf;
  const http_request_head_t *head = req->head;

  // names lower-cased and repeats merged here, so the prelude adopts the arrays as its
  // Headers instead of appending one header at a time
  size_t count = 0;
  isere_js_header_t *hs = isere_js_request_headers(req, &count);
  if (hs == NULL && count > 0) {
    return -1;
  }
  JSValue names = JS_NewArray(ctx);
  JSValue values = JS_NewArray(ctx);
  for (size_t i = 0; i < count; i++) {
    JS_SetPropertyUint32(ctx, names, (uint32_t)i, JS_NewStringLen(ctx, hs[i].name, hs[i].name_len));
    JS_SetPropertyUint32(ctx, values, (uint32_t)i, JS_NewStringLen(ctx, hs[i].value, hs[i].value_len));
  }
  isere_free(hs);

  JSValue args[8] = {
    JS_NewInt32(ctx, req->route),
    JS_NewUint32(ctx, req->id),
    JS_NewStringLen(ctx, buf + head->method.off, head->method.len),
    JS_NewStringLen(ctx, buf + head->path.off, head->path.len),
    JS_NewStringLen(ctx, buf + head->query.off, head->query.len),
    names,
    values,
    // the body stays in the receive buffer until the handler reads it (requestBody)
    JS_NewUint32(ctx, (uint32_t)req->body.len),
  };

  __bound_garbage(vm);
  JSValue r = JS_Call(ctx, vm->dispatch, JS_UNDEFINED, 8, args);
  for (int i = 0; i < 8; i++) {
    JS_FreeValue(ctx, args[i]);
  }
  if (JS_IsException(r)) {
    __dump_exception(ctx, "dispatch");
    return -1;
  }
  JS_FreeValue(ctx, r);
  return 0;
}

int js_vm_scheduled(js_vm_t *vm, isere_request_t *req)
{
  JSContext *ctx = vm->ctx;
  JSValue args[4] = {
    JS_NewInt32(ctx, req->route),
    JS_NewUint32(ctx, req->id),
    JS_NewString(ctx, req->cron),
    JS_NewInt64(ctx, (int64_t)req->scheduled_ms),
  };
  __bound_garbage(vm);
  JSValue r = JS_Call(ctx, vm->scheduled, JS_UNDEFINED, 4, args);
  for (int i = 0; i < 4; i++) {
    JS_FreeValue(ctx, args[i]);
  }
  if (JS_IsException(r)) {
    __dump_exception(ctx, "scheduled");
    return -1;
  }
  JS_FreeValue(ctx, r);
  return 0;
}

int js_vm_run_job(js_vm_t *vm)
{
  JSContext *ctx1;
  __bound_garbage(vm);
  int r = JS_ExecutePendingJob(vm->rt, &ctx1);
  if (r < 0) {
    // an interrupted job: the error is reported and draining goes on
    __dump_exception(ctx1, "job");
    return 1;
  }
  return r;
}

int js_vm_call(js_vm_t *vm, js_ref_t fn)
{
  JSContext *ctx = vm->ctx;
  // the callback may clear its own timer, which releases `fn`
  JSValue f = JS_DupValue(ctx, ((qjs_ref_t *)fn)->value);
  __bound_garbage(vm);
  JSValue r = JS_Call(ctx, f, JS_UNDEFINED, 0, NULL);
  JS_FreeValue(ctx, f);
  if (JS_IsException(r)) {
    __dump_exception(ctx, "timer");
    return -1;
  }
  JS_FreeValue(ctx, r);
  return 0;
}

void js_vm_release(js_vm_t *vm, js_ref_t fn)
{
  if (fn == NULL) {
    return;
  }
  qjs_ref_t *ref = (qjs_ref_t *)fn;
  JS_FreeValue(vm->ctx, ref->value);
  isere_free(ref);
}

void js_vm_gc(js_vm_t *vm)
{
  JS_RunGC(vm->rt);
}

size_t js_vm_heap_used(js_vm_t *vm)
{
  JSMemoryUsage usage;
  JS_ComputeMemoryUsage(vm->rt, &usage);
  return (size_t)usage.malloc_size;
}

void js_vm_fetch_done(js_vm_t *vm, js_ref_t fn, const isere_fetch_result_t *result)
{
  JSContext *ctx = vm->ctx;
  JSValue args[4];
  int argc;

  if (result->error != NULL) {
    args[0] = JS_NewString(ctx, result->error);
    argc = 1;
  } else {
    JSValue headers = JS_NewArray(ctx);
    for (size_t i = 0; i < result->num_headers; i++) {
      const http_header_t *h = &result->headers[i];
      JS_SetPropertyUint32(ctx, headers, (uint32_t)(2 * i), JS_NewStringLen(ctx, result->buf + h->name.off, h->name.len));
      JS_SetPropertyUint32(ctx, headers, (uint32_t)(2 * i + 1), JS_NewStringLen(ctx, result->buf + h->value.off, h->value.len));
    }
    args[0] = JS_UNDEFINED;
    args[1] = JS_NewInt32(ctx, result->status);
    args[2] = headers;
    args[3] = JS_NewUint8ArrayCopy(ctx, (const uint8_t *)result->body, result->body_len);
    argc = 4;
  }

  JSValue f = JS_DupValue(ctx, ((qjs_ref_t *)fn)->value);
  __bound_garbage(vm);
  JSValue r = JS_Call(ctx, f, JS_UNDEFINED, argc, args);
  JS_FreeValue(ctx, f);
  for (int i = 0; i < argc; i++) {
    JS_FreeValue(ctx, args[i]);
  }
  if (JS_IsException(r)) {
    __dump_exception(ctx, "fetch callback");
  }
  JS_FreeValue(ctx, r);
}

void js_vm_callback(js_vm_t *vm, js_ref_t fn, const char *error, const uint8_t *data, size_t len, int kind)
{
  JSContext *ctx = vm->ctx;
  JSValue args[2];
  int argc = 0;
  if (error != NULL) {
    args[argc++] = JS_NewString(ctx, error);
  } else if (kind != JS_CB_NONE) {
    args[argc++] = JS_UNDEFINED;
    args[argc++] = kind == JS_CB_BYTES ? JS_NewUint8ArrayCopy(ctx, data, len) : JS_NULL;
  }
  JSValue f = JS_DupValue(ctx, ((qjs_ref_t *)fn)->value);
  __bound_garbage(vm);
  JSValue r = JS_Call(ctx, f, JS_UNDEFINED, argc, args);
  JS_FreeValue(ctx, f);
  for (int i = 0; i < argc; i++) {
    JS_FreeValue(ctx, args[i]);
  }
  if (JS_IsException(r)) {
    __dump_exception(ctx, "callback");
  }
  JS_FreeValue(ctx, r);
}

int js_vm_ws_event(js_vm_t *vm, uint32_t id, int type, const uint8_t *data, size_t len, int code)
{
  JSContext *ctx = vm->ctx;
  JSValue args[4];
  args[0] = JS_NewUint32(ctx, id);
  args[1] = JS_NewInt32(ctx, type);
  args[2] = type == JS_WS_BINARY ? JS_NewUint8ArrayCopy(ctx, data, len)
    : JS_NewStringLen(ctx, (const char *)data, len);
  args[3] = JS_NewInt32(ctx, code);
  __bound_garbage(vm);
  JSValue r = JS_Call(ctx, vm->ws_dispatch, JS_UNDEFINED, 4, args);
  for (int i = 0; i < 4; i++) {
    JS_FreeValue(ctx, args[i]);
  }
  int ret = 0;
  if (JS_IsException(r)) {
    __dump_exception(ctx, "websocket");
    ret = -1;
  }
  JS_FreeValue(ctx, r);
  return ret;
}
