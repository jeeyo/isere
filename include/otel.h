#ifndef ISERE_OTEL_H_
#define ISERE_OTEL_H_

#include <stddef.h>
#include <stdint.h>

#include "metrics.h"

typedef enum {
  ISERE_OTEL_GAUGE,
  ISERE_OTEL_COUNTER,
  ISERE_OTEL_HISTOGRAM,
} isere_otel_kind_t;

typedef struct {
  const char *key;
  const char *value;
} isere_otel_attr_t;

typedef struct {
  const char *name;
  const char *unit;
  isere_otel_kind_t kind;
  double value;
  isere_otel_attr_t attrs[2];
  struct {
    const isere_hist_count_t *buckets;
    uint64_t count, sum_us;
  } histogram;
} isere_otel_point_t;

// Collect on the HTTP loop, where the runtime counters are owned. Samples of
// one instrument are emitted consecutively. Names, units, and attribute strings
// are static or belong to the app. Histogram buckets are borrowed only for emit().
typedef void (*isere_otel_emit_t)(void *ctx, const isere_otel_point_t *point);
void isere_metrics_collect(void *ctx, isere_otel_emit_t emit);

int isere_otel_init(void);
void isere_otel_tick(void);

#endif
