#define _POSIX_MONOTONIC_CLOCK 200112L

#include <errno.h>
#include <sys/time.h>

#include "platform.h"
#include "quickjs_compat.h"

int clock_gettime(clockid_t clock_id, struct timespec *time)
{
  uint64_t ns;
  switch (clock_id) {
    case CLOCK_MONOTONIC:
      ns = platform_now_ns();
      break;
    case CLOCK_REALTIME:
      ns = platform_time_ms() * 1000000;
      break;
    default:
      errno = EINVAL;
      return -1;
  }
  time->tv_sec = (time_t)(ns / 1000000000);
  time->tv_nsec = (long)(ns % 1000000000);
  return 0;
}

// QuickJS uses gettimeofday for Date. Use the same SNTP clock as isère.
int _gettimeofday(struct timeval *time, void *timezone)
{
  (void)timezone;
  if (time) {
    uint64_t ms = platform_time_ms();
    time->tv_sec = (time_t)(ms / 1000);
    time->tv_usec = (suseconds_t)((ms % 1000) * 1000);
  }
  return 0;
}
