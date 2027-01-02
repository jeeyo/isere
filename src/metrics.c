#include "metrics.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "platform.h"
#include "mem.h"
#include "engine.h"
#include "app.h"
#include "cron.h"
#include "cron_nodes.h"
#ifdef ISERE_UART_RECORDS
#include "uart_records.h"
#else
#define isere_uart_metrics_record(active) ((void)0)
#endif
#ifdef ISERE_WITH_OTEL
#include "otel.h"
#endif

const char *isere_phase_names[ISERE_PHASE_COUNT] = {
  "runtime", "context", "polyfills", "module", "call", "teardown",
};

typedef struct {
  uint64_t count;
  uint64_t errors;          // 5xx
  uint64_t sum_wall_us;
  uint64_t sum_cpu_ns;
  uint64_t sum_alloc;
  int64_t sum_net;
  uint64_t max_peak;
  uint64_t sum_conn_bytes;
  uint32_t max_conn_bytes;
  uint64_t sum_phase_us[ISERE_PHASE_COUNT];
  size_t resident;
  isere_hist_count_t hist[ISERE_HIST_BUCKETS];
} route_stats_t;

static struct {
  int enabled;
  int ndjson;
  uint32_t num_routes;
  const char *const *methods;
  const char *const *paths;
  route_stats_t *routes;    // num_routes + 1; the last one is ISERE_METRICS_ROUTE_NONE

  uint64_t boot_us;
  uint64_t first_request_us;
  uint32_t boot_phase_us[ISERE_PHASE_COUNT];

  uint64_t conn_events[ISERE_CONN_EVENT_COUNT];
  uint64_t js_instances_created;
  uint64_t js_instances_freed;
  uint64_t js_leftover_objects;
  uint64_t js_leftover_teardowns;
  uint64_t js_restarts;

  uint64_t ws_events[ISERE_WS_EVENT_COUNT];
  uint64_t ws_bytes_in;
  uint64_t ws_bytes_out;
  uint64_t ws_handler_calls;
  uint64_t ws_handler_cpu_ns;
  uint64_t ws_handler_max_wall_us;
  uint64_t ws_handler_timeouts;

  // device CPU utilisation, sampled by isere_metrics_tick()
  uint64_t last_tick_us;
  uint64_t last_busy_ns;
  double cpu_utilisation;
  uint64_t loop_lag_us, loop_max_lag_us;
#ifdef ISERE_WITH_OTEL
  uint64_t loop_samples, loop_sum_lag_us;
  isere_hist_count_t loop_hist[ISERE_HIST_BUCKETS];
#endif

  // ISERE_CPU_CLOCK=thread: the kernel's per-thread CPU clock (exact, a syscall per reading)
  int thread_clock;

  // the running stretch
  isere_request_metrics_t *current;
  uint64_t stretch_cpu_start;
  isere_mem_account_t *saved_account;
} __m;

// CPU time of a stretch. A stretch never blocks (waiting happens between
// stretches, in poll), so the time it holds the httpd task is its CPU time, as
// the cycle counter measures it on the board. The monotonic clock is a vDSO call;
// the thread CPU clock is a syscall, which costs several percent of throughput.
static inline uint64_t __cpu_now(void)
{
  return __m.thread_clock ? platform_task_cpu_ns() : platform_now_ns();
}

// 0 turns accounting off, to measure what it costs (criterion 6). For a board, which has no
// environment: CFLAGS=-DISERE_METRICS=0 when configuring.
#ifndef ISERE_METRICS
#define ISERE_METRICS 1
#endif

static int __env_flag(const char *name, int fallback)
{
  const char *v = getenv(name);
  if (v == NULL || v[0] == '\0') {
    return fallback;
  }
  return v[0] != '0';
}

void isere_metrics_init(uint32_t num_routes, const char *const *methods, const char *const *paths)
{
  memset(&__m, 0, sizeof(__m));
  __m.enabled = __env_flag("ISERE_METRICS", ISERE_METRICS);
  __m.ndjson = __m.enabled && __env_flag("ISERE_NDJSON", 1);
  const char *clock = getenv("ISERE_CPU_CLOCK");
  __m.thread_clock = clock != NULL && strcmp(clock, "thread") == 0;
  __m.num_routes = num_routes;
  __m.methods = methods;
  __m.paths = paths;
  __m.routes = isere_calloc(num_routes + 1, sizeof(route_stats_t));
  __m.last_tick_us = platform_now_us();
  __m.last_busy_ns = platform_busy_cpu_ns();
}

