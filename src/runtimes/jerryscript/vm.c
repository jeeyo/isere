// JerryScript binding: the natives behind src/prelude.js, module loading from the
// app bundle, and the instance lifecycle used by src/engine.c.
//
// Each instance is its own JerryScript context (JERRY_EXTERNAL_CONTEXT) with its
// own heap arena; js_vm_enter() makes it the current one.

#include "engine.h"

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jerryscript.h"
#include "jerryscript-port.h"

#include "app.h"
#include "crypto.h"
#include "fetch.h"
#include "pg.h"
#include "socket.h"
#include "mem.h"
#include "platform.h"
#include "ws.h"

// how many backward jumps between deadline checks
#define HALT_INTERVAL 256

struct js_vm {
  jerry_context_t *context;
  jerry_value_t dispatch;
  jerry_value_t ws_dispatch;  // __isere_dispatch.ws: socket events
  jerry_value_t scheduled;  // __isere_dispatch.scheduled: crons
  jerry_value_t *modules;   // per app module, once loaded
  jerry_value_t builtin;    // 'isere:sockets', once imported (0 before)
  size_t *resident;         // per app module, measured while loading it
  // JerryScript allocates inside its own arena: track it to account per request
  size_t arena_used;
  js_vm_t *prev;
  int dead;                 // hit a fatal error; its context can't be used again
};

typedef struct {
  jerry_value_t value;
} jerry_ref_t;

static jerry_context_t *__current = NULL;

// moves JerryScript's stack base to the caller's frame (src/runtimes/jerryscript/stack.c)
void isere_jerry_set_stack_base(uintptr_t base);
#define STACK_HERE() ((uintptr_t)__builtin_frame_address(0))
static int __crypto_ready = 0;

// Running out of its heap is fatal to JerryScript. Every call into the engine is
// guarded: the fatal handler jumps back to the guard, which abandons the
// instance. All of a context's state lives in its own arena, so freeing the
// arena frees everything, without asking the broken engine to clean up.
static jmp_buf *__recover = NULL;

void jerry_port_fatal(jerry_fatal_code_t code)
{
  if (__recover != NULL) {
    longjmp(*__recover, code != 0 ? (int)code : 1);
  }
  fprintf(stderr, "[js:error] JerryScript fatal error %d\n", (int)code);
  exit((int)code);
}

#define GUARD(vm, call, on_fatal) \
  do { \
    jmp_buf __jb; \
    jmp_buf *__prev = __recover; \
    __recover = &__jb; \
    if (setjmp(__jb) == 0) { \
      call; \
      __recover = __prev; \
    } else { \
      __recover = __prev; \
      (vm)->dead = 1; \
      fprintf(stderr, "[js:error] JerryScript ran out of its %d KB heap; the instance is replaced\n", JERRY_GLOBAL_HEAP_SIZE); \
      on_fatal; \
    } \
  } while (0)

// ------------------------------------------------------------------ port

size_t isere_jerry_context_size(void);

// js_vm_new() allocates the context first: jerry_init() writes to whatever this returns
static jerry_context_t *__next_context = NULL;

static size_t __context_total(void)
{
  return isere_jerry_context_size() + JERRY_GLOBAL_HEAP_SIZE * 1024;
}

size_t jerry_port_context_alloc(size_t context_size)
{
  (void)context_size;
  __current = __next_context;
  __next_context = NULL;
  return __current != NULL ? __context_total() : 0;
}

jerry_context_t *jerry_port_context_get(void)
{
  return __current;
}

void jerry_port_context_free(void)
{
  isere_free(__current);
  __current = NULL;
}

// ------------------------------------------------------------------ helpers

static size_t __heap_used(void)
{
  jerry_heap_stats_t stats;
  memset(&stats, 0, sizeof(stats));
  jerry_heap_stats(&stats);
  return stats.allocated_bytes;
}

// strings from the network may not be valid UTF-8, which JerryScript requires
static jerry_value_t __string(const char *s, size_t len)
{
  if (jerry_validate_string((const jerry_char_t *)s, (jerry_size_t)len, JERRY_ENCODING_UTF8)) {
    return jerry_string((const jerry_char_t *)s, (jerry_size_t)len, JERRY_ENCODING_UTF8);
  }
  // replace every byte of an invalid sequence with U+FFFD
  char *fixed = isere_malloc(len * 3 + 1);
  if (fixed == NULL) {
    return jerry_string_sz("");
  }
  size_t n = 0;
  for (size_t i = 0; i < len;) {
    unsigned char c = (unsigned char)s[i];
    size_t seq = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
    if (seq > 0 && i + seq <= len &&
        jerry_validate_string((const jerry_char_t *)s + i, (jerry_size_t)seq, JERRY_ENCODING_UTF8)) {
      memcpy(fixed + n, s + i, seq);
      n += seq;
      i += seq;
    } else {
      memcpy(fixed + n, "\xEF\xBF\xBD", 3);
      n += 3;
      i++;
    }
  }
  jerry_value_t v = jerry_string((const jerry_char_t *)fixed, (jerry_size_t)n, JERRY_ENCODING_UTF8);
  isere_free(fixed);
  return v;
}

// a JS string as a NUL-terminated UTF-8 copy; free with isere_free()
static char *__cstring(jerry_value_t v, size_t *len)
{
  jerry_value_t str = jerry_value_is_string(v) ? jerry_value_copy(v) : jerry_value_to_string(v);
  if (jerry_value_is_exception(str)) {
    jerry_value_free(str);
    return NULL;
  }
  jerry_size_t size = jerry_string_size(str, JERRY_ENCODING_UTF8);
  char *buf = isere_malloc((size_t)size + 1);
  if (buf != NULL) {
    jerry_string_to_buffer(str, JERRY_ENCODING_UTF8, (jerry_char_t *)buf, size);
    buf[size] = '\0';
    if (len != NULL) *len = size;
  }
  jerry_value_free(str);
  return buf;
}

// the bytes of a Uint8Array, or NULL
static uint8_t *__bytes(jerry_value_t v, size_t *len)
{
  if (!jerry_value_is_typedarray(v)) {
    return NULL;
  }
  jerry_size_t offset = 0, length = 0;
  jerry_value_t buffer = jerry_typedarray_buffer(v, &offset, &length);
  uint8_t *data = jerry_value_is_exception(buffer) ? NULL : jerry_arraybuffer_data(buffer);
  jerry_value_free(buffer);
  *len = length;
  return data != NULL ? data + offset : (length == 0 ? (uint8_t *)"" : NULL);
}

static jerry_value_t __uint8array(const uint8_t *data, size_t len)
{
  jerry_value_t array = jerry_typedarray(JERRY_TYPEDARRAY_UINT8, (jerry_length_t)len);
  size_t n = 0;
  uint8_t *p = __bytes(array, &n);
  if (p != NULL && len > 0) {
    memcpy(p, data, len);
  }
  return array;
}

static void __print_exception(jerry_value_t v, const char *where)
{
  jerry_value_t err = jerry_exception_value(v, false);
  char *msg = __cstring(err, NULL);
  char *stack = NULL;
  if (jerry_value_is_object(err)) {
    jerry_value_t s = jerry_object_get_sz(err, "stack");
    if (jerry_value_is_array(s)) {
      jerry_value_t joined = jerry_value_to_string(s);
      stack = __cstring(joined, NULL);
      jerry_value_free(joined);
    }
    jerry_value_free(s);
  }
  fprintf(stderr, "[js:error] %s: %s\n%s%s", where, msg != NULL ? msg : "(unknown)",
    stack != NULL ? stack : "", stack != NULL ? "\n" : "");
  fflush(stderr);
  isere_free(msg);
  isere_free(stack);
  jerry_value_free(err);
}

// ArrayBuffer storage beyond a few hundred bytes lives outside the arena; route it
// through isère's heap so it is accounted and bounded like everything else
static uint8_t *__arraybuffer_alloc(jerry_arraybuffer_type_t type, uint32_t size, void **buffer_user, void *user)
{
  return isere_malloc(size > 0 ? size : 1);
}

static void __arraybuffer_free(jerry_arraybuffer_type_t type, uint8_t *buffer, uint32_t size, void *buffer_user, void *user)
{
  isere_free(buffer);
}

static jerry_value_t __halt(void *user)
{
  if (isere_js_should_interrupt()) {
    return jerry_throw_abort(jerry_string_sz("interrupted: handler deadline exceeded"), true);
  }
  return jerry_undefined();
}

static uint32_t __arg_u32(const jerry_value_t args[], jerry_length_t argc, jerry_length_t i)
{
  return i < argc ? (uint32_t)jerry_value_as_number(args[i]) : 0;
}

static jerry_value_t __arg(const jerry_value_t args[], jerry_length_t argc, jerry_length_t i)
{
  return i < argc ? args[i] : jerry_undefined();
}

static js_vm_t *__vm(void);

// ------------------------------------------------------------------ natives

#define NATIVE(name) \
  static jerry_value_t name(const jerry_call_info_t *info, const jerry_value_t args[], const jerry_length_t argc)

NATIVE(__n_log)
{
  size_t len = 0;
  char *msg = __cstring(__arg(args, argc, 1), &len);
  if (msg != NULL) {
    isere_js_log((int)__arg_u32(args, argc, 0), msg, len);
    isere_free(msg);
  }
  return jerry_undefined();
}

