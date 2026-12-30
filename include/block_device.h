#ifndef ISERE_BLOCK_DEVICE_H_
#define ISERE_BLOCK_DEVICE_H_

#include <stddef.h>
#include <stdint.h>

// The board's driver for what it stores data on (ISERE_WITH_STORAGE), in
// portable/<board>/src/block_device.c: the chip's own flash, a flash chip, an SD card, a USB
// drive... src/littlefs.c keeps isère's files on it (include/storage.h).
//
// The driver gives isère one area of ISERE_STORAGE_SIZE bytes (ISERE_STORAGE_KB) that keeps its
// data without power. Offsets count from its start; where that is, is the driver's business.
// All functions are called from the httpd task, which serves nothing meanwhile: none may wait
// without a limit.

// Bytes written at once are at most this, and three buffers have this size. A board whose
// device has larger blocks (512 bytes on an SD card, 512 or 4096 on a USB drive) sets it in
// its platform_features.cmake.
#ifndef ISERE_STORAGE_CACHE_SIZE
#define ISERE_STORAGE_CACHE_SIZE 256
#endif

enum {
  ISERE_BLOCK_DEVICE_OK = 0,
  // of a write or erase: this sector doesn't take the data, and isère uses another one
  ISERE_BLOCK_DEVICE_BAD_SECTOR = -1,
  // the device is gone or doesn't answer: isère leaves it alone until the storage is opened
  // again. Once it was gone, return this until the next init, even if a device is back: it may
  // be another one.
  ISERE_BLOCK_DEVICE_FAILED = -2,
};

typedef struct {
  uint32_t write_size;    // bytes read and written at once; ISERE_STORAGE_CACHE_SIZE is a
                          // multiple
  uint32_t sector_size;   // bytes erased at once; a multiple of ISERE_STORAGE_CACHE_SIZE, at
                          // least 4 * write_size (a device with smaller ones reports groups),
                          // and at most a fifth of the area. Never change it for a device in use.
  // 1 for a card or drive: it is written without erasing it first, and may hold something that
  // isn't isère's. The area is then only set up if it is blank. It may save writes in any order,
  // and part of the last ones when the power goes.
  // 0 for flash: it is erased before it is written, saves each write before the next one, and is
  // isère's whatever it holds.
  uint32_t foreign;
} isere_block_device_t;

// Gets the device ready and describes it. It may wait for it, a few seconds at most, and fails
// if there is none or it is smaller than the area. Called at each open, so again after a failure.
int isere_block_device_init(isere_block_device_t *device);
// offset and len are multiples of write_size; buf may have any alignment. Any error counts as a
// failed device, so return data that doesn't pass the device's own error correction as it is: a
// write that the power interrupted may leave some, and isère doesn't use it.
int isere_block_device_read(uint32_t offset, void *buf, size_t len);
// offset and len are multiples of write_size. buf is in RAM, aligned to 4 bytes, and len is at
// most ISERE_STORAGE_CACHE_SIZE. On flash, the range has been erased since it was last written.
int isere_block_device_write(uint32_t offset, const void *buf, size_t len);
// Makes a sector of flash writable. Never called on a foreign device: isère overwrites there.
int isere_block_device_erase(uint32_t sector);
// Returns once every write and erase before it survives losing power. Nothing to do on a
// device that finishes each before it returns.
int isere_block_device_sync(void);

#endif /* ISERE_BLOCK_DEVICE_H_ */
