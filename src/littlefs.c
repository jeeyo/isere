#include "storage.h"

#include <string.h>

#include "lfs.h"
#include "block_device.h"
#include "watchdog.h"

// include/storage.h on a board's block device (include/block_device.h), with the library
// littlefs (3rdparty/littlefs).
//
// The last sector of the area holds a mark, in two copies, written once when the storage is
// first set up. Without it no open ever succeeded, so there is nothing of isère's to lose and
// the area is formatted. With it, storage that doesn't mount is damaged, and stays as it is: an
// empty one in its place would be a node that forgot what it promised.
//
// The mark is only found if the area ends where it did. Before formatting, isère also looks for
// littlefs at the start, for when the area was made with another size and that end moved.
//
// What an unmarked area holds is often older firmware, but on a removable device it may be
// someone's data. There, only a blank area is set up. A third mark says that a setup is under
// way, for when the power goes before it is done.

#define MARK_MAGIC 0x53455249u    // "IRES" in flash
#define SETUP_MAGIC 0x3f455249u   // "IRE?"
#define MARK_VERSION 1
#define MARK_COPIES 2             // so that a bad bit doesn't pass for storage never used
#define SETUP_SLOT MARK_COPIES

#define CACHE_SIZE ISERE_STORAGE_CACHE_SIZE   // small files up to this size share a sector
#define LOOKAHEAD_SIZE 16
#define BLOCK_CYCLES 500          // erases before littlefs moves its metadata elsewhere

// where a new file is written before it gets its name; not a name users can have
#define NEW_FILE ".new"

typedef struct {
  uint32_t magic;
  uint32_t version;
  uint32_t sector_size;
  uint32_t sectors;
  uint32_t crc;                   // of the fields above
} mark_t;

static struct {
  int open;
  lfs_t lfs;
  struct lfs_config config;
  isere_block_device_t device;
  uint32_t sectors;               // of the area
  int failed;                     // the device, until the storage is opened again
  uint32_t read_cache[CACHE_SIZE / 4];
  uint32_t prog_cache[CACHE_SIZE / 4];
  uint32_t file_cache[CACHE_SIZE / 4];
  uint32_t lookahead[LOOKAHEAD_SIZE / 4];
} __s;

static int __code(int err)
{
  // littlefs may report a device that failed as something else
  if (__s.failed) {
    return ISERE_STORAGE_IO;
  }
  switch (err) {
    case LFS_ERR_OK: return ISERE_STORAGE_OK;
    case LFS_ERR_NOENT: return ISERE_STORAGE_NOT_FOUND;
    case LFS_ERR_NOSPC: return ISERE_STORAGE_NO_SPACE;
    case LFS_ERR_NOMEM: return ISERE_STORAGE_NO_MEMORY;
    case LFS_ERR_CORRUPT: return ISERE_STORAGE_DAMAGED;
    default: return ISERE_STORAGE_IO;
  }
}

// The device's functions. Once it failed it isn't touched again: what littlefs has in memory
// may not match it any more, nor be of the same device.

static int __noted(int rv)
{
  if (rv == ISERE_BLOCK_DEVICE_FAILED) {
    __s.failed = 1;
  }
  return rv;
}

// Any error is a failure: littlefs can't go on after one without risking files it had saved.
static int __read(uint32_t offset, void *buf, size_t len)
{
  if (__s.failed || isere_block_device_read(offset, buf, len) != 0) {
    __s.failed = 1;
    return ISERE_BLOCK_DEVICE_FAILED;
  }
  return ISERE_BLOCK_DEVICE_OK;
}

static int __write(uint32_t offset, const void *buf, size_t len)
{
  return __s.failed ? ISERE_BLOCK_DEVICE_FAILED : __noted(isere_block_device_write(offset, buf, len));
}

static int __sync(void)
{
  return __s.failed ? ISERE_BLOCK_DEVICE_FAILED : __noted(isere_block_device_sync());
}

