#include "block_device.h"

#include <string.h>

#include "hardware/flash.h"
#include "hardware/regs/addressmap.h"
#include "hardware/sync.h"

// include/block_device.h on the end of the Pico 2's flash chip (storage.ld places and guards the
// area). The firmware runs from the same chip, which answers nothing while it erases or
// programs. So nothing else runs meanwhile: the SDK's functions are in RAM, and interrupts are
// off since the handlers are in flash. The USB controller holds the host off by itself. Core 1
// is never started.

extern uint8_t __storage_start[];

static uint32_t __flash_offset(uint32_t offset)
{
  return (uint32_t)__storage_start - XIP_BASE + offset;
}

static int __in_range(uint32_t offset, size_t len)
{
  return offset <= ISERE_STORAGE_SIZE && len <= ISERE_STORAGE_SIZE - offset;
}

int isere_block_device_init(isere_block_device_t *device)
{
  *device = (isere_block_device_t){
    .write_size = FLASH_PAGE_SIZE,
    .sector_size = FLASH_SECTOR_SIZE,
  };
  return ISERE_BLOCK_DEVICE_OK;
}

int isere_block_device_read(uint32_t offset, void *buf, size_t len)
{
  if (!__in_range(offset, len)) {
    return ISERE_BLOCK_DEVICE_FAILED;
  }
  memcpy(buf, __storage_start + offset, len);
  return ISERE_BLOCK_DEVICE_OK;
}

int isere_block_device_write(uint32_t offset, const void *buf, size_t len)
{
  if (!__in_range(offset, len) || offset % FLASH_PAGE_SIZE != 0 || len % FLASH_PAGE_SIZE != 0) {
    return ISERE_BLOCK_DEVICE_FAILED;
  }
  // a page at a time, so that interrupts wait for one page at most
  for (size_t at = 0; at < len; at += FLASH_PAGE_SIZE) {
    uint32_t interrupts = save_and_disable_interrupts();
    flash_range_program(__flash_offset(offset + at), (const uint8_t *)buf + at, FLASH_PAGE_SIZE);
    restore_interrupts(interrupts);
  }
  // the chip doesn't report a worn sector
  return memcmp(__storage_start + offset, buf, len) == 0 ? ISERE_BLOCK_DEVICE_OK : ISERE_BLOCK_DEVICE_BAD_SECTOR;
}

int isere_block_device_erase(uint32_t sector)
{
  if (sector >= ISERE_STORAGE_SIZE / FLASH_SECTOR_SIZE) {
    return ISERE_BLOCK_DEVICE_FAILED;
  }
  uint32_t offset = sector * FLASH_SECTOR_SIZE;
  uint32_t interrupts = save_and_disable_interrupts();
  flash_range_erase(__flash_offset(offset), FLASH_SECTOR_SIZE);
  restore_interrupts(interrupts);

  const uint32_t *word = (const uint32_t *)(__storage_start + offset);
  for (size_t i = 0; i < FLASH_SECTOR_SIZE / sizeof(*word); i++) {
    if (word[i] != UINT32_MAX) {
      return ISERE_BLOCK_DEVICE_BAD_SECTOR;
    }
  }
  return ISERE_BLOCK_DEVICE_OK;
}

// each command is done when it returns
int isere_block_device_sync(void)
{
  return ISERE_BLOCK_DEVICE_OK;
}
