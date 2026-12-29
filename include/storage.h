#ifndef ISERE_STORAGE_H_
#define ISERE_STORAGE_H_

#include <stddef.h>
#include <stdint.h>

// Persistent storage (ISERE_WITH_STORAGE): a few small named files that survive losing power,
// the same on every platform. Implemented by one of
//
//   portable/<platform>/src/fs.c   on the platform's own file system, where it has one (Linux)
//   src/littlefs.c                 on littlefs, over the board's driver (include/block_device.h)
//
// Used from one task, the httpd task. A write may stop everything else for a while on a board
// (PORTING.md, "Persistent storage"). What a file holds isn't checked when it is read: whoever
// must notice a device that lost some of it keeps a checksum in the file.

enum {
  ISERE_STORAGE_OK = 0,
  ISERE_STORAGE_NOT_FOUND = -1,
  ISERE_STORAGE_NO_SPACE = -2,
  ISERE_STORAGE_NO_MEMORY = -3,
  ISERE_STORAGE_INVALID = -4,   // a name or range that can't be, or storage that isn't open
  ISERE_STORAGE_BUSY = -5,      // another process has it open
  ISERE_STORAGE_DAMAGED = -6,   // it was in use and can't be read any more
  ISERE_STORAGE_LAYOUT = -7,    // it was made with another size (ISERE_STORAGE_KB)
  ISERE_STORAGE_IO = -8,
  ISERE_STORAGE_NO_DEVICE = -9, // none there, or it doesn't answer; opening it later may work
  ISERE_STORAGE_FOREIGN = -10,  // it holds something that isn't isère's; blank it to use it
  // the board's driver and settings don't fit (include/block_device.h)
  ISERE_STORAGE_WRITE_SIZE = -11,
  ISERE_STORAGE_SECTOR_SIZE = -12,
  ISERE_STORAGE_SECTORS = -13,
};

// letters, digits, '.', '_' and '-', not starting with '.'
#define ISERE_STORAGE_NAME_MAX 31

typedef struct {
  const void *base;
  size_t len;
} isere_storage_part_t;

// Storage that was never used becomes empty storage. On a removable device that takes a blank
// one; anything else on it stays, and isn't isère's to erase. Storage that was used is never erased,
// whatever its state: what it held may be what the caller must not forget.
int isere_storage_open(void);
void isere_storage_close(void);

// Replaces a file as a whole with the parts, one after the other: after losing power it has
// its old content (or doesn't exist) or the new one. The same after a failure.
int isere_storage_write(const char *name, const isere_storage_part_t *parts, unsigned n);
int isere_storage_size(const char *name, size_t *len);
// exactly `len` bytes from `offset`; ISERE_STORAGE_INVALID if the file has fewer
int isere_storage_read(const char *name, size_t offset, void *buf, size_t len);
// a file that doesn't exist is fine
int isere_storage_remove(const char *name);
// in no particular order; `cb` must not change the storage
int isere_storage_list(void (*cb)(void *arg, const char *name), void *arg);
// Every write and remove before it survives losing power. Without it, any of them may not,
// whatever their order.
int isere_storage_sync(void);

static inline const char *isere_storage_strerror(int code)
{
  switch (code) {
    case ISERE_STORAGE_OK: return "ok";
    case ISERE_STORAGE_NOT_FOUND: return "no such file";
    case ISERE_STORAGE_NO_SPACE: return "the storage is full";
    case ISERE_STORAGE_NO_MEMORY: return "out of memory";
    case ISERE_STORAGE_INVALID: return "invalid name or range, or the storage isn't open";
    case ISERE_STORAGE_BUSY: return "the storage is already open";
    case ISERE_STORAGE_DAMAGED: return "the storage is damaged";
    case ISERE_STORAGE_LAYOUT: return "the storage was made with another size";
    case ISERE_STORAGE_NO_DEVICE: return "there is no storage device, or it doesn't answer";
    case ISERE_STORAGE_FOREIGN: return "the storage device holds something else; blank it first";
    case ISERE_STORAGE_WRITE_SIZE: return "the device's write_size must divide ISERE_STORAGE_CACHE_SIZE";
    case ISERE_STORAGE_SECTOR_SIZE:
      return "the device's sector_size must be a multiple of ISERE_STORAGE_CACHE_SIZE and at least 4 * write_size";
    case ISERE_STORAGE_SECTORS: return "ISERE_STORAGE_KB must be a whole number of the device's sectors, at least 5";
    default: return "I/O error";
  }
}

static inline int isere_storage_name_ok(const char *name)
{
  size_t n = 0;
  for (; name[n] != '\0'; n++) {
    char c = name[n];
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
          c == '_' || c == '-' || (c == '.' && n > 0))) {
      return 0;
    }
  }
  return n > 0 && n <= ISERE_STORAGE_NAME_MAX;
}

#endif /* ISERE_STORAGE_H_ */