NATIVE(__n_set_timer)
{
  if (argc < 1 || !jerry_value_is_function(args[0])) {
    return jerry_throw_sz(JERRY_ERROR_TYPE, "callback is not a function");
  }
  jerry_ref_t *ref = isere_malloc(sizeof(jerry_ref_t));
  if (ref == NULL) {
    return jerry_throw_sz(JERRY_ERROR_RANGE, "out of memory");
  }
  ref->value = jerry_value_copy(args[0]);
  double delay = argc > 1 ? jerry_value_as_number(args[1]) : 0;
  int repeat = argc > 2 && jerry_value_to_boolean(args[2]);
  uint32_t id = isere_js_set_timer(__vm(), ref, delay > 0 ? (uint64_t)delay : 0, repeat);
  if (id == 0) {
    return jerry_throw_sz(JERRY_ERROR_COMMON, "could not create timer");
  }
  return jerry_number(id);
}

NATIVE(__n_clear_timer)
{
  isere_js_clear_timer(__vm(), __arg_u32(args, argc, 0));
  return jerry_undefined();
}

NATIVE(__n_now)
{
  return jerry_number((double)platform_now_us() / 1000.0);
}

NATIVE(__n_utf8_encode)
{
  jerry_value_t str = jerry_value_to_string(__arg(args, argc, 0));
  if (jerry_value_is_exception(str)) {
    return str;
  }
  jerry_size_t size = jerry_string_size(str, JERRY_ENCODING_UTF8);
  jerry_value_t array = jerry_typedarray(JERRY_TYPEDARRAY_UINT8, size);
  size_t n = 0;
  uint8_t *p = __bytes(array, &n);
  if (p != NULL && size > 0) {
    jerry_string_to_buffer(str, JERRY_ENCODING_UTF8, p, size);
  }
  jerry_value_free(str);
  return array;
}

NATIVE(__n_utf8_decode)
{
  size_t len = 0;
  uint8_t *p = __bytes(__arg(args, argc, 0), &len);
  if (p == NULL) {
    return jerry_throw_sz(JERRY_ERROR_TYPE, "not a Uint8Array");
  }
  return __string((const char *)p, len);
}

static jerry_value_t __base64(const jerry_value_t args[], jerry_length_t argc, int decode)
{
  size_t len = 0;
  char *in = __cstring(__arg(args, argc, 0), &len);
  if (in == NULL) {
    return jerry_throw_sz(JERRY_ERROR_TYPE, "not a string");
  }
  size_t cap = decode ? len * 2 + 4 : len * 2 + 8;
  char *out = isere_malloc(cap);
  int n = out != NULL ? (decode ? isere_atob_utf8(in, len, out, cap) : isere_btoa_utf8(in, len, out, cap)) : -1;
  isere_free(in);
  jerry_value_t r = n < 0 ? jerry_throw_sz(JERRY_ERROR_TYPE, "InvalidCharacterError")
    : jerry_string((const jerry_char_t *)out, (jerry_size_t)n, JERRY_ENCODING_UTF8);
  isere_free(out);
  return r;
}

NATIVE(__n_atob)
{
  return __base64(args, argc, 1);
}

NATIVE(__n_btoa)
{
  return __base64(args, argc, 0);
}

// compiles a prelude part (src/prelude/<name>.js) and returns its factory function
NATIVE(__n_part)
{
  size_t len = 0;
  char *name = __cstring(__arg(args, argc, 0), &len);
  const isere_app_module_t *part = name != NULL ? isere_js_prelude_part(name, len) : NULL;
  isere_free(name);
  if (part == NULL) {
    return jerry_throw_sz(JERRY_ERROR_REFERENCE, "no such prelude part");
  }
  jerry_parse_options_t opts;
  opts.options = JERRY_PARSE_HAS_SOURCE_NAME;
  opts.source_name = jerry_string_sz(part->name);
  jerry_value_t script = jerry_parse((const jerry_char_t *)part->source, part->source_len, &opts);
  jerry_value_free(opts.source_name);
  if (jerry_value_is_exception(script)) {
    return script;
  }
  jerry_value_t fn = jerry_run(script);
  jerry_value_free(script);
  return fn;
}

NATIVE(__n_run_ended)
{
  isere_js_run_ended(__arg_u32(args, argc, 0), argc > 1 && jerry_value_to_boolean(args[1]));
  return jerry_undefined();
}

NATIVE(__n_respond)
{
  isere_request_t *req = isere_js_find_request(__arg_u32(args, argc, 0));
  if (req == NULL || req->responded || argc < 4) {
    return jerry_boolean(false);
  }

  // bring the arena accounting up to date, so Server-Timing includes this stretch
  js_vm_t *vm = __vm();
  size_t used = __heap_used();
  isere_mem_account_external((int64_t)used - (int64_t)vm->arena_used);
  vm->arena_used = used;

  // 101 with a WebSocketPair: the connection becomes the pair's server end
  int status = (int)jerry_value_as_number(args[1]);
  int upgrade = status == 101 && argc > 4 && jerry_value_to_boolean(args[4]);
  if (status == 101 && !upgrade) {
    status = 500;
  }
  if (upgrade) {
    if (isere_response_upgrade(req, isere_engine_generation()) < 0) {
      return jerry_boolean(false);
    }
  } else {
    isere_response_start(req, status);
  }

  jerry_length_t n = jerry_value_is_array(args[2]) ? jerry_array_length(args[2]) : 0;
  for (jerry_length_t i = 0; i + 1 < n; i += 2) {
    jerry_value_t name = jerry_object_get_index(args[2], i);
    jerry_value_t value = jerry_object_get_index(args[2], i + 1);
    size_t name_len = 0, value_len = 0;
    char *name_s = __cstring(name, &name_len);
    char *value_s = __cstring(value, &value_len);
    if (name_s != NULL && value_s != NULL) {
      isere_response_header(req, name_s, name_len, value_s, value_len);
    }
    isere_free(name_s);
    isere_free(value_s);
    jerry_value_free(name);
    jerry_value_free(value);
  }

  if (upgrade) {
    isere_response_upgrade_end(req);
    return jerry_boolean(true);
  }
  jerry_value_t body = args[3];
  if (jerry_value_is_string(body)) {
    // straight from the engine's string into the output buffer
    jerry_size_t size = jerry_string_size(body, JERRY_ENCODING_UTF8);
    char *p = isere_response_body(req, size);
    if (p != NULL && size > 0) {
      jerry_string_to_buffer(body, JERRY_ENCODING_UTF8, (jerry_char_t *)p, size);
    }
    isere_response_end(req);
  } else {
    size_t len = 0;
    uint8_t *p = __bytes(body, &len);
    isere_response_finish(req, (const char *)p, p != NULL ? len : 0);
  }
  return jerry_boolean(true);
}

// wsSend(id, data, isText): data is a string (text) or a Uint8Array; false if the socket is gone
NATIVE(__n_ws_send)
{
  uint32_t id = __arg_u32(args, argc, 0);
  jerry_value_t data = __arg(args, argc, 1);
  int r = -1;
  if (jerry_value_is_string(data)) {
    size_t len = 0;
    char *s = __cstring(data, &len);
    if (s == NULL) {
      return jerry_throw_sz(JERRY_ERROR_RANGE, "out of memory");
    }
    r = isere_ws_send(id, 1, (const uint8_t *)s, len);
    isere_free(s);
  } else {
    size_t len = 0;
    uint8_t *p = __bytes(data, &len);
    if (p == NULL) {
      return jerry_throw_sz(JERRY_ERROR_TYPE, "expected a string or a Uint8Array");
    }
    r = isere_ws_send(id, 0, p, len);
  }
  return jerry_boolean(r == 0);
}

// wsClose(id, code, reason)
NATIVE(__n_ws_close)
{
  size_t len = 0;
  char *reason = __cstring(__arg(args, argc, 2), &len);
  isere_ws_close(__arg_u32(args, argc, 0), (int)__arg_u32(args, argc, 1), reason != NULL ? reason : "",
    reason != NULL ? len : 0);
  isere_free(reason);
  return jerry_undefined();
}

NATIVE(__n_verify)
{
  if (argc < 6) {
    return jerry_throw_sz(JERRY_ERROR_TYPE, "verify: missing arguments");
  }
  char *kind = __cstring(args[0], NULL);
  char *hash = __cstring(args[1], NULL);
  size_t a_len = 0, b_len = 0, sig_len = 0, data_len = 0;
  char *a = __cstring(args[2], &a_len);
  char *b = __cstring(args[3], &b_len);
  uint8_t *sig = __bytes(args[4], &sig_len);
  uint8_t *data = __bytes(args[5], &data_len);

  jerry_value_t result;
  if (kind == NULL || hash == NULL || a == NULL || b == NULL || sig == NULL || data == NULL) {
    result = jerry_throw_sz(JERRY_ERROR_TYPE, "verify: bad arguments");
  } else {
    const char *error = NULL;
    int r = isere_crypto_verify(kind[0] == 'R' ? ISERE_KEY_RSA : ISERE_KEY_EC_P256, atoi(hash + 4),
      a, a_len, b, b_len, sig, sig_len, data, data_len, &error);
    result = r < 0 ? jerry_throw_sz(JERRY_ERROR_TYPE, error != NULL ? error : "verify failed") : jerry_boolean(r == 1);
  }
  isere_free(kind);
  isere_free(hash);
  isere_free(a);
  isere_free(b);
  return result;
}