void isere_metrics_deinit(void)
{
  isere_free(__m.routes);
  __m.routes = NULL;
}

int isere_metrics_enabled(void)
{
  return __m.enabled;
}

void isere_metrics_stretch_begin(isere_request_metrics_t *m)
{
  if (__m.current != NULL) {
    isere_metrics_stretch_end();
  }
  if (m == NULL || !__m.enabled) {
    return;
  }
  __m.current = m;
  __m.saved_account = isere_mem_get_account();
  isere_mem_set_account(&m->mem);
  __m.stretch_cpu_start = __cpu_now();
}

void isere_metrics_stretch_end(void)
{
  if (__m.current == NULL) {
    return;
  }
  __m.current->cpu_ns += __cpu_now() - __m.stretch_cpu_start;
  isere_mem_set_account(__m.saved_account);
  __m.saved_account = NULL;
  __m.current = NULL;
}

isere_request_metrics_t *isere_metrics_current(void)
{
  return __m.current;
}

#ifndef ISERE_WITH_OTEL
static
#endif
int isere_metrics_bucket(uint64_t us)
{
  if (us < 4) {
    return (int)us;
  }
  int msb = 63 - __builtin_clzll(us);
  int b = msb * 4 + (int)((us >> (msb - 2)) & 3);
  return b < ISERE_HIST_BUCKETS ? b : ISERE_HIST_BUCKETS - 1;
}

static uint64_t __bucket_value(int b)
{
  if (b < 4) {
    return (uint64_t)b;
  }
  int msb = b / 4;
  uint64_t lo = (uint64_t)(4 + b % 4) << (msb - 2);
  uint64_t width = 1ull << (msb - 2);
  return lo + width / 2;
}

static uint64_t __percentile(const route_stats_t *r, double q)
{
  if (r->count == 0) {
    return 0;
  }
  uint64_t rank = (uint64_t)(q * (double)r->count + 0.5);
  if (rank < 1) rank = 1;
  uint64_t seen = 0;
  for (int b = 0; b < ISERE_HIST_BUCKETS; b++) {
    seen += r->hist[b];
    if (seen >= rank) {
      return __bucket_value(b);
    }
  }
  return __bucket_value(ISERE_HIST_BUCKETS - 1);
}

static route_stats_t *__route(int route)
{
  if (__m.routes == NULL) {
    return NULL;
  }
  if (route < 0 || (uint32_t)route >= __m.num_routes) {
    return &__m.routes[__m.num_routes];
  }
  return &__m.routes[route];
}

void isere_metrics_record(int route, int status, const char *path, size_t path_len,
  const isere_request_metrics_t *m)
{
  if (!__m.enabled) {
    return;
  }
  route_stats_t *r = __route(route);
  if (r == NULL) {
    return;
  }

  r->count++;
  if (status >= 500) r->errors++;
  r->sum_wall_us += m->wall_us;
  r->sum_cpu_ns += m->cpu_ns;
  r->sum_alloc += m->mem.allocated;
  r->sum_net += m->mem.net;
  if (m->mem.peak_in_use > r->max_peak) r->max_peak = m->mem.peak_in_use;
  r->sum_conn_bytes += m->conn_bytes;
  if (m->conn_bytes > r->max_conn_bytes) r->max_conn_bytes = m->conn_bytes;
  for (int i = 0; i < ISERE_PHASE_COUNT; i++) {
    r->sum_phase_us[i] += m->phase_us[i];
  }
  r->hist[isere_metrics_bucket(m->wall_us)]++;

  if (__m.ndjson) {
    isere_uart_metrics_record(true);
    // the request's own path (JSON-escaped), or (unrouted) for what never reached a route
    fputs("{\"t\":\"req\",\"path\":\"", stdout);
    if (route < 0 || (uint32_t)route >= __m.num_routes || path_len == 0) {
      fputs("(unrouted)", stdout);
    } else {
      for (size_t i = 0; i < path_len; i++) {
        unsigned char c = (unsigned char)path[i];
        if (c == '"' || c == '\\') printf("\\%c", c);
        else if (c < 0x20) printf("\\u%04x", c);
        else putchar(c);
      }
    }
    printf("\",\"status\":%d,\"wall_us\":%" PRIu64 ",\"cpu_us\":%" PRIu64
      ",\"alloc\":%" PRIu64 ",\"peak\":%zu,\"net\":%" PRId64 ",\"conn_bytes\":%" PRIu32
      ",\"call_us\":%" PRIu32 "}\n",
      status, m->wall_us, m->cpu_ns / 1000, m->mem.allocated, m->mem.peak_in_use, m->mem.net,
      m->conn_bytes, m->phase_us[ISERE_PHASE_CALL]);
    fflush(stdout);
    isere_uart_metrics_record(false);
  }
}

