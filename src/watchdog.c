#include "watchdog.h"

#include <stdint.h>
#include <stdlib.h>

#include "isere_config.h"
#include "platform.h"

// Within what the Pico 2's can count (16.7 s). Far more than any one thing isère does at once.
#ifndef ISERE_WATCHDOG_MS
#define ISERE_WATCHDOG_MS 15000
#endif

// the hardware needs some time between two feeds (the FRDM-K64F's counts a 1 kHz clock)
#define FEED_EVERY_US (50 * 1000)

static int __started = 0;
static int __working = 1;
static uint64_t __fed_us = 0;

void isere_watchdog_start(void)
{
  long timeout_ms = ISERE_WATCHDOG_MS;
  const char *set = getenv("ISERE_WATCHDOG_MS");
  if (set != NULL) {
    timeout_ms = atol(set);
  }
  if (timeout_ms <= 0) {
    return;
  }
  platform_watchdog_start((uint32_t)timeout_ms);
  __fed_us = platform_now_us();
  __started = 1;
}

void isere_watchdog_feed(void)
{
  if (!__started || !__working) {
    return;
  }
  uint64_t now = platform_now_us();
  if (now - __fed_us >= FEED_EVERY_US) {
    __fed_us = now;
    platform_watchdog_feed();
  }
}

void isere_watchdog_set_working(int working)
{
  __working = working;
}