NATIVE(__n_digest)
{
  char *hash = __cstring(__arg(args, argc, 0), NULL);
  size_t len = 0;
  uint8_t *data = __bytes(__arg(args, argc, 1), &len);
  if (hash == NULL || data == NULL) {
    isere_free(hash);
    return jerry_throw_sz(JERRY_ERROR_TYPE, "digest: bad arguments");
  }
  uint8_t out[64];
  int n = isere_crypto_digest(atoi(hash + 4), data, len, out);
  isere_free(hash);
  if (n < 0) {
    return jerry_throw_sz(JERRY_ERROR_TYPE, "digest failed");
  }
  return __uint8array(out, (size_t)n);
}

NATIVE(__n_hmac)
{
  char *hash = __cstring(__arg(args, argc, 0), NULL);
  size_t key_len = 0, len = 0;
  uint8_t *key = __bytes(__arg(args, argc, 1), &key_len);
  uint8_t *data = __bytes(__arg(args, argc, 2), &len);
  if (hash == NULL || key == NULL || data == NULL) {
    isere_free(hash);
    return jerry_throw_sz(JERRY_ERROR_TYPE, "hmac: bad arguments");
  }
  uint8_t out[64];
  int n = isere_crypto_hmac(atoi(hash + 4), key, key_len, data, len, out);
  isere_free(hash);
  if (n < 0) {
    return jerry_throw_sz(JERRY_ERROR_TYPE, "hmac failed");
  }
  return __uint8array(out, (size_t)n);
}

NATIVE(__n_pbkdf2)
{
  char *hash = __cstring(__arg(args, argc, 0), NULL);
  size_t password_len = 0, salt_len = 0;
  uint8_t *password = __bytes(__arg(args, argc, 1), &password_len);
  uint8_t *salt = __bytes(__arg(args, argc, 2), &salt_len);
  double iterations = jerry_value_as_number(__arg(args, argc, 3));
  double bytes = jerry_value_as_number(__arg(args, argc, 4));
  if (hash == NULL || password == NULL || salt == NULL ||
      !(iterations >= 1 && iterations <= 4294967295.0) || !(bytes >= 1 && bytes <= 65536)) {
    isere_free(hash);
    return jerry_throw_sz(JERRY_ERROR_TYPE, "pbkdf2: bad arguments");
  }
  // the result array first, so its buffer is the output and nothing is copied
  jerry_value_t result = jerry_typedarray(JERRY_TYPEDARRAY_UINT8, (jerry_length_t)bytes);
  size_t n = 0;
  uint8_t *out = jerry_value_is_exception(result) ? NULL : __bytes(result, &n);
  if (out == NULL || n != (size_t)bytes) {
    isere_free(hash);
    jerry_value_free(result);
    return jerry_throw_sz(JERRY_ERROR_RANGE, "pbkdf2: out of memory");
  }
  int r = isere_crypto_pbkdf2(atoi(hash + 4), password, password_len, salt, salt_len,
    (uint32_t)iterations, out, n);
  isere_free(hash);
  if (r < 0) {
    jerry_value_free(result);
    return jerry_throw_sz(JERRY_ERROR_TYPE, "pbkdf2 failed");
  }
  return result;
}

// a request's body, read from the receive buffer (valid until its response is sent):
// kind 0 as text, 1 as bytes
NATIVE(__n_request_body)
{
  isere_request_t *req = isere_js_find_request(__arg_u32(args, argc, 0));
  if (req == NULL || req->responded) {
    return jerry_throw_sz(JERRY_ERROR_TYPE, "the request's body is gone: its response was sent");
  }
  const char *body = req->buf + req->body.off;
  return __arg_u32(args, argc, 1) == 0 ? __string(body, req->body.len)
    : __uint8array((const uint8_t *)body, req->body.len);
}

// Uint8Array.fromBase64 / fromHex and Uint8Array.prototype.toBase64 / toHex (ES2026),
// defined on Uint8Array by __define_uint8array_methods()

// a string option as UTF-8 into buf; 0 and *set 0 when undefined, -1 when not a string
static int __string_option(jerry_value_t options, const char *key, char *buf, size_t cap, int *set)
{
  jerry_value_t v = jerry_object_get_sz(options, key);
  int r = 0;
  *set = 0;
  if (jerry_value_is_undefined(v)) {
    r = 0;
  } else if (!jerry_value_is_string(v) || jerry_string_size(v, JERRY_ENCODING_UTF8) >= cap) {
    r = -1;
  } else {
    jerry_size_t n = jerry_string_to_buffer(v, JERRY_ENCODING_UTF8, (jerry_char_t *)buf, (jerry_size_t)(cap - 1));
    buf[n] = '\0';
    *set = 1;
  }
  jerry_value_free(v);
  return r;
}

// alphabet, and lastChunkHandling (last != NULL) or omitPadding (pad != NULL); -1 on a bad option
static int __base64_options(jerry_value_t options, int *alphabet, int *last, int *pad)
{
  *alphabet = 0;
  if (last != NULL) *last = 0;
  if (pad != NULL) *pad = 1;
  if (jerry_value_is_undefined(options)) {
    return 0;
  }
  if (!jerry_value_is_object(options)) {
    return -1;
  }
  char name[32];
  int set = 0;
  if (__string_option(options, "alphabet", name, sizeof(name), &set) < 0 ||
      (*alphabet = isere_base64_alphabet(set ? name : NULL)) < 0) {
    return -1;
  }
  if (last != NULL && (__string_option(options, "lastChunkHandling", name, sizeof(name), &set) < 0 ||
      (*last = isere_base64_last_chunk(set ? name : NULL)) < 0)) {
    return -1;
  }
  if (pad != NULL) {
    jerry_value_t v = jerry_object_get_sz(options, "omitPadding");
    *pad = !jerry_value_to_boolean(v);
    jerry_value_free(v);
  }
  return 0;
}

static uint8_t *__this_uint8(const jerry_call_info_t *info, size_t *len)
{
  jerry_value_t self = info->this_value;
  if (!jerry_value_is_typedarray(self) || jerry_typedarray_type(self) != JERRY_TYPEDARRAY_UINT8) {
    return NULL;
  }
  return __bytes(self, len);
}

NATIVE(__n_from_base64)
{
  jerry_value_t s = __arg(args, argc, 0);
  int alphabet = 0, last = 0;
  if (!jerry_value_is_string(s)) {
    return jerry_throw_sz(JERRY_ERROR_TYPE, "fromBase64 takes a string");
  }
  if (__base64_options(__arg(args, argc, 1), &alphabet, &last, NULL) < 0) {
    return jerry_throw_sz(JERRY_ERROR_TYPE, "bad alphabet or lastChunkHandling");
  }
  size_t len = 0;
  char *in = __cstring(s, &len);
  uint8_t *out = in != NULL ? isere_malloc(len / 4 * 3 + 3) : NULL;
  int n = out != NULL ? isere_base64_decode(in, len, alphabet, last, out) : -1;
  isere_free(in);
  jerry_value_t result = out == NULL ? jerry_throw_sz(JERRY_ERROR_RANGE, "out of memory")
    : n < 0 ? jerry_throw_sz(JERRY_ERROR_SYNTAX, "invalid base64")
    : __uint8array(out, (size_t)n);
  isere_free(out);
  return result;
}

NATIVE(__n_from_hex)
{
  jerry_value_t s = __arg(args, argc, 0);
  if (!jerry_value_is_string(s)) {
    return jerry_throw_sz(JERRY_ERROR_TYPE, "fromHex takes a string");
  }
  size_t len = 0;
  char *in = __cstring(s, &len);
  uint8_t *out = in != NULL ? isere_malloc(len / 2 + 1) : NULL;
  int n = out != NULL ? isere_hex_decode(in, len, out) : -1;
  isere_free(in);
  jerry_value_t result = out == NULL ? jerry_throw_sz(JERRY_ERROR_RANGE, "out of memory")
    : n < 0 ? jerry_throw_sz(JERRY_ERROR_SYNTAX, "invalid hex")
    : __uint8array(out, (size_t)n);
  isere_free(out);
  return result;
}

NATIVE(__n_to_base64)
{
  size_t len = 0;
  uint8_t *in = __this_uint8(info, &len);
  int alphabet = 0, pad = 1;
  if (in == NULL) {
    return jerry_throw_sz(JERRY_ERROR_TYPE, "toBase64 needs a Uint8Array");
  }
  if (__base64_options(__arg(args, argc, 0), &alphabet, NULL, &pad) < 0) {
    return jerry_throw_sz(JERRY_ERROR_TYPE, "bad alphabet");
  }
  char *out = isere_malloc((len + 2) / 3 * 4 + 1);
  if (out == NULL) {
    return jerry_throw_sz(JERRY_ERROR_RANGE, "out of memory");
  }
  size_t n = isere_base64_encode(in, len, alphabet, pad, out);
  jerry_value_t result = jerry_string((const jerry_char_t *)out, (jerry_size_t)n, JERRY_ENCODING_UTF8);
  isere_free(out);
  return result;
}

NATIVE(__n_to_hex)
{
  size_t len = 0;
  uint8_t *in = __this_uint8(info, &len);
  if (in == NULL) {
    return jerry_throw_sz(JERRY_ERROR_TYPE, "toHex needs a Uint8Array");
  }
  char *out = isere_malloc(len * 2 + 1);
  if (out == NULL) {
    return jerry_throw_sz(JERRY_ERROR_RANGE, "out of memory");
  }
  isere_hex_encode(in, len, out);
  jerry_value_t result = jerry_string((const jerry_char_t *)out, (jerry_size_t)(len * 2), JERRY_ENCODING_UTF8);
  isere_free(out);
  return result;
}

