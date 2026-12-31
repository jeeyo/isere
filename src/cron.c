#include "cron.h"

#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "cron_nodes.h"
#include "engine.h"
#include "loop.h"
#include "mem.h"
#include "metrics.h"
#include "platform.h"
#include "request.h"

#define CRON_LOG_TAG "cron"

// how long one run may take
#ifndef ISERE_CRON_LIMIT_MS
#define ISERE_CRON_LIMIT_MS 60000
#endif

// the minutes caught up with when the task was busy across them
#define CATCH_UP_MINUTES 5

typedef struct {
  isere_request_t *run;     // NULL when none is going
  int pending;
  int pending_manual, waiting_manual;
  uint64_t pending_ms;       // first slot queued for the next loop turn
  uint64_t waiting_ms;      // the run that starts when that one has ended; 0 for none
  isere_timer_t next;       // starts it
  isere_cron_stats_t stats;
} cron_t;

static struct {
  isere_logger_t *logger;
  cron_t *crons;
  isere_timer_t tick;
  isere_timer_t dispatch;
  uint32_t next_cron;
  int64_t minute;           // the last one looked at; 0 until the clock is set
  uint64_t limit_ms;
  int route;                // index.js's
  // ISERE_CRON_CLOCK=<start>,<speed>, for tests: a clock that read <start> (Unix time in
  // ms) when the real one did, and goes <speed> times as fast; at 0 no minute ever comes
  uint64_t clock_start_ms;
  uint64_t clock_speed;
} __c;

static void __start(uint32_t i, uint64_t scheduled_ms, int manual);

uint64_t isere_cron_now_ms(void)
{
  uint64_t now = platform_time_ms();
  if (__c.clock_speed > 1 && now > __c.clock_start_ms) {
    now = __c.clock_start_ms + (now - __c.clock_start_ms) * __c.clock_speed;
  }
  return now;
}

static void __on_ended(isere_request_t *req)
{
  uint32_t i = 0;
  while (__c.crons[i].run != req) i++;
  cron_t *c = &__c.crons[i];

  c->run = NULL;
  c->stats.running = 0;
  c->stats.runs++;
  c->stats.failed += req->status == 500 || req->status == 503;
  c->stats.timed_out += req->status == 504;
  c->stats.last_scheduled_ms = req->scheduled_ms;
  c->stats.sum_wall_us += req->metrics.wall_us;
  c->stats.sum_cpu_ns += req->metrics.cpu_ns;
  if (req->metrics.wall_us > c->stats.max_wall_us) {
    c->stats.max_wall_us = req->metrics.wall_us;
  }
  isere_metrics_cron(req->cron, req->scheduled_ms, req->status, &req->metrics);
#ifdef ISERE_WITH_NODES
  isere_cron_nodes_ended(i, req->scheduled_ms);
#endif
  isere_free(req);

  if (c->waiting_ms != 0) {
    // from the loop, not from inside the engine
    isere_timer_start(&c->next, 0);
  }
}

static void __on_next(isere_timer_t *timer)
{
  cron_t *c = (cron_t *)timer->opaque;
  uint64_t scheduled_ms = c->waiting_ms;
  c->waiting_ms = 0;
  if (scheduled_ms != 0) {
    __start((uint32_t)(c - __c.crons), scheduled_ms, c->waiting_manual);
  }
}

static int __try_start(uint32_t i, uint64_t scheduled_ms, int manual)
{
  cron_t *c = &__c.crons[i];
  if (c->run != NULL) {
    return -1;
  }

  isere_request_t *req = isere_calloc(1, sizeof(isere_request_t));
  if (req != NULL) {
    req->id = isere_request_next_id();
    req->route = __c.route;
    req->ended = __on_ended;
    req->cron = isere_app.crons[i].expression;
    req->scheduled_ms = scheduled_ms;
    req->limit_ms = __c.limit_ms;
    req->metrics.start_us = platform_now_us();
    c->run = req;
    c->stats.running = 1;
    uint64_t now = manual ? scheduled_ms : isere_cron_now_ms();
    if (isere_engine_dispatch(req) == 0) {
      if (!manual) {
        uint64_t delay_us = now > scheduled_ms ? (now - scheduled_ms) * 1000 : 0;
        c->stats.start_delay_samples++;
        c->stats.sum_start_delay_us += delay_us;
        if (delay_us > c->stats.max_start_delay_us) {
          c->stats.max_start_delay_us = delay_us;
        }
#ifdef ISERE_WITH_OTEL
        c->stats.start_delay_hist[isere_metrics_bucket(delay_us)]++;
#endif
      }
      return 0;  // it may have ended, and req with it
    }
    c->run = NULL;
    c->stats.running = 0;
    isere_free(req);
  }
  c->stats.skipped++;
  __c.logger->error(CRON_LOG_TAG, "no memory to run \"%s\"", isere_app.crons[i].expression);
  return -1;
}

static int __queue(uint32_t i, uint64_t scheduled_ms, int manual)
{
  cron_t *c = &__c.crons[i];
  if (c->run != NULL || c->pending) {
    return -1;
  }
  c->pending = 1;
  c->pending_manual = manual;
  c->pending_ms = scheduled_ms;
  if (!__c.dispatch.active) {
    isere_timer_start(&__c.dispatch, 1);
  }
  return 0;
}

int isere_cron_queue(uint32_t i, uint64_t scheduled_ms)
{
  return __queue(i, scheduled_ms, 0);
}