void isere_metrics_cron(const char *expression, uint64_t scheduled_ms, int status,
  const isere_request_metrics_t *m)
{
  if (__m.ndjson) {
    isere_uart_metrics_record(true);
    printf("{\"t\":\"cron\",\"cron\":\"%s\",\"scheduled_ms\":%" PRIu64 ",\"status\":%d,\"wall_us\":%" PRIu64
      ",\"cpu_us\":%" PRIu64 ",\"alloc\":%" PRIu64 ",\"peak\":%zu,\"net\":%" PRId64 "}\n",
      expression, scheduled_ms, status, m->wall_us, m->cpu_ns / 1000, m->mem.allocated, m->mem.peak_in_use,
      m->mem.net);
    fflush(stdout);
    isere_uart_metrics_record(false);
  }
}

void isere_metrics_mark_boot(uint64_t boot_us)
{
  __m.boot_us = boot_us;
}

void isere_metrics_mark_phase_boot(isere_phase_t phase, uint32_t us)
{
  __m.boot_phase_us[phase] += us;
}

void isere_metrics_mark_first_request(void)
{
  if (__m.first_request_us == 0) {
    __m.first_request_us = platform_now_us();
  }
}

void isere_metrics_route_resident(int route, size_t bytes)
{
  route_stats_t *r = __route(route);
  if (r != NULL) {
    r->resident = bytes;
  }
}

void isere_metrics_conn(isere_conn_event_t event)
{
  __m.conn_events[event]++;
}

void isere_metrics_ws(isere_ws_event_t event, size_t bytes)
{
  __m.ws_events[event]++;
  if (event == ISERE_WS_MESSAGE_IN) {
    __m.ws_bytes_in += bytes;
  } else if (event == ISERE_WS_MESSAGE_OUT) {
    __m.ws_bytes_out += bytes;
  }
}

void isere_metrics_ws_handler(uint64_t cpu_ns, uint64_t wall_us, int timed_out)
{
  __m.ws_handler_calls++;
  __m.ws_handler_cpu_ns += cpu_ns;
  if (wall_us > __m.ws_handler_max_wall_us) {
    __m.ws_handler_max_wall_us = wall_us;
  }
  if (timed_out) {
    __m.ws_handler_timeouts++;
  }
}

void isere_metrics_js_leftover_objects(uint32_t count)
{
  __m.js_leftover_objects += count;
  if (count > 0) {
    __m.js_leftover_teardowns++;
  }
}

void isere_metrics_js_instance(int created)
{
  if (created) {
    __m.js_instances_created++;
  } else {
    __m.js_instances_freed++;
  }
}

void isere_metrics_js_restart(void)
{
  __m.js_restarts++;
}

void isere_metrics_loop_lag(uint64_t lag_us)
{
  __m.loop_lag_us = lag_us;
  if (lag_us > __m.loop_max_lag_us) {
    __m.loop_max_lag_us = lag_us;
  }
#ifdef ISERE_WITH_OTEL
  __m.loop_samples++;
  __m.loop_sum_lag_us += lag_us;
  __m.loop_hist[isere_metrics_bucket(lag_us)]++;
#endif
}