// sockets (src/socket.c), for src/prelude/sockets.js
static jerry_ref_t *__fn_ref(jerry_value_t v)
{
  if (!jerry_value_is_function(v)) {
    return NULL;
  }
  jerry_ref_t *ref = isere_malloc(sizeof(jerry_ref_t));
  if (ref != NULL) {
    ref->value = jerry_value_copy(v);
  }
  return ref;
}

NATIVE(__n_socket_open)
{
  size_t len = 0;
  char *host = __cstring(__arg(args, argc, 0), &len);
  double port = jerry_value_as_number(__arg(args, argc, 1));
  int tls = jerry_value_to_boolean(__arg(args, argc, 2));
  jerry_ref_t *ref = host != NULL ? __fn_ref(__arg(args, argc, 3)) : NULL;
  if (ref == NULL || !(port >= 1 && port <= 65535)) {
    isere_free(host);
    if (ref != NULL) js_vm_release(__vm(), ref);
    return jerry_throw_sz(JERRY_ERROR_TYPE, "connect: bad arguments");
  }
  const char *error = NULL;
  uint32_t id = isere_socket_open(__vm(), host, (uint16_t)port, tls, ref, &error);
  isere_free(host);
  return id == 0 ? jerry_throw_sz(JERRY_ERROR_TYPE, error) : jerry_number(id);
}

NATIVE(__n_socket_write)
{
  size_t len = 0;
  uint8_t *data = __bytes(__arg(args, argc, 1), &len);
  jerry_ref_t *ref = data != NULL ? __fn_ref(__arg(args, argc, 2)) : NULL;
  if (ref == NULL) {
    return jerry_throw_sz(JERRY_ERROR_TYPE, "write: bad arguments");
  }
  const char *error = NULL;
  int r = isere_socket_write(__vm(), __arg_u32(args, argc, 0), data, len, ref, &error);
  return r < 0 ? jerry_throw_sz(JERRY_ERROR_TYPE, error) : jerry_boolean(r == 1);
}

NATIVE(__n_socket_read)
{
  jerry_ref_t *ref = __fn_ref(__arg(args, argc, 1));
  if (ref == NULL) {
    return jerry_throw_sz(JERRY_ERROR_TYPE, "read: bad arguments");
  }
  const uint8_t *data = NULL;
  const char *error = NULL;
  int n = isere_socket_read(__vm(), __arg_u32(args, argc, 0), ref, &data, &error);
  if (n == ISERE_SOCKET_PENDING) return jerry_undefined();
  if (n < 0) return jerry_throw_sz(JERRY_ERROR_TYPE, error);
  return n == 0 ? jerry_null() : __uint8array(data, (size_t)n);
}

NATIVE(__n_socket_start_tls)
{
  size_t len = 0;
  char *host = __cstring(__arg(args, argc, 1), &len);
  jerry_ref_t *ref = host != NULL ? __fn_ref(__arg(args, argc, 2)) : NULL;
  if (ref == NULL) {
    isere_free(host);
    return jerry_throw_sz(JERRY_ERROR_TYPE, "startTls: bad arguments");
  }
  const char *error = NULL;
  // the 4th argument: true to skip checking that the certificate names host
  int any_name = jerry_value_to_boolean(__arg(args, argc, 3));
  int r = isere_socket_start_tls(__vm(), __arg_u32(args, argc, 0), host, any_name, ref, &error);
  isere_free(host);
  return r < 0 ? jerry_throw_sz(JERRY_ERROR_TYPE, error) : jerry_undefined();
}

NATIVE(__n_socket_park)
{
  size_t len = 0;
  char *key = __cstring(__arg(args, argc, 1), &len);
  if (key == NULL) {
    return jerry_throw_sz(JERRY_ERROR_TYPE, "park: bad arguments");
  }
  const char *error = NULL;
  int r = isere_socket_park(__vm(), __arg_u32(args, argc, 0), key, len, __arg_u32(args, argc, 2), &error);
  isere_free(key);
  return r < 0 ? jerry_throw_sz(JERRY_ERROR_TYPE, error) : jerry_undefined();
}

NATIVE(__n_socket_unpark)
{
  size_t len = 0;
  char *key = __cstring(__arg(args, argc, 0), &len);
  if (key == NULL) {
    return jerry_throw_sz(JERRY_ERROR_TYPE, "unpark: bad arguments");
  }
  uint32_t id = isere_socket_unpark(__vm(), key, len);
  isere_free(key);
  return jerry_number(id);
}

NATIVE(__n_socket_close)
{
  isere_socket_close(__arg_u32(args, argc, 0));
  return jerry_undefined();
}

NATIVE(__n_url_split)
{
  size_t len = 0;
  char *s = __cstring(__arg(args, argc, 0), &len);
  if (s == NULL) {
    return jerry_throw_sz(JERRY_ERROR_TYPE, "not a string");
  }
  http_span_t parts[5];
  jerry_value_t result;
  if (isere_js_url_split(s, len, parts) < 0) {
    result = jerry_null();
  } else {
    // the scheme lower-cased, as URL.protocol is
    for (uint32_t i = 0; i < parts[0].len; i++) {
      if (s[i] >= 'A' && s[i] <= 'Z') s[i] = (char)(s[i] - 'A' + 'a');
    }
    result = jerry_array(5);
    for (uint32_t i = 0; i < 5; i++) {
      jerry_value_t v = __string(s + parts[i].off, parts[i].len);
      jerry_value_free(jerry_object_set_index(result, i, v));
      jerry_value_free(v);
    }
  }
  isere_free(s);
  return result;
}

NATIVE(__n_random_fill)
{
  size_t len = 0;
  uint8_t *p = __bytes(__arg(args, argc, 0), &len);
  if (p == NULL) {
    return jerry_throw_sz(JERRY_ERROR_TYPE, "not a Uint8Array");
  }
  if (len > 65536) {
    return jerry_throw_sz(JERRY_ERROR_RANGE, "getRandomValues: more than 65536 bytes");
  }
  if (isere_crypto_random(p, len) < 0) {
    return jerry_throw_sz(JERRY_ERROR_COMMON, "no randomness available");
  }
  return jerry_undefined();
}

NATIVE(__n_fetch)
{
  if (argc < 5 || !jerry_value_is_function(args[4])) {
    return jerry_throw_sz(JERRY_ERROR_TYPE, "callback is not a function");
  }

  isere_fetch_request_t r;
  memset(&r, 0, sizeof(r));
  char *method = __cstring(args[0], &r.method_len);
  char *url = __cstring(args[1], &r.url_len);
  r.method = method;
  r.url = url;

  jerry_length_t n = jerry_value_is_array(args[2]) ? jerry_array_length(args[2]) : 0;
  size_t count = n / 2;
  char **names = isere_calloc(count + 1, sizeof(char *));
  char **values = isere_calloc(count + 1, sizeof(char *));
  size_t *name_lens = isere_calloc(count + 1, sizeof(size_t));
  size_t *value_lens = isere_calloc(count + 1, sizeof(size_t));
  jerry_value_t result = jerry_undefined();
  char *body_s = NULL;

  if (method == NULL || url == NULL || names == NULL || values == NULL || name_lens == NULL || value_lens == NULL) {
    result = jerry_throw_sz(JERRY_ERROR_RANGE, "out of memory");
    goto done;
  }
  for (size_t i = 0; i < count; i++) {
    jerry_value_t name = jerry_object_get_index(args[2], (jerry_length_t)(2 * i));
    jerry_value_t value = jerry_object_get_index(args[2], (jerry_length_t)(2 * i + 1));
    names[i] = __cstring(name, &name_lens[i]);
    values[i] = __cstring(value, &value_lens[i]);
    jerry_value_free(name);
    jerry_value_free(value);
  }
  r.header_names = (const char *const *)names;
  r.header_name_lens = name_lens;
  r.header_values = (const char *const *)values;
  r.header_value_lens = value_lens;
  r.num_headers = count;

  if (jerry_value_is_string(args[3])) {
    body_s = __cstring(args[3], &r.body_len);
    r.body = body_s;
  } else if (jerry_value_is_typedarray(args[3])) {
    r.body = (const char *)__bytes(args[3], &r.body_len);
  }

  jerry_ref_t *ref = isere_malloc(sizeof(jerry_ref_t));
  if (ref == NULL) {
    result = jerry_throw_sz(JERRY_ERROR_RANGE, "out of memory");
    goto done;
  }
  ref->value = jerry_value_copy(args[4]);
  if (isere_fetch_start(__vm(), &r, ref) < 0) {
    result = jerry_throw_sz(JERRY_ERROR_TYPE, "fetch could not start");
  }

done:
  for (size_t i = 0; names != NULL && values != NULL && i < count; i++) {
    isere_free(names[i]);
    isere_free(values[i]);
  }
  isere_free(names);
  isere_free(values);
  isere_free(name_lens);
  isere_free(value_lens);
  isere_free(body_s);
  isere_free(method);
  isere_free(url);
  return result;
}

// isere.asset(): the size of an app asset, or -1
NATIVE(__n_asset_size)
{
  size_t len = 0;
  char *name = __cstring(__arg(args, argc, 0), &len);
  if (name == NULL) {
    return jerry_throw_sz(JERRY_ERROR_TYPE, "asset name");
  }
  const isere_app_module_t *a = isere_app_asset(name, len);
  isere_free(name);
  return jerry_number(a != NULL ? (double)a->source_len : -1.0);
}