static void __dispatch_next(isere_timer_t *timer)
{
  for (uint32_t scanned = 0; scanned < isere_app.num_crons; scanned++) {
    uint32_t i = __c.next_cron;
    __c.next_cron = (i + 1) % isere_app.num_crons;
    cron_t *c = &__c.crons[i];
    if (c->pending) {
      uint64_t scheduled_ms = c->pending_ms;
      c->pending = 0;
      if (__try_start(i, scheduled_ms, c->pending_manual) != 0) {
#ifdef ISERE_WITH_NODES
        isere_cron_nodes_ended(i, scheduled_ms);
#endif
      }
      if (c->run == NULL && c->waiting_ms != 0) {
        isere_timer_start(&c->next, 1);
      }
      isere_timer_start(timer, 1);
      return;
    }
  }
}

static void __start(uint32_t i, uint64_t scheduled_ms, int manual)
{
  if (__queue(i, scheduled_ms, manual) != 0) {
    cron_t *c = &__c.crons[i];
    c->stats.skipped += c->waiting_ms != 0;
    c->waiting_ms = scheduled_ms;
    c->waiting_manual = manual;
  }
}

int isere_cron_run(uint32_t i, uint64_t scheduled_ms)
{
  if (__c.crons == NULL || i >= isere_app.num_crons) {
    return -1;
  }
  // The test route starts a run immediately unless this cron is already busy.
  cron_t *c = &__c.crons[i];
  if (c->run == NULL && !c->pending) {
    __try_start(i, scheduled_ms, 1);
  } else {
    __start(i, scheduled_ms, 1);
  }
  return 0;
}

static void __on_tick(isere_timer_t *timer)
{
  if (!platform_time_is_set()) {
    isere_timer_start(timer, 1000);
    return;
  }

  uint64_t now = isere_cron_now_ms();
  int64_t minute = (int64_t)(now / 60000);
  if (__c.minute == 0) {
    // The first look at the clock establishes the starting minute.
    __c.minute = minute;
  }
  if (minute > __c.minute + CATCH_UP_MINUTES) {
    // it was set forward, and what it passed over is not made up for
    __c.minute = minute - 1;
  }
  while (__c.minute < minute) {
    __c.minute++;
    for (uint32_t i = 0; i < isere_app.num_crons; i++) {
      if (isere_cron_matches(&isere_app.crons[i], __c.minute)) {
        __start(i, (uint64_t)__c.minute * 60000, 0);
      }
    }
  }

  // the next minute, but look again before that in case the clock is set
  now = isere_cron_now_ms();
  uint64_t next = (uint64_t)(__c.minute + 1) * 60000;
  uint64_t wait = next > now ? (next - now) / __c.clock_speed + 1 : 0;
  isere_timer_start(timer, wait < 10000 ? wait : 10000);
}

const isere_cron_stats_t *isere_cron_stats(uint32_t i)
{
  return __c.crons != NULL && i < isere_app.num_crons ? &__c.crons[i].stats : NULL;
}

int isere_cron_start(isere_logger_t *logger)
{
  memset(&__c, 0, sizeof(__c));
  __c.logger = logger;
  if (isere_app.num_crons == 0) {
    return 0;
  }
  __c.crons = isere_calloc(isere_app.num_crons, sizeof(cron_t));
  if (__c.crons == NULL) {
    return -1;
  }
  __c.route = (int)isere_app.num_routes - 1;  // index.js's is the last
  __c.limit_ms = ISERE_CRON_LIMIT_MS;
  const char *limit = getenv("ISERE_CRON_LIMIT_MS");
  if (limit != NULL && atol(limit) > 0) {
    __c.limit_ms = (uint64_t)atol(limit);
  }
  __c.clock_speed = 1;
  const char *clock = getenv("ISERE_CRON_CLOCK");
  if (clock != NULL) {
    char *speed;
    __c.clock_start_ms = strtoull(clock, &speed, 10);
    __c.clock_speed = *speed == ',' ? strtoull(speed + 1, NULL, 10) : 1;
  }

  for (uint32_t i = 0; i < isere_app.num_crons; i++) {
    isere_timer_init(&__c.crons[i].next, __on_next, &__c.crons[i]);
    logger->info(CRON_LOG_TAG, "\"%s\"", isere_app.crons[i].expression);
  }
  if (!platform_time_is_set()) {
    logger->warning(CRON_LOG_TAG, "the clock isn't set, so no cron starts until it is");
  }
  isere_timer_init(&__c.tick, __on_tick, NULL);
  isere_timer_init(&__c.dispatch, __dispatch_next, NULL);
  if (__c.clock_speed > 0) {
#ifdef ISERE_WITH_NODES
    isere_cron_nodes_start(logger);
#else
    isere_timer_start(&__c.tick, 0);
#endif
  }
  return 0;
}

void isere_cron_stop(void)
{
  if (__c.crons == NULL) {
    return;
  }
  isere_timer_stop(&__c.tick);
  isere_timer_stop(&__c.dispatch);
  for (uint32_t i = 0; i < isere_app.num_crons; i++) {
    __c.crons[i].waiting_ms = 0;
    __c.crons[i].pending = 0;
    isere_timer_stop(&__c.crons[i].next);
  }
#ifdef ISERE_WITH_NODES
  isere_cron_nodes_stop();
#endif
}

void isere_cron_deinit(void)
{
  isere_free(__c.crons);
  __c.crons = NULL;
}
