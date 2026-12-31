#ifndef ISERE_CRON_H_
#define ISERE_CRON_H_

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

#include "cron_match.h"
#include "logger.h"
#include "metrics.h"

// Calls index.js's scheduled() at the times "triggers": { "crons": [...] } in isere.json gives.
// The scheduler (src/cron.c) is on the server's task: at each minute it starts the crons that
// are due, once the platform's clock is set. A cron never overlaps itself: a run that is due
// while the last one is still going waits for it, and only the latest waits.
//
// With "nodes" in isere.json, src/cron_nodes.c decides instead which of them starts what
// (include/cron_nodes.h).
int isere_cron_start(isere_logger_t *logger);
// no run starts from here on; those still going end with the engine
void isere_cron_stop(void);
void isere_cron_deinit(void);

// starts a run of the app's cron i, or lets it wait; -1 if there is no such cron
int isere_cron_run(uint32_t i, uint64_t scheduled_ms);

// The clock crons go by (Unix time in ms). Tests can change its pace.
uint64_t isere_cron_now_ms(void);
// queues a run of cron i; -1 if that cron already has a run queued or going
int isere_cron_queue(uint32_t i, uint64_t scheduled_ms);

typedef struct {
  uint32_t runs;                // that have ended
  uint32_t failed;              // of those: threw, or a promise was rejected
  uint32_t timed_out;           // of those: ran out of time
  uint32_t skipped;             // never started: a later one took its place, or no memory
  int running;
  uint64_t last_scheduled_ms;   // the scheduled time of the last run that ended
  uint64_t max_wall_us;
  uint64_t sum_wall_us;
  uint64_t sum_cpu_ns;
  uint64_t start_delay_samples;
  uint64_t sum_start_delay_us;
  uint64_t max_start_delay_us;
#ifdef ISERE_WITH_OTEL
  isere_hist_count_t start_delay_hist[ISERE_HIST_BUCKETS];
#endif
} isere_cron_stats_t;
const isere_cron_stats_t *isere_cron_stats(uint32_t i);

#ifdef __cplusplus
}
#endif

#endif /* ISERE_CRON_H_ */