// isere.asset().read(): a copy of [offset, offset + length) of an asset, as a Uint8Array
NATIVE(__n_asset_read)
{
  size_t len = 0;
  char *name = __cstring(__arg(args, argc, 0), &len);
  if (name == NULL) {
    return jerry_throw_sz(JERRY_ERROR_TYPE, "asset name");
  }
  const isere_app_module_t *a = isere_app_asset(name, len);
  isere_free(name);
  double offset = argc > 1 ? jerry_value_as_number(args[1]) : 0;
  double length = argc > 2 ? jerry_value_as_number(args[2]) : 0;
  if (a == NULL || !(offset >= 0) || !(length >= 0) || offset + length > (double)a->source_len) {
    return jerry_throw_sz(JERRY_ERROR_RANGE, "asset read out of range");
  }
  jerry_value_t array = jerry_typedarray(JERRY_TYPEDARRAY_UINT8, (jerry_length_t)length);
  size_t n = 0;
  uint8_t *p = __bytes(array, &n);
  if (p != NULL && n > 0) {
    memcpy(p, a->source + (size_t)offset, n);
  }
  return array;
}

NATIVE(__n_spin)
{
  isere_js_spin(argc > 0 ? jerry_value_as_number(args[0]) : 0);
  return jerry_undefined();
}

NATIVE(__n_alloc)
{
  // inside the engine's own heap, like any allocation a handler makes
  double bytes = argc > 0 ? jerry_value_as_number(args[0]) : 0;
  if (bytes > 0) {
    jerry_value_t buffer = jerry_arraybuffer((jerry_length_t)bytes);
    if (jerry_value_is_exception(buffer)) {
      return buffer;
    }
    uint8_t *p = jerry_arraybuffer_data(buffer);
    if (p != NULL) memset(p, 1, (size_t)bytes);
    // free the storage now, as QuickJS's js_free() does, rather than at the next GC
    jerry_value_free(jerry_arraybuffer_detach(buffer));
    jerry_value_free(buffer);
  }
  return jerry_undefined();
}

static void __set_native(jerry_value_t obj, const char *name, jerry_external_handler_t fn)
{
  jerry_value_t f = jerry_function_external(fn);
  jerry_value_free(jerry_object_set_sz(obj, name, f));
  jerry_value_free(f);
}

// a built-in style method (writable, configurable, not enumerable)
static void __define_method(jerry_value_t obj, const char *name, jerry_external_handler_t fn)
{
  jerry_property_descriptor_t desc = jerry_property_descriptor();
  desc.flags = JERRY_PROP_IS_VALUE_DEFINED | JERRY_PROP_IS_WRITABLE_DEFINED | JERRY_PROP_IS_WRITABLE |
    JERRY_PROP_IS_CONFIGURABLE_DEFINED | JERRY_PROP_IS_CONFIGURABLE | JERRY_PROP_IS_ENUMERABLE_DEFINED;
  desc.value = jerry_function_external(fn);
  jerry_value_t key = jerry_string_sz(name);
  jerry_value_free(jerry_object_define_own_prop(obj, key, &desc));
  jerry_value_free(key);
  jerry_property_descriptor_free(&desc);
}

// Uint8Array.fromBase64 / fromHex and Uint8Array.prototype.toBase64 / toHex (ES2026),
// which JerryScript lacks: the C functions are the methods, so they cost no JS heap
static void __define_uint8array_methods(jerry_value_t global)
{
  jerry_value_t ctor = jerry_object_get_sz(global, "Uint8Array");
  jerry_value_t proto = jerry_object_get_sz(ctor, "prototype");
  if (jerry_value_is_object(ctor) && jerry_value_is_object(proto)) {
    __define_method(ctor, "fromBase64", __n_from_base64);
    __define_method(ctor, "fromHex", __n_from_hex);
    __define_method(proto, "toBase64", __n_to_base64);
    __define_method(proto, "toHex", __n_to_hex);
  }
  jerry_value_free(proto);
  jerry_value_free(ctor);
}

// ------------------------------------------------------------------ modules

static js_vm_t *__current_vm = NULL;

static js_vm_t *__vm(void)
{
  return __current_vm;
}

// ------------------------------------------------------------------ Postgres (include/pg.h)

static jerry_value_t __pg_error(const char *error)
{
  return jerry_throw_sz(JERRY_ERROR_TYPE, error);
}

// what was written, as a Uint8Array
static jerry_value_t __pg_written(isere_pg_writer_t *w)
{
  jerry_value_t out = w->error != NULL ? __pg_error(w->error) : __uint8array(w->b, w->len);
  isere_free(w->b);
  return out;
}

static void __pg_put_string(isere_pg_writer_t *w, jerry_value_t v)
{
  size_t len = 0;
  char *s = __cstring(v, &len);
  if (s == NULL) {
    w->error = "out of memory";
    return;
  }
  isere_pg_string(w, s, len);
  isere_free(s);
}

static jerry_value_t __pg_message(const jerry_value_t args[], jerry_length_t argc)
{
  isere_pg_writer_t w = { 0 };
  isere_pg_begin(&w, (char)__arg_u32(args, argc, 1));
  for (jerry_length_t i = 2; i < argc; i++) {
    size_t len = 0;
    if (jerry_value_is_number(args[i])) {
      isere_pg_int32(&w, (uint32_t)(int32_t)jerry_value_as_number(args[i]));
    } else if (jerry_value_is_typedarray(args[i])) {
      uint8_t *p = __bytes(args[i], &len);
      isere_pg_bytes(&w, p, len);
    } else {
      __pg_put_string(&w, args[i]);
    }
  }
  isere_pg_end(&w);
  return __pg_written(&w);
}

static jerry_value_t __pg_query(jerry_value_t text, jerry_value_t params)
{
  isere_pg_writer_t w = { 0 };
  uint32_t n = jerry_array_length(params) / 2;
  if (n > 65535) {
    return __pg_error("a query takes 65535 parameters at most");
  }
  isere_pg_begin(&w, 'P');
  isere_pg_string(&w, "", 0);
  __pg_put_string(&w, text);
  isere_pg_int16(&w, n);
  for (uint32_t i = 0; i < n; i++) {
    jerry_value_t type = jerry_object_get_index(params, i * 2 + 1);
    isere_pg_int32(&w, (uint32_t)jerry_value_as_number(type));
    jerry_value_free(type);
  }
  isere_pg_end(&w);
  isere_pg_begin(&w, 'B');
  isere_pg_bytes(&w, "\0\0\0\0", 4);               // no names, every value as text
  isere_pg_int16(&w, n);
  for (uint32_t i = 0; i < n; i++) {
    jerry_value_t v = jerry_object_get_index(params, i * 2);
    size_t len = 0;
    char *s = jerry_value_is_null(v) ? NULL : __cstring(v, &len);
    if (s == NULL && !jerry_value_is_null(v)) {
      w.error = "out of memory";
    }
    isere_pg_int32(&w, s != NULL ? (uint32_t)len : UINT32_MAX);
    isere_pg_bytes(&w, s, len);
    isere_free(s);
    jerry_value_free(v);
  }
  isere_pg_int16(&w, 0);
  isere_pg_end(&w);
  isere_pg_bytes(&w, "D\0\0\0\6P\0E\0\0\0\11\0\0\0\0\0S\0\0\0\4", 22);   // Describe, Execute, Sync
  return __pg_written(&w);
}

static jerry_value_t __pg_value(uint32_t type, const uint8_t *p, size_t len)
{
  switch (isere_pg_kind(type)) {
    case ISERE_PG_AS_BOOL: return jerry_boolean(len == 1 && p[0] == 't');
    case ISERE_PG_AS_NUMBER: {
      int32_t n;
      if (isere_pg_integer(p, len, &n)) {
        return jerry_number(n);
      }
      jerry_value_t s = __string((const char *)p, len), v = jerry_value_to_number(s);
      jerry_value_free(s);
      return v;
    }
    case ISERE_PG_AS_BYTES: {
      if (len < 2 || p[0] != '\\' || p[1] != 'x') break;
      jerry_value_t out = jerry_typedarray(JERRY_TYPEDARRAY_UINT8, (jerry_length_t)(len / 2 - 1));
      size_t n = 0;
      uint8_t *to = jerry_value_is_exception(out) ? NULL : __bytes(out, &n);
      if (to != NULL && isere_pg_bytea(p, len, to) < 0) {
        jerry_value_free(out);
        return __pg_error("bad bytea from the server");
      }
      return out;
    }
    default: break;
  }
  return __string((const char *)p, len);
}

// (buffer, pos, names, types, rows, arrays)
static jerry_value_t __pg_rows(const uint8_t *b, size_t len, size_t pos, const jerry_value_t *a)
{
  isere_pg_reader_t r;
  uint32_t columns = jerry_array_length(a[0]);
  uint32_t count = jerry_array_length(a[2]);
  int arrays = jerry_value_to_boolean(a[3]);
  while (pos < len && b[pos] == 'D' && isere_pg_next(b, len, pos, &r) == 1) {
    uint32_t n = isere_pg_get16(&r);
    jerry_value_t row = arrays ? jerry_array(0) : jerry_object();
    for (uint32_t i = 0; i < n && i < columns; i++) {
      size_t size = 0;
      const uint8_t *p = isere_pg_value(&r, &size);
      jerry_value_t v;
      if (p == NULL) {
        v = jerry_null();
      } else {
        jerry_value_t type = jerry_object_get_index(a[1], i);
        v = __pg_value((uint32_t)jerry_value_as_number(type), p, size);
        jerry_value_free(type);
      }
      if (jerry_value_is_exception(v)) {
        jerry_value_free(row);
        return v;
      }
      if (arrays) {
        jerry_value_free(jerry_object_set_index(row, i, v));
      } else {
        jerry_value_t name = jerry_object_get_index(a[0], i);
        jerry_value_free(jerry_object_set(row, name, v));
        jerry_value_free(name);
      }
      jerry_value_free(v);
    }
    if (r.bad || n != columns) {
      jerry_value_free(row);
      return __pg_error("bad DataRow from the server");
    }
    jerry_value_free(jerry_object_set_index(a[2], count++, row));
    jerry_value_free(row);
    pos = r.end;
  }
  return jerry_number((double)pos);
}

