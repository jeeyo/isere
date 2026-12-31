#ifndef ISERE_CRON_MATCH_H_
#define ISERE_CRON_MATCH_H_

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

// A cron expression from "triggers": { "crons": [...] } in isere.json, as tools/cron.cmake
// compiles it at build time, and when it is due (UTC). include/cron.h starts the runs.

typedef enum {
  ISERE_CRON_DAY_ANY = 0,       // *
  ISERE_CRON_DAY_LIST,          // day: a mask, bit 1 for the 1st
  ISERE_CRON_DAY_LAST,          // day: days before the month's last
  ISERE_CRON_DAY_LAST_WORKDAY,  // the same, or the nearest day from Monday to Friday
  ISERE_CRON_DAY_WORKDAY,       // day: this day, or the nearest from Monday to Friday
} isere_cron_day_rule_t;

typedef enum {
  ISERE_CRON_WEEKDAY_ANY = 0,   // *
  ISERE_CRON_WEEKDAY_LIST,      // weekdays: a mask, bit 0 for Sunday
  ISERE_CRON_WEEKDAY_NTH,       // the nth of the month
  ISERE_CRON_WEEKDAY_LAST,      // the month's last
} isere_cron_weekday_rule_t;

typedef struct {
  const char *expression;       // as written: controller.cron
  uint64_t minutes;             // masks, bit 0 for minute 0, hour 0; bit 1 for January
  uint32_t hours;
  uint16_t months;
  uint8_t day_rule;
  uint32_t day;
  uint8_t weekday_rule;
  uint8_t weekdays;
  uint8_t nth;
} isere_cron_t;

// whether a cron is due in this minute (Unix time / 60)
int isere_cron_matches(const isere_cron_t *cron, int64_t minute);
// the first and the last minute after `after`, up to and including `until`, in which it is due;
// -1 if there is none. Both are 0 or more.
int64_t isere_cron_first(const isere_cron_t *cron, int64_t after, int64_t until);
int64_t isere_cron_last(const isere_cron_t *cron, int64_t after, int64_t until);

#ifdef __cplusplus
}
#endif

#endif /* ISERE_CRON_MATCH_H_ */