void isere_metrics_tick(void)
{
  uint64_t now = platform_now_us();
  uint64_t busy = platform_busy_cpu_ns();
  uint64_t wall_ns = (now - __m.last_tick_us) * 1000;
  if (wall_ns > 0) {
    __m.cpu_utilisation = (double)(busy - __m.last_busy_ns) / (double)wall_ns;
  }
  __m.last_tick_us = now;
  __m.last_busy_ns = busy;

  if (__m.ndjson) {
    isere_uart_metrics_record(true);
    isere_mem_stats_t mem;
    isere_mem_get_stats(&mem);
    printf("{\"t\":\"dev\",\"uptime_ms\":%" PRIu64 ",\"cpu\":%.4f,\"heap_free\":%zu,\"heap_min_free\":%zu"
      ",\"heap_in_use\":%zu}\n",
      (now - __m.boot_us) / 1000, __m.cpu_utilisation, isere_mem_free(), isere_mem_min_free(), mem.in_use);
    fflush(stdout);
    isere_uart_metrics_record(false);
  }
#ifdef ISERE_WITH_OTEL
  if (__m.enabled) {
    isere_otel_tick();
  }
#endif
}

int isere_metrics_server_timing(const isere_request_metrics_t *m, char *buf, size_t len)
{
  // durations in milliseconds as the header defines them; byte counts go in desc
  int n = snprintf(buf, len,
    "wall;dur=%.3f, cpu;dur=%.3f, alloc;desc=\"%" PRIu64 "\", peak;desc=\"%zu\", net;desc=\"%" PRId64 "\", conn;desc=\"%" PRIu32 "\"",
    (double)m->wall_us / 1000.0, (double)m->cpu_ns / 1e6, m->mem.allocated, m->mem.peak_in_use, m->mem.net, m->conn_bytes);
  if (n < 0 || (size_t)n >= len) {
    return 0;
  }
  return n;
}

typedef struct {
  char *data;
  size_t len;
  size_t cap;
  int failed;
} json_buf_t;

static void __append(json_buf_t *b, const char *fmt, ...)
{
  if (b->failed) {
    return;
  }
  for (;;) {
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(b->data + b->len, b->cap - b->len, fmt, args);
    va_end(args);
    if (n < 0) {
      b->failed = 1;
      return;
    }
    if ((size_t)n < b->cap - b->len) {
      b->len += (size_t)n;
      return;
    }
    size_t cap = b->cap * 2 + (size_t)n;
    char *data = isere_realloc(b->data, cap);
    if (data == NULL) {
      b->failed = 1;
      return;
    }
    b->data = data;
    b->cap = cap;
  }
}

static void __append_phases(json_buf_t *b, const uint64_t *sums, uint64_t count)
{
  __append(b, "{");
  for (int i = 0; i < ISERE_PHASE_COUNT; i++) {
    __append(b, "%s\"%s\":%" PRIu64, i ? "," : "", isere_phase_names[i], count ? sums[i] / count : 0);
  }
  __append(b, "}");
}

