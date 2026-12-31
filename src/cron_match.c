#include "cron_match.h"

// The rules are those of Cloudflare's parser, https://github.com/cloudflare/saffron, except
// that a day a month doesn't have ("31W" in April) never matches.

typedef struct {
  int month;      // 1-12
  int day;        // 1-31
  int days;       // in this month
  int weekday;    // 0-6 from Sunday
} cron_date_t;

// a day counted from 1970-01-01, by the usual civil-from-days method: years start in March,
// so that the leap day is a year's last
static cron_date_t __date(int64_t days)
{
  static const uint8_t lengths[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
  int64_t z = days + 719468;
  int64_t era = z / 146097;
  int doe = (int)(z % 146097);
  int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  int doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  int mp = (5 * doy + 2) / 153;

  cron_date_t d;
  d.day = doy - (153 * mp + 2) / 5 + 1;
  d.month = mp < 10 ? mp + 3 : mp - 9;
  int64_t year = era * 400 + yoe + (d.month <= 2);
  int leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
  d.days = lengths[d.month - 1] + (d.month == 2 && leap);
  d.weekday = (int)((days + 4) % 7);  // 1970-01-01 was a Thursday
  return d;
}

// the day from Monday to Friday nearest to `day`, in the same month
static int __workday(const cron_date_t *d, int day)
{
  if (day < 1 || day > d->days) {
    return 0;
  }
  int weekday = (d->weekday + (day - d->day) % 7 + 7) % 7;
  if (weekday == 6) {
    return day > 1 ? day - 1 : day + 2;
  }
  if (weekday == 0) {
    return day < d->days ? day + 1 : day - 2;
  }
  return day;
}

static int __day_matches(const isere_cron_t *c, const cron_date_t *d)
{
  switch (c->day_rule) {
    case ISERE_CRON_DAY_LIST: return (int)(c->day >> d->day & 1);
    case ISERE_CRON_DAY_LAST: return d->day == d->days - (int)c->day;
    case ISERE_CRON_DAY_LAST_WORKDAY: return d->day == __workday(d, d->days - (int)c->day);
    case ISERE_CRON_DAY_WORKDAY: return d->day == __workday(d, (int)c->day);
    default: return 1;
  }
}

static int __weekday_matches(const isere_cron_t *c, const cron_date_t *d)
{
  if (c->weekday_rule == ISERE_CRON_WEEKDAY_ANY) {
    return 1;
  }
  if (!(c->weekdays >> d->weekday & 1)) {
    return 0;
  }
  switch (c->weekday_rule) {
    case ISERE_CRON_WEEKDAY_NTH: return (d->day - 1) / 7 + 1 == c->nth;
    case ISERE_CRON_WEEKDAY_LAST: return d->day + 7 > d->days;
    default: return 1;
  }
}

static int __time_matches(const isere_cron_t *c, int of_day)
{
  return (c->minutes >> (of_day % 60) & 1) && (c->hours >> (of_day / 60) & 1);
}

static int __date_matches(const isere_cron_t *c, int64_t day)
{
  cron_date_t d = __date(day);
  if (!(c->months >> d.month & 1)) {
    return 0;
  }
  // both given: either will do
  if (c->day_rule != ISERE_CRON_DAY_ANY && c->weekday_rule != ISERE_CRON_WEEKDAY_ANY) {
    return __day_matches(c, &d) || __weekday_matches(c, &d);
  }
  return __day_matches(c, &d) && __weekday_matches(c, &d);
}

int isere_cron_matches(const isere_cron_t *c, int64_t minute)
{
  return minute >= 0 && __time_matches(c, (int)(minute % 1440)) && __date_matches(c, minute / 1440);
}

// by days, so that a cron due once a year takes 365 steps and not half a million
int64_t isere_cron_first(const isere_cron_t *c, int64_t after, int64_t until)
{
  for (int64_t minute = after + 1; minute <= until; minute = (minute / 1440 + 1) * 1440) {
    if (!__date_matches(c, minute / 1440)) {
      continue;
    }
    for (int64_t m = minute; m <= until && m / 1440 == minute / 1440; m++) {
      if (__time_matches(c, (int)(m % 1440))) {
        return m;
      }
    }
  }
  return -1;
}

int64_t isere_cron_last(const isere_cron_t *c, int64_t after, int64_t until)
{
  for (int64_t minute = until; minute > after; minute = minute / 1440 * 1440 - 1) {
    if (!__date_matches(c, minute / 1440)) {
      continue;
    }
    for (int64_t m = minute; m > after && m / 1440 == minute / 1440; m--) {
      if (__time_matches(c, (int)(m % 1440))) {
        return m;
      }
    }
  }
  return -1;
}