static jerry_value_t __pg_columns(isere_pg_reader_t *r)
{
  uint32_t n = isere_pg_get16(r);
  jerry_value_t out = jerry_array(0);
  for (uint32_t i = 0; i < n && !r->bad; i++) {
    size_t len = 0;
    const char *name = isere_pg_get_string(r, &len);
    isere_pg_take(r, 6);                             // the table's OID, the column's number
    uint32_t type = (uint32_t)isere_pg_get32(r);
    isere_pg_take(r, 8);                             // size, modifier, format
    jerry_value_t column = jerry_object(), s = __string(name, len), t = jerry_number(type);
    jerry_value_free(jerry_object_set_sz(column, "name", s));
    jerry_value_free(jerry_object_set_sz(column, "type", t));
    jerry_value_free(jerry_object_set_index(out, i, column));
    jerry_value_free(s);
    jerry_value_free(t);
    jerry_value_free(column);
  }
  if (r->bad) {
    jerry_value_free(out);
    return __pg_error("bad RowDescription from the server");
  }
  return out;
}

static jerry_value_t __pg_strings(isere_pg_reader_t *r)
{
  jerry_value_t out = jerry_array(0);
  for (uint32_t i = 0; r->pos < r->end; i++) {
    size_t len = 0;
    const char *s = isere_pg_get_string(r, &len);
    if (r->bad) {
      break;
    }
    jerry_value_t v = __string(s, len);
    jerry_value_free(jerry_object_set_index(out, i, v));
    jerry_value_free(v);
  }
  return out;
}

static jerry_value_t __pg_scram(const jerry_value_t args[], jerry_length_t argc)
{
  size_t password_len = 0, nonce_len = 0, first_len = 0;
  char *password = __cstring(__arg(args, argc, 1), &password_len);
  char *nonce = __cstring(__arg(args, argc, 2), &nonce_len);
  char *first = __cstring(__arg(args, argc, 3), &first_len);
  char final[ISERE_PG_SCRAM_FINAL], verifier[ISERE_PG_SCRAM_VERIFIER];
  const char *error = password == NULL || nonce == NULL || first == NULL ? "out of memory"
    : isere_pg_scram(password, password_len, nonce, nonce_len, first, first_len, final, verifier);
  isere_free(password);
  isere_free(nonce);
  isere_free(first);
  if (error != NULL) {
    return __pg_error(error);
  }
  jerry_value_t out = jerry_array(0), a = jerry_string_sz(final), b = jerry_string_sz(verifier);
  jerry_value_free(jerry_object_set_index(out, 0, a));
  jerry_value_free(jerry_object_set_index(out, 1, b));
  jerry_value_free(a);
  jerry_value_free(b);
  return out;
}

NATIVE(__n_pg)
{
  uint32_t op = __arg_u32(args, argc, 0);
  switch (op) {
    case ISERE_PG_MESSAGE: return __pg_message(args, argc);
    case ISERE_PG_QUERY: return __pg_query(__arg(args, argc, 1), __arg(args, argc, 2));
    case ISERE_PG_SCRAM: return __pg_scram(args, argc);
    case ISERE_PG_DATE: {
      size_t len = 0;
      char *s = __cstring(__arg(args, argc, 1), &len);
      double ms = s != NULL ? isere_pg_date(s, len) : 0.0 / 0.0;
      isere_free(s);
      return jerry_number(ms);
    }
    default: break;
  }
  // the rest read a buffer
  size_t len = 0;
  uint8_t *b = __bytes(__arg(args, argc, 1), &len);
  size_t pos = __arg_u32(args, argc, 2);
  if (b == NULL || pos > len) {
    return __pg_error("pg: bad arguments");
  }
  isere_pg_reader_t r = { b, pos, 0, 0 };
  if (op == ISERE_PG_NEXT) {
    int n = isere_pg_next(b, len, pos, &r);
    return n < 0 ? __pg_error("bad message from the server") : jerry_number(n > 0 ? (double)r.end : 0);
  }
  if (op == ISERE_PG_ROWS && argc >= 7) {
    return __pg_rows(b, len, pos, args + 3);
  }
  r.end = __arg_u32(args, argc, 3);
  if (r.end < pos || r.end > len) {
    return __pg_error("pg: bad arguments");
  }
  return op == ISERE_PG_COLUMNS ? __pg_columns(&r) : __pg_strings(&r);
}

static int __find_module(const char *name, size_t len)
{
  while (len >= 2 && name[0] == '.' && name[1] == '/') {
    name += 2;
    len -= 2;
  }
  for (uint32_t i = 0; i < isere_app.num_modules; i++) {
    const char *m = isere_app.modules[i].name;
    if (strncmp(m, name, len) == 0 && m[len] == '\0') {
      return (int)i;
    }
  }
  return -1;
}

static jerry_value_t __resolve(const jerry_value_t specifier, const jerry_value_t referrer, void *user)
{
  js_vm_t *vm = (js_vm_t *)user;
  size_t len = 0;
  char *name = __cstring(specifier, &len);
  int index = name != NULL ? __find_module(name, len) : -1;
  size_t builtin_len = 0;
  const char *builtin = index < 0 && name != NULL ? isere_js_builtin_module(name, len, &builtin_len) : NULL;
  isere_free(name);
  if (builtin != NULL) {
    if (vm->builtin == 0) {
      jerry_parse_options_t opts;
      opts.options = JERRY_PARSE_MODULE | JERRY_PARSE_HAS_SOURCE_NAME;
      opts.source_name = jerry_value_copy(specifier);
      jerry_value_t module = jerry_parse((const jerry_char_t *)builtin, builtin_len, &opts);
      jerry_value_free(opts.source_name);
      if (jerry_value_is_exception(module)) {
        return module;
      }
      vm->builtin = module;
    }
    return jerry_value_copy(vm->builtin);
  }
  if (index < 0) {
    return jerry_throw_sz(JERRY_ERROR_REFERENCE, "module is not in the app");
  }

  // one instance per module, however many modules import it
  if (vm->modules[index] == 0) {
    const isere_app_module_t *m = &isere_app.modules[index];
    jerry_parse_options_t opts;
    opts.options = JERRY_PARSE_MODULE | JERRY_PARSE_HAS_SOURCE_NAME;
    opts.source_name = jerry_string_sz(m->name);
    jerry_value_t module = jerry_parse((const jerry_char_t *)m->source, m->source_len, &opts);
    jerry_value_free(opts.source_name);
    if (jerry_value_is_exception(module)) {
      return module;
    }
    vm->modules[index] = module;
  }
  return jerry_value_copy(vm->modules[index]);
}

static int __load_route_module(js_vm_t *vm, uint32_t route)
{
  const isere_app_route_t *r = &isere_app.routes[route];
  char src[160];
  int len = snprintf(src, sizeof(src), "import * as ns from '%s';\n__isere_register(%u, ns);\n",
    isere_app.modules[r->module].name, route);
  if (len <= 0 || (size_t)len >= sizeof(src)) {
    return -1;
  }

  jerry_parse_options_t opts;
  opts.options = JERRY_PARSE_MODULE | JERRY_PARSE_HAS_SOURCE_NAME;
  opts.source_name = jerry_string_sz("<isere>");
  jerry_value_t module = jerry_parse((const jerry_char_t *)src, (size_t)len, &opts);
  jerry_value_free(opts.source_name);

  int ret = -1;
  if (jerry_value_is_exception(module)) {
    __print_exception(module, "<isere>");
    jerry_value_free(module);
    return -1;
  }

  jerry_value_t linked = jerry_module_link(module, __resolve, vm);
  if (jerry_value_is_exception(linked)) {
    __print_exception(linked, isere_app.modules[r->module].name);
  } else {
    jerry_value_t result = jerry_module_evaluate(module);
    if (jerry_value_is_exception(result)) {
      __print_exception(result, isere_app.modules[r->module].name);
    } else {
      ret = 0;
    }
    jerry_value_free(result);
  }
  jerry_value_free(linked);
  jerry_value_free(module);

  jerry_value_t jobs = jerry_run_jobs();
  if (jerry_value_is_exception(jobs)) {
    __print_exception(jobs, "job");
  }
  jerry_value_free(jobs);
  return ret;
}

// ------------------------------------------------------------------ instance

static uint32_t __elapsed(uint64_t *since)
{
  uint64_t now = platform_now_us();
  uint32_t d = (uint32_t)(now - *since);
  *since = now;
  return d;
}

void js_vm_enter(js_vm_t *vm)
{
  vm->prev = __current_vm;
  __current_vm = vm;
  __current = vm->context;
  if (!vm->dead) {
    isere_jerry_set_stack_base(STACK_HERE());
    vm->arena_used = __heap_used();
  }
}

void js_vm_leave(js_vm_t *vm)
{
  if (!vm->dead) {
    size_t used = __heap_used();
    isere_mem_account_external((int64_t)used - (int64_t)vm->arena_used);
    vm->arena_used = used;
  }
  __current_vm = vm->prev;
  __current = __current_vm != NULL ? __current_vm->context : NULL;
}

