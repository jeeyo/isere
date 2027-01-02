#include "platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"
#include "hardware/clocks.h"
#include "hardware/sync.h"
#include "hardware/watchdog.h"
#include "pico/rand.h"
#include "pico/time.h"

#include "app.h"
#include "board_env.h"
#if PICO2_UART_TELEMETRY
#include "pico/stdio_uart.h"
#include "uart_records.h"
#endif

uint32_t pico2_sys_hz;
// SDK linker symbols for newlib's heap, used by FreeRTOS heap_3 as well.
extern char end[], __StackLimit[];
static int64_t epoch_offset_us;
static TaskHandle_t watched_task;
static size_t watched_stack_bytes;

void platform_init(void)
{
#if PICO2_UART_TELEMETRY
  stdio_uart_init();
  isere_uart_records_init();
#endif
  pico2_sys_hz = clock_get_hz(clk_sys);
  setvbuf(stdout, NULL, _IONBF, 0);
  setvbuf(stderr, NULL, _IONBF, 0);

  static char env[] = ISERE_BOARD_ENV;
  for (char *item = strtok(env, ";"); item != NULL; item = strtok(NULL, ";")) {
    char *eq = strchr(item, '=');
    if (eq != NULL) {
      *eq = '\0';
      setenv(item, eq + 1, 1);
    }
  }
  if (ISERE_NTP_SERVER[0] != '\0') {
    setenv("ISERE_NTP_SERVER", ISERE_NTP_SERVER, 1);
  }

  // Use the UART switch for the serial stream while keeping HTTP metrics independent.
  setenv("ISERE_NDJSON", PICO2_UART_TELEMETRY ? "1" : "0", 1);

  printf("\nisere: Pico 2, %lu MHz, build %s, heap %u bytes\n",
         (unsigned long)(pico2_sys_hz / 1000000), isere_build_id, (unsigned)platform_heap_size());
}

void platform_exit(int code)
{
  (void)code;
}

uint64_t platform_now_us(void)
{
  return time_us_64();
}

uint64_t platform_now_ns(void)
{
  return platform_now_us() * 1000;
}

void board_set_epoch(uint32_t sec, uint32_t us)
{
  int64_t offset = (int64_t)sec * 1000000 + us - (int64_t)platform_now_us();
  taskENTER_CRITICAL();
  epoch_offset_us = offset;
  taskEXIT_CRITICAL();
}

static int64_t epoch_offset(void)
{
  taskENTER_CRITICAL();
  int64_t offset = epoch_offset_us;
  taskEXIT_CRITICAL();
  return offset;
}

uint64_t platform_time_ms(void)
{
  return (platform_now_us() + epoch_offset()) / 1000;
}

int platform_time_is_set(void)
{
  return epoch_offset() != 0;
}

uint64_t platform_task_cpu_ns(void)
{
  return platform_now_ns();
}

uint64_t platform_busy_cpu_ns(void)
{
  uint64_t total = platform_now_us();
  uint64_t idle = ulTaskGetIdleRunTimeCounter();
  return total > idle ? (total - idle) * 1000 : 0;
}

void *platform_malloc(size_t size)
{
  return pvPortMalloc(size);
}

void platform_free(void *ptr)
{
  vPortFree(ptr);
}

size_t platform_heap_size(void)
{
  return (size_t)(__StackLimit - end);
}

void platform_stack_watch(size_t stack_bytes)
{
  watched_task = xTaskGetCurrentTaskHandle();
  watched_stack_bytes = stack_bytes;
}

size_t platform_stack_used(void)
{
  if (!watched_task) {
    return 0;
  }
  size_t free_bytes = (size_t)uxTaskGetStackHighWaterMark(watched_task) * sizeof(StackType_t);
  return watched_stack_bytes > free_bytes ? watched_stack_bytes - free_bytes : 0;
}

void platform_watchdog_start(uint32_t timeout_ms)
{
  watchdog_enable(timeout_ms, true);  // at most 16.7 s; stands still while a debugger halts the core
}

void platform_watchdog_feed(void)
{
  watchdog_update();
}

int platform_watchdog_caused_reset(void)
{
  // asked before the watchdog is started again, which marks the next reset as its own
  static int8_t caused = -1;
  if (caused < 0) {
    caused = watchdog_enable_caused_reboot();
  }
  return caused;
}

// Where the SDK ends up after a fault, a panic or a failed assertion: wait for the watchdog, with
// interrupts off so that no other task feeds it. The SDK has breakpoints here. Flashing leaves
// the chip in debug mode until its power goes, a breakpoint then halts it with no debugger
// there, and the watchdog stands still.
__attribute__((noreturn)) void _exit(int status)
{
  (void)status;
  (void)save_and_disable_interrupts();
  for (;;) {
    tight_loop_contents();
  }
}

__attribute__((noreturn)) void isr_hardfault(void)
{
  _exit(1);
}

void vApplicationStackOverflowHook(TaskHandle_t task, char *name)
{
  (void)task;
  panic("FreeRTOS task stack overflow: %s", name);
}

/* heap_3 and the C library share newlib's allocator. Suspend task switches for
 * newlib's (possibly nested) allocations. Allocating from an ISR is unsupported. */
void __malloc_lock(struct _reent *reent)
{
  (void)reent;
  if (xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
    vTaskSuspendAll();
  }
}

void __malloc_unlock(struct _reent *reent)
{
  (void)reent;
  if (xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
    xTaskResumeAll();
  }
}

uint32_t board_rand32(void)
{
  return get_rand_32();
}

int mbedtls_hardware_poll(void *data, unsigned char *output, size_t len, size_t *olen)
{
  (void)data;
  for (size_t offset = 0; offset < len;) {
    rng_128_t random;
    get_rand_128(&random);
    size_t count = len - offset < sizeof(random) ? len - offset : sizeof(random);
    memcpy(output + offset, &random, count);
    offset += count;
  }
  *olen = len;
  return 0;
}