// littlefs counts on what a sector held being gone. A card or drive just overwrites, and may
// save writes in any order: when the power goes twice, a write that failed the first time could
// complete the second one, and come back. So there the sector is made blank, for good, before
// anything is written.
static int __erase(uint32_t sector)
{
  // up to 0.4 s each, and setting up the storage takes one for every sector
  isere_watchdog_feed();
  if (!__s.device.foreign) {
    return __s.failed ? ISERE_BLOCK_DEVICE_FAILED : __noted(isere_block_device_erase(sector));
  }
  // littlefs copies what it needs out of its read buffer at once, so it only has to know that
  // the buffer holds nothing now
  __s.lfs.rcache.block = (lfs_block_t)-1;
  memset(__s.read_cache, 0xff, CACHE_SIZE);
  for (uint32_t at = 0; at < __s.device.sector_size; at += CACHE_SIZE) {
    int rv = __write(sector * __s.device.sector_size + at, __s.read_cache, CACHE_SIZE);
    if (rv != ISERE_BLOCK_DEVICE_OK) {
      return rv;
    }
  }
  return __sync();
}

// never LFS_ERR_CORRUPT: littlefs would go on with what the storage held before
static int __bd_read(const struct lfs_config *c, lfs_block_t block, lfs_off_t off, void *buf, lfs_size_t size)
{
  return __read(block * c->block_size + off, buf, size) == 0 ? LFS_ERR_OK : LFS_ERR_IO;
}

// LFS_ERR_CORRUPT makes littlefs use another sector
static int __changed(int rv)
{
  return rv == 0 ? LFS_ERR_OK : rv == ISERE_BLOCK_DEVICE_BAD_SECTOR ? LFS_ERR_CORRUPT : LFS_ERR_IO;
}

static int __bd_prog(const struct lfs_config *c, lfs_block_t block, lfs_off_t off, const void *buf, lfs_size_t size)
{
  return __changed(__write(block * c->block_size + off, buf, size));
}

static int __bd_erase(const struct lfs_config *c, lfs_block_t block)
{
  (void)c;
  return __changed(__erase(block));
}

static int __bd_sync(const struct lfs_config *c)
{
  (void)c;
  return __sync() == 0 ? LFS_ERR_OK : LFS_ERR_IO;
}

// the last sector: the copies of the mark, then the one of a setup under way
static uint32_t __slot_size(void)
{
  return (sizeof(mark_t) + __s.device.write_size - 1) / __s.device.write_size * __s.device.write_size;
}

static uint32_t __slot_offset(unsigned slot)
{
  return (__s.sectors - 1) * __s.device.sector_size + slot * __slot_size();
}

static uint32_t __mark_crc(const mark_t *mark)
{
  return lfs_crc(0xffffffff, mark, offsetof(mark_t, crc));
}

// 1 if there is a mark in the slot, 0 if not, or an error. This and the functions below use the
// files' buffer, which is free whenever they run.
static int __slot_read(unsigned slot, uint32_t magic, mark_t *mark)
{
  if (__read(__slot_offset(slot), __s.file_cache, __slot_size()) != 0) {
    return ISERE_STORAGE_IO;
  }
  memcpy(mark, __s.file_cache, sizeof(*mark));
  return mark->magic == magic && mark->crc == __mark_crc(mark);
}

static int __slot_write(unsigned slot, uint32_t magic)
{
  mark_t written, mark = {
    .magic = magic,
    .version = MARK_VERSION,
    .sector_size = __s.device.sector_size,
    .sectors = __s.sectors,
  };
  mark.crc = __mark_crc(&mark);
  memset(__s.file_cache, 0xff, CACHE_SIZE);
  memcpy(__s.file_cache, &mark, sizeof(mark));
  if (__write(__slot_offset(slot), __s.file_cache, __slot_size()) != 0 || __slot_read(slot, magic, &written) != 1) {
    return ISERE_STORAGE_IO;
  }
  return ISERE_STORAGE_OK;
}

static int __same_layout(const mark_t *mark)
{
  return mark->version == MARK_VERSION && mark->sector_size == __s.device.sector_size && mark->sectors == __s.sectors;
}

