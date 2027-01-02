#ifndef _GNU_SOURCE
#define _GNU_SOURCE  // pthread_setattr_default_np()
#endif

#include "platform.h"

#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "FreeRTOS.h"
#include "httpd.h"

static size_t __heap_size = 16 * 1024 * 1024;

void platform_init() {
  // the Linux build has no fixed heap; ISERE_HEAP_SIZE gives it one so that
  // "free heap" and out-of-memory behave like they do on the board
  const char *heap = getenv("ISERE_HEAP_SIZE");
  if (heap != NULL && atol(heap) > 0) {
    __heap_size = (size_t)atol(heap);
  }

  // FreeRTOS's POSIX port creates its threads with the default stack size, which
  // follows `ulimit -s`. The httpd task must have the stack it asked for:
  // platform_stack_watch() writes to all of it.
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  if (pthread_attr_setstacksize(&attr, ISERE_HTTPD_TASK_STACK_SIZE * sizeof(StackType_t)) != 0
      || pthread_setattr_default_np(&attr) != 0) {
    fprintf(stderr, "[platform] could not set the threads' stack size\n");
  }
  pthread_attr_destroy(&attr);
}

static uint64_t __clock_ns(clockid_t id)
{
  struct timespec ts;
  clock_gettime(id, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

// A thread stands in for the hardware, to test what src/watchdog.c does with it: it ends the
// process as a reset would, without asking anyone.
#define WATCHDOG_EXIT_CODE 70
static uint64_t __watchdog_timeout_us;
static uint64_t __watchdog_fed_us;  // atomic

static void *__watchdog(void *arg)
{
  (void)arg;
  for (;;) {
    nanosleep(&(struct timespec){ .tv_nsec = 20 * 1000000 }, NULL);
    uint64_t fed = __atomic_load_n(&__watchdog_fed_us, __ATOMIC_RELAXED);
    if (platform_now_us() > fed + __watchdog_timeout_us) {
      static const char msg[] = "[platform] the watchdog ends the process\n";
      if (write(STDERR_FILENO, msg, sizeof(msg) - 1) < 0) {
        // nothing to be done about it
      }
      _exit(WATCHDOG_EXIT_CODE);
    }
  }
  return NULL;
}

void platform_watchdog_start(uint32_t timeout_ms)
{
  __watchdog_timeout_us = (uint64_t)timeout_ms * 1000;
  platform_watchdog_feed();
  // FreeRTOS's signals are for its own threads
  sigset_t all, before;
  sigfillset(&all);
  pthread_sigmask(SIG_BLOCK, &all, &before);
  pthread_t thread;
  if (pthread_create(&thread, NULL, __watchdog, NULL) == 0) {
    pthread_detach(thread);
  } else {
    fprintf(stderr, "[platform] could not start the watchdog\n");
  }
  pthread_sigmask(SIG_SETMASK, &before, NULL);
}

void platform_watchdog_feed(void)
{
  __atomic_store_n(&__watchdog_fed_us, platform_now_us(), __ATOMIC_RELAXED);
}

int platform_watchdog_caused_reset(void)
{
  return 0;
}

void platform_exit(int code)
{
  // Exits straight from the task instead of unwinding the FreeRTOS POSIX port
  // (vTaskEndScheduler), which cancels and joins the port's task threads and can
  // hang under valgrind on x86-64. The tick signal is blocked so no context
  // switch interrupts the exit.
  sigset_t all;
  sigfillset(&all);
  pthread_sigmask(SIG_BLOCK, &all, NULL);
  fflush(NULL);
  exit(code);
}

uint64_t platform_now_us(void)
{
  return __clock_ns(CLOCK_MONOTONIC) / 1000;
}

uint64_t platform_now_ns(void)
{
  return __clock_ns(CLOCK_MONOTONIC);
}

uint64_t platform_time_ms(void)
{
  return __clock_ns(CLOCK_REALTIME) / 1000000;
}

int platform_time_is_set(void)
{
  return 1;
}

uint64_t platform_task_cpu_ns(void)
{
  // every FreeRTOS task is a pthread in the POSIX port
  return __clock_ns(CLOCK_THREAD_CPUTIME_ID);
}

uint64_t platform_busy_cpu_ns(void)
{
  return __clock_ns(CLOCK_PROCESS_CPUTIME_ID);
}

void *platform_malloc(size_t size)
{
  return malloc(size);
}

void platform_free(void *ptr)
{
  free(ptr);
}

size_t platform_heap_size(void)
{
  return __heap_size;
}

// The POSIX port runs each task on a pthread whose stack FreeRTOS never sees, so
// the high-water mark is found the classic way: paint the unused part of the
// stack below the current frame, and later find the deepest byte that changed.
#define STACK_PATTERN 0xA5
#define STACK_MARGIN 1024

static volatile uint8_t *__watch_low = NULL;
static volatile uint8_t *__watch_top = NULL;

__attribute__((noinline)) void platform_stack_watch(size_t stack_bytes)
{
  // memcheck rightly reports writes below the stack pointer; under valgrind,
  // which preloads its own library, the mark is simply not available
  const char *preload = getenv("LD_PRELOAD");
  if (preload != NULL && strstr(preload, "vgpreload") != NULL) {
    return;
  }

  volatile uint8_t *sp = (volatile uint8_t *)__builtin_frame_address(0);
  // stay clear of the guard page and of this frame
  size_t depth = stack_bytes > 2 * 8192 ? stack_bytes - 8192 : stack_bytes / 2;
  __watch_top = sp;
  __watch_low = sp - depth;
  for (volatile uint8_t *p = __watch_low; p < sp - STACK_MARGIN; p++) {
    *p = STACK_PATTERN;
  }
}

size_t platform_stack_used(void)
{
  if (__watch_low == NULL) {
    return 0;
  }
  volatile uint8_t *p = __watch_low;
  while (p < __watch_top - STACK_MARGIN && *p == STACK_PATTERN) {
    p++;
  }
  // measured from the frame that started watching, near the top of the task
  return (size_t)(__watch_top - p);
}