static void __promise_context(jerry_promise_event_type_t event, jerry_value_t object,
  jerry_value_t value, void *opaque)
{
  if (event == JERRY_PROMISE_EVENT_AFTER_REACTION_JOB || event == JERRY_PROMISE_EVENT_ASYNC_AFTER_RESOLVE ||
      event == JERRY_PROMISE_EVENT_ASYNC_AFTER_REJECT) {
    isere_js_job_leave();
    return;
  }
  if (!jerry_value_is_object(object)) {
    return;
  }
  jerry_value_t key = jerry_string_sz("isere:job-owner");
  if (event == JERRY_PROMISE_EVENT_CREATE || event == JERRY_PROMISE_EVENT_ASYNC_AWAIT) {
    jerry_value_t owner = jerry_number(isere_js_job_owner());
    jerry_object_set_internal(object, key, owner);
    jerry_value_free(owner);
  } else {
    jerry_value_t owner = jerry_object_get_internal(object, key);
    isere_js_job_enter(jerry_value_is_number(owner) ? (uint32_t)jerry_value_as_number(owner) : 0);
    jerry_value_free(owner);
  }
  jerry_value_free(key);
}

js_vm_t *js_vm_new(uint32_t phase_us[ISERE_PHASE_COUNT])
{
  if (!__crypto_ready) {
    isere_crypto_init();
    __crypto_ready = 1;
  }

  uint64_t t = platform_now_us();
  js_vm_t *vm = isere_calloc(1, sizeof(js_vm_t));
  if (vm == NULL) {
    return NULL;
  }
  vm->modules = isere_calloc(isere_app.num_modules + 1, sizeof(jerry_value_t));
  vm->resident = isere_calloc(isere_app.num_modules + 1, sizeof(size_t));
  if (vm->modules == NULL || vm->resident == NULL) {
    isere_free(vm->modules);
    isere_free(vm->resident);
    isere_free(vm);
    return NULL;
  }

  // jerry_init() takes the context through jerry_port_context_alloc()
  js_vm_t *outer = __current_vm;
  jerry_context_t *outer_context = __current;
  __next_context = isere_malloc(__context_total());
  if (__next_context == NULL) {
    isere_free(vm->modules);
    isere_free(vm->resident);
    isere_free(vm);
    return NULL;
  }
  __current = NULL;
  jerry_init(JERRY_INIT_EMPTY);
  jerry_promise_on_event(JERRY_PROMISE_EVENT_FILTER_CREATE | JERRY_PROMISE_EVENT_FILTER_REACTION_JOB |
    JERRY_PROMISE_EVENT_FILTER_ASYNC_MAIN | JERRY_PROMISE_EVENT_FILTER_ASYNC_REACTION_JOB, __promise_context, NULL);
  vm->context = __current;
  vm->prev = outer;
  __current_vm = vm;
  isere_jerry_set_stack_base(STACK_HERE());
  jerry_halt_handler(HALT_INTERVAL, __halt, NULL);
  jerry_arraybuffer_allocator(__arraybuffer_alloc, __arraybuffer_free, NULL);
  phase_us[ISERE_PHASE_RUNTIME] += __elapsed(&t);

  // a JerryScript context comes with its realm and built-ins
  jerry_value_t global = jerry_current_realm();
  phase_us[ISERE_PHASE_CONTEXT] += __elapsed(&t);

  __define_uint8array_methods(global);
  jerry_value_t natives = jerry_object();
  __set_native(natives, "log", __n_log);
  __set_native(natives, "setTimer", __n_set_timer);
  __set_native(natives, "clearTimer", __n_clear_timer);
  __set_native(natives, "now", __n_now);
  __set_native(natives, "utf8Encode", __n_utf8_encode);
  __set_native(natives, "utf8Decode", __n_utf8_decode);
  __set_native(natives, "atob", __n_atob);
  __set_native(natives, "part", __n_part);
  __set_native(natives, "btoa", __n_btoa);
  __set_native(natives, "respond", __n_respond);
  __set_native(natives, "runEnded", __n_run_ended);
  __set_native(natives, "wsSend", __n_ws_send);
  __set_native(natives, "wsClose", __n_ws_close);
  __set_native(natives, "verify", __n_verify);
  __set_native(natives, "digest", __n_digest);
  __set_native(natives, "hmac", __n_hmac);
  __set_native(natives, "pbkdf2", __n_pbkdf2);
  __set_native(natives, "requestBody", __n_request_body);
  __set_native(natives, "urlSplit", __n_url_split);
  __set_native(natives, "socketOpen", __n_socket_open);
  __set_native(natives, "socketWrite", __n_socket_write);
  __set_native(natives, "socketRead", __n_socket_read);
  __set_native(natives, "socketClose", __n_socket_close);
  __set_native(natives, "socketStartTls", __n_socket_start_tls);
  __set_native(natives, "socketPark", __n_socket_park);
  __set_native(natives, "socketUnpark", __n_socket_unpark);
  __set_native(natives, "randomFill", __n_random_fill);
  __set_native(natives, "fetch", __n_fetch);
  __set_native(natives, "spin", __n_spin);
  __set_native(natives, "alloc", __n_alloc);
  __set_native(natives, "assetSize", __n_asset_size);
  __set_native(natives, "assetRead", __n_asset_read);
  __set_native(natives, "pg", __n_pg);

  size_t config_len = 0, overrides_len = 0;
  const char *config = isere_js_config(&config_len);
  const char *overrides = isere_js_config_overrides(&overrides_len);
  jerry_value_t v = __string(config, config_len);
  jerry_value_free(jerry_object_set_sz(natives, "config", v));
  jerry_value_free(v);
  v = overrides != NULL ? __string(overrides, overrides_len) : jerry_undefined();
  jerry_value_free(jerry_object_set_sz(natives, "overrides", v));
  jerry_value_free(v);
  v = jerry_boolean(isere_js_lazy());
  jerry_value_free(jerry_object_set_sz(natives, "lazy", v));
  jerry_value_free(v);
  jerry_value_free(jerry_object_set_sz(global, "__isere", natives));
  jerry_value_free(natives);

  jerry_parse_options_t opts;
  opts.options = JERRY_PARSE_HAS_SOURCE_NAME;
  opts.source_name = jerry_string_sz("prelude.js");
  jerry_value_t script = jerry_parse((const jerry_char_t *)isere_app.prelude, isere_app.prelude_len, &opts);
  jerry_value_free(opts.source_name);
  int ok = 0;
  if (jerry_value_is_exception(script)) {
    __print_exception(script, "prelude.js");
  } else {
    jerry_value_t r = jerry_run(script);
    if (jerry_value_is_exception(r)) {
      __print_exception(r, "prelude.js");
    } else {
      vm->dispatch = jerry_object_get_sz(global, "__isere_dispatch");
      ok = jerry_value_is_function(vm->dispatch);
      if (ok) {
        vm->ws_dispatch = jerry_object_get_sz(vm->dispatch, "ws");
        vm->scheduled = jerry_object_get_sz(vm->dispatch, "scheduled");
        ok = jerry_value_is_function(vm->ws_dispatch) && jerry_value_is_function(vm->scheduled);
      }
    }
    jerry_value_free(r);
  }
  jerry_value_free(script);
  jerry_value_free(jerry_object_delete_sz(global, "__isere"));
  jerry_value_free(jerry_object_delete_sz(global, "__isere_dispatch"));
  phase_us[ISERE_PHASE_POLYFILLS] += __elapsed(&t);

  if (ok) {
    for (uint32_t i = 0; i < isere_app.num_routes; i++) {
      const isere_app_route_t *r = &isere_app.routes[i];
      if (r->kind != ISERE_ROUTE_JS) {
        continue;
      }
      // collect around the load, so garbage from earlier work doesn't hide its cost
      jerry_heap_gc(JERRY_GC_PRESSURE_HIGH);
      size_t before = __heap_used();
      GUARD(vm, __load_route_module(vm, i), (void)0);
      if (vm->dead) {
        break;
      }
      jerry_heap_gc(JERRY_GC_PRESSURE_HIGH);
      size_t after = __heap_used();
      if (vm->resident[r->module] == 0 && after > before) {
        vm->resident[r->module] = after - before;
      }
    }
  }
  jerry_value_free(jerry_object_delete_sz(global, "__isere_register"));
  jerry_value_free(global);
  phase_us[ISERE_PHASE_MODULE] += __elapsed(&t);

  if (!vm->dead) {
    vm->arena_used = __heap_used();
  }
  __current_vm = outer;
  __current = outer_context;

  if (!ok || vm->dead) {
    js_vm_free(vm);
    return NULL;
  }
  return vm;
}

uint32_t js_vm_free(js_vm_t *vm)
{
  js_vm_t *outer = __current_vm;
  jerry_context_t *outer_context = __current;
  __current_vm = vm;
  __current = vm->context;

  if (vm->dead) {
    // the engine's state may be half-updated: drop the arena without touching it
    isere_free(vm->context);
  } else {
    jerry_value_free(vm->dispatch);
    jerry_value_free(vm->ws_dispatch);
    jerry_value_free(vm->scheduled);
    for (uint32_t i = 0; i < isere_app.num_modules; i++) {
      if (vm->modules[i] != 0) {
        jerry_value_free(vm->modules[i]);
      }
    }
    if (vm->builtin != 0) {
      jerry_value_free(vm->builtin);
    }
    // jerry_cleanup() releases the whole arena, so nothing can be left behind
    jerry_cleanup();
  }

  __current_vm = outer == vm ? NULL : outer;
  __current = outer_context == vm->context ? NULL : outer_context;
  isere_free(vm->modules);
  isere_free(vm->resident);
  isere_free(vm);
  return 0;
}