char *isere_metrics_json(size_t *len)
{
  json_buf_t b = { isere_malloc(2048), 0, 2048, 0 };
  if (b.data == NULL) {
    return NULL;
  }

  isere_mem_stats_t mem;
  isere_mem_get_stats(&mem);
  uint64_t now = platform_now_us();

  __append(&b, "{\"build\":\"%s\",\"engine\":\"%s\",\"metrics_enabled\":%s,",
    isere_build_id, ISERE_ENGINE_NAME, __m.enabled ? "true" : "false");
  __append(&b, "\"device\":{\"uptime_ms\":%" PRIu64 ",\"watchdog_reset\":%s,\"cpu_utilisation\":%.4f,\"heap_size\":%zu,"
    "\"heap_free\":%zu,\"heap_min_free\":%zu,\"heap_in_use\":%zu,\"heap_peak\":%zu,\"allocations\":%" PRIu64
    ",\"httpd_stack_used\":%zu,\"event_loop_lag_us\":%" PRIu64 ",\"event_loop_max_lag_us\":%" PRIu64 "},",
    (now - __m.boot_us) / 1000, platform_watchdog_caused_reset() ? "true" : "false", __m.cpu_utilisation, mem.heap_size, isere_mem_free(), isere_mem_min_free(),
    mem.in_use, mem.peak_in_use, mem.allocations, platform_stack_used(), __m.loop_lag_us, __m.loop_max_lag_us);

  __append(&b, "\"boot\":{\"to_first_request_ms\":%.3f,\"phases_us\":{",
    __m.first_request_us ? (double)(__m.first_request_us - __m.boot_us) / 1000.0 : 0.0);
  for (int i = 0; i < ISERE_PHASE_COUNT; i++) {
    __append(&b, "%s\"%s\":%" PRIu32, i ? "," : "", isere_phase_names[i], __m.boot_phase_us[i]);
  }
  __append(&b, "}},");

  __append(&b, "\"js\":{\"heap_used\":%zu,\"instances_created\":%" PRIu64 ",\"instances_freed\":%" PRIu64
    ",\"leftover_objects\":%" PRIu64 ",\"leftover_teardowns\":%" PRIu64 ",\"restarts\":%" PRIu64 "},",
    isere_engine_heap_used(), __m.js_instances_created, __m.js_instances_freed, __m.js_leftover_objects,
    __m.js_leftover_teardowns, __m.js_restarts);

  __append(&b, "\"connections\":{\"accepted\":%" PRIu64 ",\"closed\":%" PRIu64 ",\"rejected\":%" PRIu64
    ",\"evicted\":%" PRIu64 ",\"timed_out\":%" PRIu64 "},",
    __m.conn_events[ISERE_CONN_ACCEPTED], __m.conn_events[ISERE_CONN_CLOSED], __m.conn_events[ISERE_CONN_REJECTED],
    __m.conn_events[ISERE_CONN_EVICTED], __m.conn_events[ISERE_CONN_TIMED_OUT]);

  uint64_t calls = __m.ws_handler_calls;
  __append(&b, "\"websockets\":{\"open\":%" PRIu64 ",\"opened\":%" PRIu64 ",\"closed\":%" PRIu64
    ",\"refused\":%" PRIu64 ",\"messages_in\":%" PRIu64 ",\"messages_out\":%" PRIu64 ",\"bytes_in\":%" PRIu64
    ",\"bytes_out\":%" PRIu64 ",\"handler_calls\":%" PRIu64 ",\"mean_handler_cpu_us\":%.1f"
    ",\"max_handler_wall_us\":%" PRIu64 ",\"handler_timeouts\":%" PRIu64 "},",
    __m.ws_events[ISERE_WS_OPENED] - __m.ws_events[ISERE_WS_CLOSED], __m.ws_events[ISERE_WS_OPENED],
    __m.ws_events[ISERE_WS_CLOSED], __m.ws_events[ISERE_WS_REFUSED], __m.ws_events[ISERE_WS_MESSAGE_IN],
    __m.ws_events[ISERE_WS_MESSAGE_OUT], __m.ws_bytes_in, __m.ws_bytes_out, calls,
    calls ? (double)__m.ws_handler_cpu_ns / (double)calls / 1000.0 : 0.0, __m.ws_handler_max_wall_us,
    __m.ws_handler_timeouts);

  __append(&b, "\"crons\":[");
  for (uint32_t i = 0; i < isere_app.num_crons; i++) {
    const isere_cron_stats_t *c = isere_cron_stats(i);
    if (c == NULL) {
      break;
    }
    __append(&b, "%s{\"cron\":\"%s\",\"runs\":%" PRIu32 ",\"failed\":%" PRIu32 ",\"timed_out\":%" PRIu32
      ",\"skipped\":%" PRIu32 ",\"running\":%s,\"last_scheduled_ms\":%" PRIu64 ",\"mean_wall_us\":%" PRIu64
      ",\"max_wall_us\":%" PRIu64 ",\"mean_cpu_us\":%" PRIu64
      ",\"start_delay_samples\":%" PRIu64 ",\"mean_start_delay_us\":%" PRIu64 ",\"max_start_delay_us\":%" PRIu64 "}",
      i ? "," : "", isere_app.crons[i].expression, c->runs, c->failed, c->timed_out, c->skipped,
      c->running ? "true" : "false", c->last_scheduled_ms, c->runs ? c->sum_wall_us / c->runs : 0,
      c->max_wall_us, c->runs ? c->sum_cpu_ns / c->runs / 1000 : 0, c->start_delay_samples,
      c->start_delay_samples ? c->sum_start_delay_us / c->start_delay_samples : 0, c->max_start_delay_us);
  }
  __append(&b, "],");
#ifdef ISERE_WITH_NODES
  char nodes[192];
  isere_cron_nodes_json(nodes, sizeof(nodes));
  __append(&b, "\"nodes\":%s,", nodes);
#endif

  __append(&b, "\"routes\":[");
  for (uint32_t i = 0; i <= __m.num_routes; i++) {
    const route_stats_t *r = &__m.routes[i];
    uint64_t n = r->count;
    if (i < __m.num_routes) {
      __append(&b, "%s{\"method\":\"%s\",\"path\":\"%s\",", i ? "," : "", __m.methods[i], __m.paths[i]);
    } else {
      __append(&b, "%s{\"method\":\"\",\"path\":\"(unrouted)\",", i ? "," : "");
    }
    __append(&b, "\"count\":%" PRIu64 ",\"errors\":%" PRIu64 ",\"p50_us\":%" PRIu64 ",\"p99_us\":%" PRIu64
      ",\"mean_wall_us\":%" PRIu64 ",\"mean_cpu_us\":%" PRIu64 ",\"mean_alloc\":%" PRIu64 ",\"mean_net\":%" PRId64
      ",\"max_peak\":%" PRIu64 ",\"mean_conn_bytes\":%" PRIu64 ",\"max_conn_bytes\":%" PRIu32 ",\"resident\":%zu,\"mean_phase_us\":",
      n, r->errors, __percentile(r, 0.5), __percentile(r, 0.99),
      n ? r->sum_wall_us / n : 0, n ? r->sum_cpu_ns / n / 1000 : 0, n ? r->sum_alloc / n : 0,
      n ? r->sum_net / (int64_t)n : 0, r->max_peak, n ? r->sum_conn_bytes / n : 0, r->max_conn_bytes, r->resident);
    __append_phases(&b, r->sum_phase_us, n);
    __append(&b, "}");
  }
  __append(&b, "]}\n");

  if (b.failed) {
    isere_free(b.data);
    return NULL;
  }
  *len = b.len;
  return b.data;
}

