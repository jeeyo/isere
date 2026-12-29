#include "store.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

// FreeRTOS's tick is a signal that interrupts system calls (its handler has no SA_RESTART),
// so each call that can return EINTR is repeated.
#define RETRY(rv, call) do { rv = (call); } while (rv < 0 && errno == EINTR)

#define TMP_SUFFIX ".tmp"

typedef struct {
  int dir;
} posix_t;

static int __code(void)
{
  switch (errno) {
    case ENOENT: return RAFT_NOTFOUND;
    case ENOSPC: return RAFT_NOSPACE;
    case EACCES: return RAFT_UNAUTHORIZED;
    default: return RAFT_IOERR;
  }
}

static int __fs_write(void *ctx, const char *name, const struct raft_buffer *parts, unsigned n)
{
  posix_t *p = ctx;
  char tmp[ISERE_RAFT_FILE_NAME_MAX + sizeof(TMP_SUFFIX)];
  snprintf(tmp, sizeof(tmp), "%s" TMP_SUFFIX, name);

  int fd, rv;
  RETRY(fd, openat(p->dir, tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600));
  if (fd < 0) {
    return __code();
  }
  for (unsigned i = 0; i < n; i++) {
    const char *from = parts[i].base;
    size_t left = parts[i].len;
    while (left > 0) {
      ssize_t written;
      RETRY(written, write(fd, from, left));
      if (written <= 0) {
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
  if (close(fd) < 0 && errno != EINTR) {
    return __code();
  }
  RETRY(rv, renameat(p->dir, tmp, p->dir, name));
  return rv < 0 ? __code() : 0;

fail:
  rv = __code();
  close(fd);
  unlinkat(p->dir, tmp, 0);
  return rv;
}

static int __fs_read(void *ctx, const char *name, void **data, size_t *len)
{
  posix_t *p = ctx;
  int fd;
  RETRY(fd, openat(p->dir, name, O_RDONLY | O_CLOEXEC));
  if (fd < 0) {
    return __code();
  }
  struct stat st;
  int rv = RAFT_IOERR;
  *data = NULL;
  if (fstat(fd, &st) < 0) {
    goto done;
  }
  *len = (size_t)st.st_size;
  *data = raft_malloc(*len > 0 ? *len : 1);
  if (*data == NULL) {
    rv = RAFT_NOMEM;
    goto done;
  }
  size_t got = 0;
  while (got < *len) {
    ssize_t n;
    RETRY(n, read(fd, (char *)*data + got, *len - got));
    if (n <= 0) {
      goto done;
    }
    got += (size_t)n;
  }
  rv = 0;

done:
  close(fd);
  if (rv != 0) {
    raft_free(*data);
    *data = NULL;
  }
  return rv;
}

static int __fs_remove(void *ctx, const char *name)
{
  posix_t *p = ctx;
  int rv;
  RETRY(rv, unlinkat(p->dir, name, 0));
  return rv < 0 && errno != ENOENT ? __code() : 0;
}

static int __fs_list(void *ctx, void (*cb)(void *arg, const char *name), void *arg)
{
  posix_t *p = ctx;
  // its own descriptor, since closedir() closes it
  int fd;
  RETRY(fd, openat(p->dir, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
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
    cb(arg, e->d_name);
    errno = 0;
  }
  int rv = errno != 0 ? __code() : 0;
  closedir(dir);
  return rv;
}

static int __fs_sync(void *ctx)
{
  posix_t *p = ctx;
  int rv;
  RETRY(rv, fsync(p->dir));
  return rv < 0 ? __code() : 0;
}

static void __fs_close(void *ctx)
{
  posix_t *p = ctx;
  close(p->dir);  // and with it the lock
  raft_free(p);
}

static void __remove_tmp(void *arg, const char *name)
{
  size_t len = strlen(name);
  if (len > strlen(TMP_SUFFIX) && strcmp(name + len - strlen(TMP_SUFFIX), TMP_SUFFIX) == 0) {
    __fs_remove(arg, name);
  }
}

int isere_raft_fs_posix(isere_raft_fs_t *fs, const char *dir)
{
  if (mkdir(dir, 0700) < 0 && errno != EEXIST) {
    return __code();
  }
  posix_t *p = raft_malloc(sizeof(*p));
  if (p == NULL) {
    return RAFT_NOMEM;
  }
  RETRY(p->dir, open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  if (p->dir < 0) {
    int rv = __code();
    raft_free(p);
    return rv;
  }
  int rv;
  RETRY(rv, flock(p->dir, LOCK_EX | LOCK_NB));
  if (rv < 0) {
    rv = errno == EWOULDBLOCK ? RAFT_BUSY : __code();
    __fs_close(p);
    return rv;
  }
  // of writes that power loss or a kill interrupted
  rv = __fs_list(p, __remove_tmp, p);
  if (rv != 0) {
    __fs_close(p);
    return rv;
  }
  *fs = (isere_raft_fs_t){
    .ctx = p,
    .write = __fs_write,
    .read = __fs_read,
    .remove = __fs_remove,
    .list = __fs_list,
    .sync = __fs_sync,
    .close = __fs_close,
  };
  return 0;
}