// 1 if each write unit of the range is all 0x00 or all 0xff, 0 if not, or an error
static int __blank(uint32_t offset, uint32_t len)
{
  const uint8_t *buf = (const uint8_t *)__s.file_cache;
  uint32_t unit = __s.device.write_size;
  for (uint32_t end = offset + len; offset < end; offset += unit) {
    if (__read(offset, __s.file_cache, unit) != 0) {
      return ISERE_STORAGE_IO;
    }
    if ((buf[0] != 0x00 && buf[0] != 0xff) || memcmp(buf, buf + 1, unit - 1) != 0) {
      return 0;
    }
  }
  return 1;
}

// 1 if the area starts with a littlefs of another size, 0 if not, or an error. littlefs has its
// sizes at the start of its first two sectors (3rdparty/littlefs/SPEC.md); as they may have been
// of another size too, and one of them may be half written, all places the second can be at are
// looked at.
static int __other_layout(void)
{
  uint32_t area = __s.sectors * __s.device.sector_size;
  uint32_t len = (32 + __s.device.write_size - 1) / __s.device.write_size * __s.device.write_size;
  for (uint32_t at = 0; at < area; at = at == 0 ? CACHE_SIZE : at * 2) {
    if (__read(at, __s.file_cache, len) != 0) {
      return ISERE_STORAGE_IO;
    }
    const uint32_t *words = __s.file_cache;
    uint32_t sector_size = lfs_fromle32(words[6]), sectors = lfs_fromle32(words[7]);
    if (memcmp(&words[2], "littlefs", 8) == 0 && (at == 0 || at == sector_size) &&
        (sector_size != __s.device.sector_size || sectors != __s.sectors - 1)) {
      return 1;
    }
    if (at > area / 2) {
      break;
    }
  }
  return 0;
}

// before the first format: may the area be used? Then an empty last sector but for a mark that
// a setup is under way.
static int __setup_begin(void)
{
  mark_t mark;
  int rv = __slot_read(SETUP_SLOT, SETUP_MAGIC, &mark);
  if (rv < 0) {
    return rv;
  }
  if (rv && __same_layout(&mark)) {
    // go on with it. If the power went while a copy of the mark was being written, the format
    // was done, and the sector can be erased for another try.
    rv = __s.device.foreign ? 1 : __blank(__slot_offset(0), MARK_COPIES * __slot_size());
    if (rv != 0) {
      return rv < 0 ? rv : ISERE_STORAGE_OK;
    }
  } else {
    rv = __other_layout();
    if (rv != 0) {
      return rv < 0 ? rv : ISERE_STORAGE_LAYOUT;
    }
    if (__s.device.foreign) {
      // the slot itself may hold a mark that was being written when the power went
      uint32_t slot = __slot_offset(SETUP_SLOT), after = slot + __slot_size();
      rv = __blank(0, slot);
      if (rv == 1) {
        rv = __blank(after, __s.sectors * __s.device.sector_size - after);
      }
      if (rv != 1) {
        return rv < 0 ? rv : ISERE_STORAGE_FOREIGN;
      }
    }
  }
  // a foreign one is blank already. Blanking it again, half done, could pass for someone's data.
  if ((!__s.device.foreign && __erase(__s.sectors - 1) != 0) || __slot_write(SETUP_SLOT, SETUP_MAGIC) != ISERE_STORAGE_OK || __sync() != 0) {
    return ISERE_STORAGE_IO;
  }
  return ISERE_STORAGE_OK;
}

// after it: from here on this is storage in use
static int __setup_end(void)
{
  if (__sync() != 0) {
    return ISERE_STORAGE_IO;
  }
  for (unsigned i = 0; i < MARK_COPIES; i++) {
    if (__slot_write(i, MARK_MAGIC) != ISERE_STORAGE_OK) {
      return ISERE_STORAGE_IO;
    }
  }
  return __sync() == 0 ? ISERE_STORAGE_OK : ISERE_STORAGE_IO;
}