#ifdef ISERE_WITH_OTEL
void isere_metrics_collect(void *ctx, isere_otel_emit_t emit)
{
  if (!__m.enabled) {
    return;
  }
#define POINT(metric_name, metric_unit, metric_kind, metric_value, ...) \
  emit(ctx, &(isere_otel_point_t){ .name = "isere." metric_name, .unit = metric_unit, .kind = metric_kind, \
    .value = (double)(metric_value), .attrs = { __VA_ARGS__ } })
#define GAUGE(name, unit, value) POINT(name, unit, ISERE_OTEL_GAUGE, value, { NULL, NULL })
#define COUNT(name, unit, value) POINT(name, unit, ISERE_OTEL_COUNTER, value, { NULL, NULL })

  isere_mem_stats_t mem;
  isere_mem_get_stats(&mem);
  GAUGE("device.uptime", "s", (platform_now_us() - __m.boot_us) / 1e6);
  GAUGE("device.cpu.utilization", "1", __m.cpu_utilisation);
  GAUGE("device.heap.size", "By", mem.heap_size);
  GAUGE("device.heap.free", "By", isere_mem_free());
  GAUGE("device.heap.min_free", "By", isere_mem_min_free());
  GAUGE("device.heap.used", "By", mem.in_use);
  GAUGE("device.heap.peak", "By", mem.peak_in_use);
  COUNT("device.heap.allocations", "{allocation}", mem.allocations);
  GAUGE("device.http_stack.used", "By", platform_stack_used());
  GAUGE("js.heap.used", "By", isere_engine_heap_used());
  COUNT("js.instances.created", "{instance}", __m.js_instances_created);
  COUNT("js.instances.freed", "{instance}", __m.js_instances_freed);
  COUNT("js.restarts", "{restart}", __m.js_restarts);
  COUNT("js.leftover_objects", "{object}", __m.js_leftover_objects);
  COUNT("js.leftover_teardowns", "{teardown}", __m.js_leftover_teardowns);
  GAUGE("boot.to_first_request", "s", __m.first_request_us ?
    (__m.first_request_us - __m.boot_us) / 1e6 : 0);
  for (int phase = 0; phase < ISERE_PHASE_COUNT; phase++) {
    POINT("boot.phase.duration", "s", ISERE_OTEL_GAUGE, __m.boot_phase_us[phase] / 1e6,
      { "isere.js.phase", isere_phase_names[phase] });
  }

  static const char *const conn_events[] = { "accepted", "closed", "rejected", "evicted", "timed_out" };
  for (int i = 0; i < ISERE_CONN_EVENT_COUNT; i++) {
    POINT("http.connections", "{connection}", ISERE_OTEL_COUNTER, __m.conn_events[i],
      { "isere.connection.event", conn_events[i] });
  }
  GAUGE("websocket.open", "{connection}", __m.ws_events[ISERE_WS_OPENED] - __m.ws_events[ISERE_WS_CLOSED]);
  COUNT("websocket.opened", "{connection}", __m.ws_events[ISERE_WS_OPENED]);
  COUNT("websocket.closed", "{connection}", __m.ws_events[ISERE_WS_CLOSED]);
  COUNT("websocket.refused", "{connection}", __m.ws_events[ISERE_WS_REFUSED]);
  COUNT("websocket.received", "{message}", __m.ws_events[ISERE_WS_MESSAGE_IN]);
  COUNT("websocket.sent", "{message}", __m.ws_events[ISERE_WS_MESSAGE_OUT]);
  COUNT("websocket.bytes_received", "By", __m.ws_bytes_in);
  COUNT("websocket.bytes_sent", "By", __m.ws_bytes_out);
  COUNT("websocket.handler.calls", "{call}", __m.ws_handler_calls);
  COUNT("websocket.handler.cpu", "s", __m.ws_handler_cpu_ns / 1e9);
  GAUGE("websocket.handler.max_duration", "s", __m.ws_handler_max_wall_us / 1e6);
  COUNT("websocket.handler.timeouts", "{timeout}", __m.ws_handler_timeouts);

#define ROUTES(name, unit, kind, value) \
  for (uint32_t i = 0; __m.routes != NULL && i <= __m.num_routes; i++) { \
    const route_stats_t *r = &__m.routes[i]; \
    if (r->count != 0 || r->resident != 0) { \
      POINT("http." name, unit, kind, value, \
        { "http.route", i < __m.num_routes ? __m.paths[i] : "(unrouted)" }, \
        { "isere.route.method", i < __m.num_routes ? __m.methods[i] : "" }); \
    } \
  }
  ROUTES("requests", "{request}", ISERE_OTEL_COUNTER, r->count)
  ROUTES("errors", "{error}", ISERE_OTEL_COUNTER, r->errors)
  ROUTES("request.cpu", "s", ISERE_OTEL_COUNTER, r->sum_cpu_ns / 1e9)
  ROUTES("request.processing_time", "s", ISERE_OTEL_COUNTER, r->sum_wall_us / 1e6)
  ROUTES("request.p50", "s", ISERE_OTEL_GAUGE, __percentile(r, 0.5) / 1e6)
  ROUTES("request.p99", "s", ISERE_OTEL_GAUGE, __percentile(r, 0.99) / 1e6)
  ROUTES("request.allocated", "By", ISERE_OTEL_COUNTER, r->sum_alloc)
  ROUTES("request.net_allocated", "By", ISERE_OTEL_GAUGE, r->sum_net)
  ROUTES("request.max_peak", "By", ISERE_OTEL_GAUGE, r->max_peak)
  ROUTES("request.connection_bytes", "By", ISERE_OTEL_COUNTER, r->sum_conn_bytes)
  ROUTES("request.max_connection_bytes", "By", ISERE_OTEL_GAUGE, r->max_conn_bytes)
  ROUTES("route.resident", "By", ISERE_OTEL_GAUGE, r->resident)
#undef ROUTES

  for (uint32_t i = 0; __m.routes != NULL && i <= __m.num_routes; i++) {
    const route_stats_t *r = &__m.routes[i];
    if (r->count != 0) {
      for (int phase = 0; phase < ISERE_PHASE_COUNT; phase++) {
        POINT("http.request.phase.duration", "s", ISERE_OTEL_COUNTER, r->sum_phase_us[phase] / 1e6,
          { "http.route", i < __m.num_routes ? __m.paths[i] : "(unrouted)" },
          { "isere.js.phase", isere_phase_names[phase] });
      }
    }
  }
#define CRONS(name, unit, kind, value) \
  for (uint32_t i = 0; i < isere_app.num_crons; i++) { \
    const isere_cron_stats_t *c = isere_cron_stats(i); \
    if (c != NULL) { \
      POINT("cron." name, unit, kind, value, { "isere.cron.expression", isere_app.crons[i].expression }); \
    } \
  }
  CRONS("runs", "{run}", ISERE_OTEL_COUNTER, c->runs)
  CRONS("failed", "{run}", ISERE_OTEL_COUNTER, c->failed)
  CRONS("timed_out", "{run}", ISERE_OTEL_COUNTER, c->timed_out)
  CRONS("skipped", "{run}", ISERE_OTEL_COUNTER, c->skipped)
  CRONS("running", "{run}", ISERE_OTEL_GAUGE, c->running)
  CRONS("last_scheduled", "s", ISERE_OTEL_GAUGE, c->last_scheduled_ms / 1e3)
  CRONS("processing_time", "s", ISERE_OTEL_COUNTER, c->sum_wall_us / 1e6)
  CRONS("max_duration", "s", ISERE_OTEL_GAUGE, c->max_wall_us / 1e6)
  CRONS("cpu", "s", ISERE_OTEL_COUNTER, c->sum_cpu_ns / 1e9)
#undef CRONS
  emit(ctx, &(isere_otel_point_t){
    .name = "isere.event_loop.lag", .unit = "s", .kind = ISERE_OTEL_HISTOGRAM,
    .histogram = { __m.loop_hist, __m.loop_samples, __m.loop_sum_lag_us },
  });
  for (uint32_t i = 0; __m.routes != NULL && i <= __m.num_routes; i++) {
    const route_stats_t *r = &__m.routes[i];
    if (r->count != 0) {
      emit(ctx, &(isere_otel_point_t){
        .name = "isere.http.request.duration", .unit = "s", .kind = ISERE_OTEL_HISTOGRAM,
        .attrs = { { "http.route", i < __m.num_routes ? __m.paths[i] : "(unrouted)" },
          { "isere.route.method", i < __m.num_routes ? __m.methods[i] : "" } },
        .histogram = { r->hist, r->count, r->sum_wall_us },
      });
    }
  }
  for (uint32_t i = 0; i < isere_app.num_crons; i++) {
    const isere_cron_stats_t *c = isere_cron_stats(i);
    if (c != NULL) {
      emit(ctx, &(isere_otel_point_t){
        .name = "isere.cron.start_delay", .unit = "s", .kind = ISERE_OTEL_HISTOGRAM,
        .attrs = { { "isere.cron.expression", isere_app.crons[i].expression } },
        .histogram = { c->start_delay_hist, c->start_delay_samples, c->sum_start_delay_us },
      });
    }
  }
#ifdef ISERE_WITH_NODES
  isere_cron_nodes_metrics_t n = isere_cron_nodes_metrics();
  POINT("nodes.state", "1", ISERE_OTEL_GAUGE, 1, { "isere.node.state", n.state });
  GAUGE("nodes.term", "1", n.term);
  GAUGE("nodes.in_touch", "{node}", n.in_touch);
  GAUGE("nodes.members", "{node}", n.members);
  GAUGE("nodes.voting", "1", n.voting);
#endif
#undef COUNT
#undef GAUGE
#undef POINT
}
#endif
