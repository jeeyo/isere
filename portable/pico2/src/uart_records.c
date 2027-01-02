#include "uart_records.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"

#include "pico.h"
#include "pico/stdio/driver.h"
#include "pico/stdio_uart.h"

#include "platform.h"
#include "ws.h"

enum { LINE_CAPACITY = 1024, LINE_SLOTS = 4 };

struct uart_line {
  TaskHandle_t owner;
  size_t length;
  bool used;
  bool truncated;
  bool metric;
  char text[LINE_CAPACITY];
};

// A printf line can arrive in several writes while another task writes its own line.
static struct uart_line lines[LINE_SLOTS];
static struct uart_line exception_line;
static SemaphoreHandle_t output_mutex;
static TaskHandle_t metrics_owner;
static volatile bool writing;

static void raw(const char *data, size_t size)
{
  stdio_uart.out_chars(data, (int)size);
}

static void json_body(const char *text, size_t len)
{
  static const char hex[] = "0123456789abcdef";
  for (size_t i = 0; i < len;) {
    unsigned char c = (unsigned char)text[i];
    if (c >= 0x80) {
      size_t width = c < 0xc2 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
      if (width <= len - i && ws_utf8_valid((const uint8_t *)text + i, width)) {
        raw(text + i, width);
        i += width;
        continue;
      }
      raw("\\ufffd", 6);
    } else if (c < 0x20) {
      const char escaped[] = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 15]};
      raw(escaped, sizeof(escaped));
    } else if (c == '"' || c == '\\') {
      const char escaped[] = {'\\', (char)c};
      raw(escaped, sizeof(escaped));
    } else {
      raw(text + i, 1);
    }
    ++i;
  }
}

static void emit(struct uart_line *line)
{
  if (!line->length && !line->truncated) {
    return;
  }
  writing = true;
  if (line == &exception_line) {
    static const char prefix[] = "{\"v\":1,\"kind\":\"log\",\"body\":\"";
    raw(prefix, sizeof(prefix) - 1);
  } else {
    char header[100];
    int size = snprintf(header, sizeof(header),
      "{\"v\":1,\"kind\":\"%s\",\"uptime_us\":%" PRIu64 ",\"body\":\"",
      line->metric ? "metric" : "log", platform_now_us());
    raw(header, (size_t)size);
  }
  size_t length = line->length;
  if (length && line->text[length - 1] == '\r') {
    --length;
  }
  json_body(line->text, length);
  const char *end = line->truncated ? "\",\"truncated\":true}\n" : "\"}\n";
  raw(end, strlen(end));
  writing = false;
}

static void append(struct uart_line *line, char ch)
{
  if (ch == '\n') {
    emit(line);
    line->used = false;
    line->length = 0;
    line->truncated = false;
  } else if (line->length < sizeof(line->text)) {
    line->text[line->length++] = ch;
  } else {
    line->truncated = true;
  }
}

static struct uart_line *line_for(TaskHandle_t owner)
{
  struct uart_line *available = NULL;
  for (size_t i = 0; i < LINE_SLOTS; ++i) {
    struct uart_line *line = &lines[i];
    if (line->used && line->owner == owner) {
      return line;
    }
    if (!line->used && !available) {
      available = line;
    }
  }
  if (available) {
    available->used = true;
    available->owner = owner;
    available->metric = owner && owner == metrics_owner;
  }
  return available;
}

static void record_chars(const char *data, int length)
{
  BaseType_t state = __get_current_exception() ? taskSCHEDULER_SUSPENDED : xTaskGetSchedulerState();
  if (state == taskSCHEDULER_SUSPENDED) {
    // An exception or a task with the scheduler suspended cannot take the mutex.
    if (!writing) {
      for (int i = 0; i < length; ++i) {
        append(&exception_line, data[i]);
      }
    }
    return;
  }

  TaskHandle_t owner = state == taskSCHEDULER_NOT_STARTED ? NULL : xTaskGetCurrentTaskHandle();
  bool lock = state == taskSCHEDULER_RUNNING;
  if (lock) {
    xSemaphoreTake(output_mutex, portMAX_DELAY);
  }
  struct uart_line *line = line_for(owner);
  if (line) {
    for (int i = 0; i < length; ++i) {
      line->used = true;
      append(line, data[i]);
    }
  }
  if (lock) {
    xSemaphoreGive(output_mutex);
  }
}

void isere_uart_metrics_record(bool active)
{
  metrics_owner = active ? xTaskGetCurrentTaskHandle() : NULL;
}

void isere_uart_records_init(void)
{
  static stdio_driver_t driver = { .out_chars = record_chars };
  output_mutex = xSemaphoreCreateMutex();
  if (!output_mutex) {
    // Keep early diagnostics structured even if no scheduler lock can be allocated.
    static const char failure[] = "{\"v\":1,\"kind\":\"log\",\"body\":\"UART recorder initialization failed\"}\n";
    raw(failure, sizeof(failure) - 1);
    for (;;) {
      tight_loop_contents();
    }
  }
  driver.out_flush = stdio_uart.out_flush;
  driver.in_chars = stdio_uart.in_chars;
  driver.set_chars_available_callback = stdio_uart.set_chars_available_callback;
  stdio_set_driver_enabled(&stdio_uart, false);
  stdio_set_driver_enabled(&driver, true);
}