size_t js_vm_module_resident(js_vm_t *vm, int module)
{
  return module >= 0 ? vm->resident[module] : 0;
}

static int __dispatch(js_vm_t *vm, isere_request_t *req)
{
  const char *buf = req->buf;
  const http_request_head_t *head = req->head;

  // names lower-cased and repeats merged here, so the prelude adopts the arrays as its
  // Headers instead of appending one header at a time (which costs ~7 ms on a board)
  size_t count = 0;
  isere_js_header_t *hs = isere_js_request_headers(req, &count);
  if (hs == NULL && count > 0) {
    return -1;
  }
  jerry_value_t names = jerry_array((jerry_length_t)count);
  jerry_value_t values = jerry_array((jerry_length_t)count);
  for (size_t i = 0; i < count; i++) {
    jerry_value_t name = __string(hs[i].name, hs[i].name_len);
    jerry_value_t value = __string(hs[i].value, hs[i].value_len);
    jerry_value_free(jerry_object_set_index(names, (jerry_length_t)i, name));
    jerry_value_free(jerry_object_set_index(values, (jerry_length_t)i, value));
    jerry_value_free(name);
    jerry_value_free(value);
  }
  isere_free(hs);

  jerry_value_t args[8] = {
    jerry_number(req->route),
    jerry_number(req->id),
    __string(buf + head->method.off, head->method.len),
    __string(buf + head->path.off, head->path.len),
    __string(buf + head->query.off, head->query.len),
    names,
    values,
    // the body stays in the receive buffer until the handler reads it (requestBody)
    jerry_number((double)req->body.len),
  };

  jerry_value_t undefined = jerry_undefined();
  jerry_value_t r = jerry_call(vm->dispatch, undefined, args, 8);
  for (int i = 0; i < 8; i++) {
    jerry_value_free(args[i]);
  }
  int ret = 0;
  if (jerry_value_is_exception(r)) {
    __print_exception(r, "dispatch");
    ret = -1;
  }
  jerry_value_free(r);
  return ret;
}

static int __scheduled(js_vm_t *vm, isere_request_t *req)
{
  jerry_value_t args[4] = {
    jerry_number(req->route),
    jerry_number(req->id),
    jerry_string_sz(req->cron),
    jerry_number((double)req->scheduled_ms),
  };
  jerry_value_t undefined = jerry_undefined();
  jerry_value_t r = jerry_call(vm->scheduled, undefined, args, 4);
  for (int i = 0; i < 4; i++) {
    jerry_value_free(args[i]);
  }
  int ret = 0;
  if (jerry_value_is_exception(r)) {
    __print_exception(r, "scheduled");
    ret = -1;
  }
  jerry_value_free(r);
  return ret;
}

static int __run_job(js_vm_t *vm)
{
  // JerryScript runs the whole queue at once; it stops early only on an exception
  jerry_value_t r = jerry_run_jobs();
  int ran_into_error = jerry_value_is_exception(r);
  if (ran_into_error) {
    __print_exception(r, "job");
  }
  jerry_value_free(r);
  return ran_into_error ? 1 : 0;
}

static int __call(js_vm_t *vm, js_ref_t fn)
{
  // the callback may clear its own timer, which releases `fn`
  jerry_value_t f = jerry_value_copy(((jerry_ref_t *)fn)->value);
  jerry_value_t undefined = jerry_undefined();
  jerry_value_t r = jerry_call(f, undefined, NULL, 0);
  jerry_value_free(f);
  int ret = 0;
  if (jerry_value_is_exception(r)) {
    __print_exception(r, "timer");
    ret = -1;
  }
  jerry_value_free(r);
  return ret;
}

void js_vm_release(js_vm_t *vm, js_ref_t fn)
{
  if (fn == NULL) {
    return;
  }
  if (!vm->dead) {
    jerry_context_t *outer = __current;
    __current = vm->context;
    jerry_value_free(((jerry_ref_t *)fn)->value);
    __current = outer;
  }
  isere_free(fn);
}

size_t js_vm_heap_used(js_vm_t *vm)
{
  if (vm->dead) {
    return 0;
  }
  jerry_context_t *outer = __current;
  __current = vm->context;
  size_t used = __heap_used();
  __current = outer;
  return used;
}

void js_vm_gc(js_vm_t *vm)
{
  if (vm->dead) {
    return;
  }
  jerry_context_t *outer = __current;
  __current = vm->context;
  jerry_heap_gc(JERRY_GC_PRESSURE_HIGH);
  __current = outer;
}

static void __fetch_done(js_vm_t *vm, js_ref_t fn, const isere_fetch_result_t *result)
{
  jerry_value_t args[4];
  jerry_length_t argc;

  if (result->error != NULL) {
    args[0] = jerry_string_sz(result->error);
    argc = 1;
  } else {
    jerry_value_t headers = jerry_array((jerry_length_t)(result->num_headers * 2));
    for (size_t i = 0; i < result->num_headers; i++) {
      const http_header_t *h = &result->headers[i];
      jerry_value_t name = __string(result->buf + h->name.off, h->name.len);
      jerry_value_t value = __string(result->buf + h->value.off, h->value.len);
      jerry_value_free(jerry_object_set_index(headers, (jerry_length_t)(2 * i), name));
      jerry_value_free(jerry_object_set_index(headers, (jerry_length_t)(2 * i + 1), value));
      jerry_value_free(name);
      jerry_value_free(value);
    }
    args[0] = jerry_undefined();
    args[1] = jerry_number(result->status);
    args[2] = headers;
    args[3] = __uint8array((const uint8_t *)result->body, result->body_len);
    argc = 4;
  }

  jerry_value_t f = jerry_value_copy(((jerry_ref_t *)fn)->value);
  jerry_value_t undefined = jerry_undefined();
  jerry_value_t r = jerry_call(f, undefined, args, argc);
  jerry_value_free(f);
  for (jerry_length_t i = 0; i < argc; i++) {
    jerry_value_free(args[i]);
  }
  if (jerry_value_is_exception(r)) {
    __print_exception(r, "fetch callback");
  }
  jerry_value_free(r);
}

static int __ws_event(js_vm_t *vm, uint32_t id, int type, const uint8_t *data, size_t len, int code)
{
  jerry_value_t args[4] = {
    jerry_number(id),
    jerry_number(type),
    type == JS_WS_BINARY ? __uint8array(data, len) : __string((const char *)data, len),
    jerry_number(code),
  };
  jerry_value_t undefined = jerry_undefined();
  jerry_value_t r = jerry_call(vm->ws_dispatch, undefined, args, 4);
  for (int i = 0; i < 4; i++) {
    jerry_value_free(args[i]);
  }
  int ret = 0;
  if (jerry_value_is_exception(r)) {
    __print_exception(r, "websocket");
    ret = -1;
  }
  jerry_value_free(r);
  return ret;
}

int js_vm_ws_event(js_vm_t *vm, uint32_t id, int type, const uint8_t *data, size_t len, int code)
{
  int r = -1;
  if (!vm->dead) {
    GUARD(vm, r = __ws_event(vm, id, type, data, len, code), r = -1);
  }
  return r;
}

static void __callback(js_vm_t *vm, js_ref_t fn, const char *error, const uint8_t *data, size_t len, int kind)
{
  jerry_value_t args[2];
  jerry_length_t argc = 0;
  if (error != NULL) {
    args[argc++] = jerry_string_sz(error);
  } else if (kind != JS_CB_NONE) {
    args[argc++] = jerry_undefined();
    args[argc++] = kind == JS_CB_BYTES ? __uint8array(data, len) : jerry_null();
  }
  jerry_value_t f = jerry_value_copy(((jerry_ref_t *)fn)->value);
  jerry_value_t undefined = jerry_undefined();
  jerry_value_t r = jerry_call(f, undefined, args, argc);
  jerry_value_free(f);
  for (jerry_length_t i = 0; i < argc; i++) {
    jerry_value_free(args[i]);
  }
  if (jerry_value_is_exception(r)) {
    __print_exception(r, "callback");
  }
  jerry_value_free(r);
}

void js_vm_callback(js_vm_t *vm, js_ref_t fn, const char *error, const uint8_t *data, size_t len, int kind)
{
  if (!vm->dead) {
    GUARD(vm, __callback(vm, fn, error, data, len, kind), (void)0);
  }
}

int js_vm_dead(js_vm_t *vm)
{
  return vm->dead;
}

int js_vm_dispatch(js_vm_t *vm, isere_request_t *req)
{
  int r = -1;
  if (!vm->dead) {
    GUARD(vm, r = __dispatch(vm, req), r = -1);
  }
  return r;
}

int js_vm_scheduled(js_vm_t *vm, isere_request_t *req)
{
  int r = -1;
  if (!vm->dead) {
    GUARD(vm, r = __scheduled(vm, req), r = -1);
  }
  return r;
}

int js_vm_run_job(js_vm_t *vm)
{
  int r = 0;
  if (!vm->dead) {
    GUARD(vm, r = __run_job(vm), r = 0);
  }
  return r;
}

int js_vm_call(js_vm_t *vm, js_ref_t fn)
{
  int r = -1;
  if (!vm->dead) {
    GUARD(vm, r = __call(vm, fn), r = -1);
  }
  return r;
}

void js_vm_fetch_done(js_vm_t *vm, js_ref_t fn, const isere_fetch_result_t *result)
{
  if (!vm->dead) {
    GUARD(vm, __fetch_done(vm, fn, result), (void)0);
  }
}
