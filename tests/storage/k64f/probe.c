#include <stdint.h>
#include <stdio.h>

#include "platform.h"
#include "storage.h"

const char isere_build_id[] = "k64f-storage-hil";

static struct {
  uint32_t sequence;
  uint8_t pattern[1300];
} record;

static uint8_t pattern(uint32_t sequence, unsigned offset)
{
  return (uint8_t)(sequence * 29u + offset * 17u + (offset >> 8));
}

static int check(int error)
{
  if (error != 0) {
    printf("storage probe FAILED: %s (%d)\n", isere_storage_strerror(error), error);
  }
  return error == 0;
}

int main(void)
{
  platform_init();
  if (!check(isere_storage_open())) {
    return 1;
  }

  int error = isere_storage_read("hil-probe", 0, &record, sizeof(record));
  if (error == 0) {
    for (unsigned i = 0; i < sizeof(record.pattern); i++) {
      if (record.pattern[i] != pattern(record.sequence, i)) {
        printf("storage probe FAILED: torn record %lu at %u\n", (unsigned long)record.sequence, i);
        return 1;
      }
    }
  } else if (error != ISERE_STORAGE_NOT_FOUND) {
    check(error);
    return 1;
  }

  printf("storage probe recovered %lu\n", (unsigned long)record.sequence);
  for (unsigned i = 0; i < 500; i++) {
    record.sequence++;
    for (unsigned j = 0; j < sizeof(record.pattern); j++) {
      record.pattern[j] = pattern(record.sequence, j);
    }
    isere_storage_part_t part = { .base = &record, .len = sizeof(record) };
    if (!check(isere_storage_write("hil-probe", &part, 1)) || !check(isere_storage_sync())) {
      return 1;
    }
    if (record.sequence % 16 == 0) {
      printf("storage probe synced %lu\n", (unsigned long)record.sequence);
    }
  }

  printf("storage probe PASS %lu\n", (unsigned long)record.sequence);
  isere_storage_close();
  for (;;) {
  }
}
