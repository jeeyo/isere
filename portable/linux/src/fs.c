#include "storage.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

// include/storage.h on the system's own file system: files in the directory ISERE_STORAGE_DIR,
// created if needed and locked against a second process.

// FreeRTOS's tick is a signal that interrupts system calls (its handler has no SA_RESTART),
// so each call that can return EINTR is repeated.
#define RETRY(rv, call) do { rv = (call); } while (rv < 0 && errno == EINTR)

// where a file is written before it gets its name; not a name users can have
#define NEW_FILE ".new"

static int __dir = -1;

static int __code(void)
{
  switch (errno) {
    case ENOENT: return ISERE_STORAGE_NOT_FOUND;
    case ENOSPC: case EDQUOT: return ISERE_STORAGE_NO_SPACE;
    case ENOMEM: return ISERE_STORAGE_NO_MEMORY;
    default: return ISERE_STORAGE_IO;
  }
}

int isere_storage_open(void)
{
  if (__dir >= 0) {
    return ISERE_STORAGE_BUSY;
  }
  const char *path = getenv("ISERE_STORAGE_DIR");
  if (path == NULL || path[0] == '\0') {
    return ISERE_STORAGE_INVALID;
  }
  if (mkdir(path, 0700) < 0 && errno != EEXIST) {
    return __code();
  }
  int dir, rv;
  RETRY(dir, open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  if (dir < 0) {
    return __code();
  }
  RETRY(rv, flock(dir, LOCK_EX | LOCK_NB));
  if (rv < 0) {
    rv = errno == EWOULDBLOCK ? ISERE_STORAGE_BUSY : __code();
    close(dir);
    return rv;
  }
  unlinkat(dir, NEW_FILE, 0);   // of a write that was interrupted
  __dir = dir;
  return ISERE_STORAGE_OK;
}

void isere_storage_close(void)
{
  if (__dir >= 0) {
    close(__dir);   // and with it the lock
    __dir = -1;
  }
}

int isere_storage_write(const char *name, const isere_storage_part_t *parts, unsigned n)
{
  if (__dir < 0 || !isere_storage_name_ok(name)) {
    return ISERE_STORAGE_INVALID;
  }
  int fd, rv;
  RETRY(fd, openat(__dir, NEW_FILE, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600));
  if (fd < 0) {
    return __code();
  }
  for (unsigned i = 0; i < n; i++) {
    const char *from = parts[i].base;
    size_t left = parts[i].len;
    while (left > 0) {
      ssize_t written;
      RETRY(written, write(fd, from, left));
      if (written < 0) {
        goto fail;
      }
      from += written;
      left -= (size_t)written;
    }
  }
  // the content before the name: a rename that reaches the disk first would show an empty file
  RETRY(rv, fsync(fd));
  if (rv < 0) {
    goto fail;
  }
  close(fd);    // everything is saved, so it has nothing left to report
  RETRY(rv, renameat(__dir, NEW_FILE, __dir, name));
  if (rv < 0) {
    rv = __code();
    unlinkat(__dir, NEW_FILE, 0);
    return rv;
  }
  return ISERE_STORAGE_OK;

fail:
  rv = __code();
  close(fd);
  unlinkat(__dir, NEW_FILE, 0);
  return rv;
}

int isere_storage_size(const char *name, size_t *len)
{
  if (__dir < 0 || !isere_storage_name_ok(name)) {
    return ISERE_STORAGE_INVALID;
  }
  struct stat st;
  if (fstatat(__dir, name, &st, 0) < 0) {
    return __code();
  }
  *len = (size_t)st.st_size;
  return ISERE_STORAGE_OK;
}

int isere_storage_read(const char *name, size_t offset, void *buf, size_t len)
{
  if (__dir < 0 || !isere_storage_name_ok(name)) {
    return ISERE_STORAGE_INVALID;
  }
  int fd;
  RETRY(fd, openat(__dir, name, O_RDONLY | O_CLOEXEC));
  if (fd < 0) {
    return __code();
  }
  int rv = ISERE_STORAGE_OK;
  struct stat st;
  if (fstat(fd, &st) < 0) {
    rv = __code();
  } else if (offset > (size_t)st.st_size || len > (size_t)st.st_size - offset) {
    rv = ISERE_STORAGE_INVALID;
  }
  size_t got = 0;
  while (rv == ISERE_STORAGE_OK && got < len) {
    ssize_t n;
    RETRY(n, pread(fd, (char *)buf + got, len - got, (off_t)(offset + got)));
    if (n <= 0) {
      rv = ISERE_STORAGE_IO;
      break;
    }
    got += (size_t)n;
  }
  close(fd);
  return rv;
}

int isere_storage_remove(const char *name)
{
  if (__dir < 0 || !isere_storage_name_ok(name)) {
    return ISERE_STORAGE_INVALID;
  }
  int rv;
  RETRY(rv, unlinkat(__dir, name, 0));
  return rv < 0 && errno != ENOENT ? __code() : ISERE_STORAGE_OK;
}

int isere_storage_list(void (*cb)(void *arg, const char *name), void *arg)
{
  if (__dir < 0) {
    return ISERE_STORAGE_INVALID;
  }
  // its own descriptor, since closedir() closes it
  int fd;
  RETRY(fd, openat(__dir, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  DIR *dir = fd < 0 ? NULL : fdopendir(fd);
  if (dir == NULL) {
    int rv = __code();
    if (fd >= 0) {
      close(fd);
    }
    return rv;
  }
  struct dirent *e;
  errno = 0;
  while ((e = readdir(dir)) != NULL) {
    if (isere_storage_name_ok(e->d_name)) {
      cb(arg, e->d_name);
    }
    errno = 0;
  }
  int rv = errno != 0 ? __code() : ISERE_STORAGE_OK;
  closedir(dir);
  return rv;
}

int isere_storage_sync(void)
{
  if (__dir < 0) {
    return ISERE_STORAGE_INVALID;
  }
  int rv;
  RETRY(rv, fsync(__dir));
  return rv < 0 ? __code() : ISERE_STORAGE_OK;
}