int isere_storage_open(void)
{
  if (__s.open) {
    return ISERE_STORAGE_BUSY;
  }
  memset(&__s, 0, sizeof(__s));
  isere_block_device_t *device = &__s.device;
  if (isere_block_device_init(device) != 0) {
    return ISERE_STORAGE_NO_DEVICE;
  }
  if (device->write_size == 0 || CACHE_SIZE % device->write_size != 0) {
    return ISERE_STORAGE_WRITE_SIZE;
  }
  if (device->sector_size == 0 || device->sector_size % CACHE_SIZE != 0 ||
      device->sector_size / 4 < device->write_size) {
    return ISERE_STORAGE_SECTOR_SIZE;
  }
  // littlefs needs two sectors for its directory and two to move data around, isère one
  __s.sectors = ISERE_STORAGE_SIZE / device->sector_size;
  if (ISERE_STORAGE_SIZE % device->sector_size != 0 || __s.sectors < 5) {
    return ISERE_STORAGE_SECTORS;
  }
  __s.config = (struct lfs_config){
    .read = __bd_read,
    .prog = __bd_prog,
    .erase = __bd_erase,
    .sync = __bd_sync,
    .read_size = device->write_size,
    .prog_size = device->write_size,
    .block_size = device->sector_size,
    .block_count = __s.sectors - 1,
    .block_cycles = BLOCK_CYCLES,
    .cache_size = CACHE_SIZE,
    .lookahead_size = LOOKAHEAD_SIZE,
    .read_buffer = __s.read_cache,
    .prog_buffer = __s.prog_cache,
    .lookahead_buffer = __s.lookahead,
    .name_max = ISERE_STORAGE_NAME_MAX,
  };

  mark_t mark;
  int marked = 0;
  for (unsigned i = 0; i < MARK_COPIES && marked == 0; i++) {
    marked = __slot_read(i, MARK_MAGIC, &mark);
  }
  if (marked < 0) {
    return marked;
  }
  if (marked && !__same_layout(&mark)) {
    return ISERE_STORAGE_LAYOUT;
  }
  int rv = marked ? ISERE_STORAGE_OK : __setup_begin();
  if (rv != ISERE_STORAGE_OK) {
    return rv;
  }
  int err = marked ? LFS_ERR_OK : lfs_format(&__s.lfs, &__s.config);
  if (err == LFS_ERR_OK) {
    err = lfs_mount(&__s.lfs, &__s.config);
  }
  if (err != LFS_ERR_OK) {
    // littlefs reports some damage as other errors
    return marked && err != LFS_ERR_IO ? ISERE_STORAGE_DAMAGED : __code(err);
  }
  rv = marked ? ISERE_STORAGE_OK : __setup_end();
  if (rv == ISERE_STORAGE_OK) {
    err = lfs_remove(&__s.lfs, NEW_FILE);
    rv = err == LFS_ERR_NOENT ? ISERE_STORAGE_OK : __code(err);
  }
  if (rv != ISERE_STORAGE_OK) {
    lfs_unmount(&__s.lfs);
    return rv;
  }
  __s.open = 1;
  return ISERE_STORAGE_OK;
}

void isere_storage_close(void)
{
  if (__s.open) {
    lfs_unmount(&__s.lfs);
    __s.open = 0;
  }
}

static int __file_open(lfs_file_t *file, const char *name, int flags)
{
  static struct lfs_file_config config;   // littlefs keeps a pointer to it
  config.buffer = __s.file_cache;
  return lfs_file_opencfg(&__s.lfs, file, name, flags, &config);
}

// The code of a change. One that failed, for lack of room say, can leave part of itself in
// littlefs's buffers, and the next change would stop at an assertion. Mounting again drops it;
// the device has the state before the change.
static int __change_code(int err)
{
  if (err != LFS_ERR_OK && err != LFS_ERR_NOENT && !__s.failed) {
    lfs_unmount(&__s.lfs);
    if (lfs_mount(&__s.lfs, &__s.config) != LFS_ERR_OK) {
      __s.failed = 1;
    }
  }
  return __code(err);
}

