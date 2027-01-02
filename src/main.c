#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef __linux__
#include <signal.h>
#endif

#include "FreeRTOS.h"
#include "task.h"

#include "isere.h"

#include "logger.h"
#include "mem.h"
#include "metrics.h"
#include "otel.h"
#include "rtc.h"
#include "httpd.h"
#include "platform.h"
#include "tcp.h"
#include "watchdog.h"

// Everything the tasks keep a pointer to is static: on Cortex-M, vTaskStartScheduler()
// resets the main stack pointer, and interrupts then reuse main()'s stack frame.
static isere_httpd_t httpd;
static isere_logger_t logger;
static isere_rtc_t rtc;
static isere_tcp_t tcp;

#ifdef __linux__
static void on_signal(int signum)
{
  // only async-signal-safe work here: the httpd task notices the flag and shuts down
  (void)signum;
  httpd.should_exit = 1;
}
#endif

int main(void)
{
  platform_init();
  uint64_t boot_us = platform_now_us();
  isere_mem_init(platform_heap_size());
  if (platform_watchdog_caused_reset()) {
    printf("isere: the watchdog reset the board\n");
  }
  // from here on: whatever fails below leaves nothing to feed it, and the board tries again
  isere_watchdog_start();

  memset(&logger, 0, sizeof(isere_logger_t));
  if (isere_logger_init(&logger) < 0) {
    fprintf(stderr, "Unable to initialize logger module\n");
    return EXIT_FAILURE;
  }

  memset(&rtc, 0, sizeof(isere_rtc_t));
  if (isere_rtc_init(&rtc) < 0) {
    logger.error(ISERE_LOG_TAG, "Unable to initialize rtc module");
    return EXIT_FAILURE;
  }

  memset(&tcp, 0, sizeof(isere_tcp_t));
  if (isere_tcp_init(&tcp) < 0) {
    logger.error(ISERE_LOG_TAG, "Unable to initialize tcp module");
    return EXIT_FAILURE;
  }

#ifdef ISERE_WITH_OTEL
  if (isere_otel_init() < 0) {
    logger.warning(ISERE_LOG_TAG, "Unable to initialize OpenTelemetry metrics");
  }
#endif

  memset(&httpd, 0, sizeof(isere_httpd_t));
  if (isere_httpd_init(&httpd, &logger) < 0) {
    logger.error(ISERE_LOG_TAG, "Unable to initialize httpd module");
    return EXIT_FAILURE;
  }
  isere_metrics_mark_boot(boot_us);

#ifdef __linux__
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = on_signal;
  sigaction(SIGINT, &sa, NULL);
  sigaction(SIGTERM, &sa, NULL);
#endif /* __linux__ */

  // doesn't return on Linux: the httpd task exits the process when it has shut down
  vTaskStartScheduler();

  isere_logger_deinit(&logger);
  return httpd.should_exit == 2 ? EXIT_SUCCESS : EXIT_FAILURE;
}
