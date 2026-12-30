#include "block_device.h"

#include <string.h>

#include "fsl_device_registers.h"

// include/block_device.h on the last sectors of the K64F's program flash (isere_flash.ld reserves
// them). The firmware reaches into the same 512 KB block, and a block can't be read while it
// is programmed or erased. So while a command runs nothing else does: the code that waits for
// it runs from RAM, with interrupts off, since the vector table and handlers are in flash.
// The Ethernet DMA goes on; it only touches RAM.

#define SECTOR_SIZE 4096u
#define PHRASE 8u

#define CMD_PROGRAM_PHRASE 0x07u
#define CMD_ERASE_SECTOR 0x09u

#define FSTAT_ERRORS (FTFE_FSTAT_ACCERR_MASK | FTFE_FSTAT_FPVIOL_MASK | FTFE_FSTAT_RDCOLERR_MASK | FTFE_FSTAT_MGSTAT0_MASK)

extern uint8_t __storage_start[];

// CodeQuickAccess: isere_flash.ld puts it in RAM, with .data
__attribute__((section("CodeQuickAccess"), noinline, long_call))
static uint32_t __launch(void)
{
  uint32_t primask = __get_PRIMASK();
  __disable_irq();
  FTFE->FSTAT = FTFE_FSTAT_CCIF_MASK;
  while ((FTFE->FSTAT & FTFE_FSTAT_CCIF_MASK) == 0) {
  }
  uint32_t status = FTFE->FSTAT;
  // the flash controller's cache and prefetch buffer still hold what was there before
  FMC->PFB0CR |= FMC_PFB0CR_CINV_WAY_MASK | FMC_PFB0CR_S_B_INV_MASK;
  __DSB();
  __ISB();
  __set_PRIMASK(primask);
  return status;
}

static int __command(uint32_t cmd, uint32_t address, const uint32_t data[2])
{
  while ((FTFE->FSTAT & FTFE_FSTAT_CCIF_MASK) == 0) {
  }
  // errors of an earlier command would block this one
  FTFE->FSTAT = FTFE_FSTAT_ACCERR_MASK | FTFE_FSTAT_FPVIOL_MASK | FTFE_FSTAT_RDCOLERR_MASK;
  // FCCOB0 (the command) to FCCOBB in three words, each with its lowest number in the top byte
  volatile uint32_t *fccob = (volatile uint32_t *)&FTFE->FCCOB3;
  fccob[0] = cmd << 24 | address;
  if (data != NULL) {
    fccob[1] = data[0];
    fccob[2] = data[1];
  }
  return (__launch() & FSTAT_ERRORS) != 0 ? ISERE_BLOCK_DEVICE_BAD_SECTOR : ISERE_BLOCK_DEVICE_OK;
}

static int __in_range(uint32_t offset, size_t len)
{
  return offset <= ISERE_STORAGE_SIZE && len <= ISERE_STORAGE_SIZE - offset;
}

int isere_block_device_init(isere_block_device_t *device)
{
  *device = (isere_block_device_t){
    .write_size = PHRASE,
    .sector_size = SECTOR_SIZE,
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
  if (!__in_range(offset, len) || offset % PHRASE != 0 || len % PHRASE != 0) {
    return ISERE_BLOCK_DEVICE_FAILED;
  }
  uint32_t address = (uint32_t)__storage_start + offset;
  for (size_t at = 0; at < len; at += PHRASE) {
    uint32_t data[2];
    memcpy(data, (const uint8_t *)buf + at, sizeof(data));
    int rv = __command(CMD_PROGRAM_PHRASE, address + at, data);
    if (rv != ISERE_BLOCK_DEVICE_OK) {
      return rv;
    }
  }
  return ISERE_BLOCK_DEVICE_OK;
}

int isere_block_device_erase(uint32_t sector)
{
  if (sector >= ISERE_STORAGE_SIZE / SECTOR_SIZE) {
    return ISERE_BLOCK_DEVICE_FAILED;
  }
  return __command(CMD_ERASE_SECTOR, (uint32_t)__storage_start + sector * SECTOR_SIZE, NULL);
}

// each command is done when it returns
int isere_block_device_sync(void)
{
  return ISERE_BLOCK_DEVICE_OK;
}