int isere_storage_write(const char *name, const isere_storage_part_t *parts, unsigned n)
{
  if (!__s.open || !isere_storage_name_ok(name)) {
    return ISERE_STORAGE_INVALID;
  }
  // littlefs replaces the content of an existing file only when it is closed, but creates a
  // new one, empty, when it is opened
  struct lfs_info info;
  int err = lfs_stat(&__s.lfs, name, &info);
  if (err != LFS_ERR_OK && err != LFS_ERR_NOENT) {
    return __code(err);
  }
  const char *target = err == LFS_ERR_OK ? name : NEW_FILE;

  lfs_file_t file;
  err = __file_open(&file, target, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC);
  if (err != LFS_ERR_OK) {
    return __change_code(err);
  }
  for (unsigned i = 0; i < n && err == LFS_ERR_OK; i++) {
    lfs_ssize_t written = parts[i].len > 0 ? lfs_file_write(&__s.lfs, &file, parts[i].base, parts[i].len) : 0;
    if (written < 0) {
      err = written;    // and closing it now leaves the old content
    }
  }
  int closed = lfs_file_close(&__s.lfs, &file);
  if (err == LFS_ERR_OK) {
    err = closed;
  }
  if (err == LFS_ERR_OK && target != name) {
    err = lfs_rename(&__s.lfs, target, name);
  }
  int rv = __change_code(err);
  if (rv != ISERE_STORAGE_OK && target != name && !__s.failed) {
    __change_code(lfs_remove(&__s.lfs, target));
  }
  return rv;
}

int isere_storage_size(const char *name, size_t *len)
{
  if (!__s.open || !isere_storage_name_ok(name)) {
    return ISERE_STORAGE_INVALID;
  }
  struct lfs_info info;
  int err = lfs_stat(&__s.lfs, name, &info);
  if (err == LFS_ERR_OK) {
    *len = info.size;
  }
  return __code(err);
}

int isere_storage_read(const char *name, size_t offset, void *buf, size_t len)
{
  if (!__s.open || !isere_storage_name_ok(name)) {
    return ISERE_STORAGE_INVALID;
  }
  lfs_file_t file;
  int err = __file_open(&file, name, LFS_O_RDONLY);
  if (err != LFS_ERR_OK) {
    return __code(err);
  }
  int rv = ISERE_STORAGE_OK;
  size_t size = (size_t)lfs_file_size(&__s.lfs, &file);
  if (offset > size || len > size - offset) {
    rv = ISERE_STORAGE_INVALID;
  } else if (len > 0) {
    lfs_soff_t at = lfs_file_seek(&__s.lfs, &file, (lfs_soff_t)offset, LFS_SEEK_SET);
    lfs_ssize_t got = at < 0 ? at : lfs_file_read(&__s.lfs, &file, buf, len);
    rv = got < 0 ? __code(got) : (size_t)got == len ? ISERE_STORAGE_OK : ISERE_STORAGE_IO;
  }
  err = lfs_file_close(&__s.lfs, &file);
  return rv != ISERE_STORAGE_OK ? rv : __code(err);
}

int isere_storage_remove(const char *name)
{
  if (!__s.open || !isere_storage_name_ok(name)) {
    return ISERE_STORAGE_INVALID;
  }
  int err = lfs_remove(&__s.lfs, name);
  return err == LFS_ERR_NOENT ? ISERE_STORAGE_OK : __change_code(err);
}

int isere_storage_list(void (*cb)(void *arg, const char *name), void *arg)
{
  if (!__s.open) {
    return ISERE_STORAGE_INVALID;
  }
  lfs_dir_t dir;
  int err = lfs_dir_open(&__s.lfs, &dir, "/");
  if (err != LFS_ERR_OK) {
    return __code(err);
  }
  struct lfs_info info;
  while ((err = lfs_dir_read(&__s.lfs, &dir, &info)) > 0) {
    if (info.type == LFS_TYPE_REG && isere_storage_name_ok(info.name)) {
      cb(arg, info.name);
    }
  }
  int closed = lfs_dir_close(&__s.lfs, &dir);
  return __code(err != LFS_ERR_OK ? err : closed);
}

int isere_storage_sync(void)
{
  // littlefs has saved each change when its call returns: it ends with __bd_sync()
  return !__s.open ? ISERE_STORAGE_INVALID : __s.failed ? ISERE_STORAGE_IO : ISERE_STORAGE_OK;
}
