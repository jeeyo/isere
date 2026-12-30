#ifndef ISERE_RAFT_COMPAT_UV_H_
#define ISERE_RAFT_COMPAT_UV_H_

// Stands in for libuv's header: dqlite's src/raft.h includes <uv.h> and embeds these
// types in its requests, but what isère compiles of it (cmake/raft.cmake) never calls libuv.

#include <stddef.h>

typedef struct uv_loop_s uv_loop_t;
typedef struct uv_stream_s uv_stream_t;

// what uv_encoding.c hands its encoded messages back in
typedef struct uv_buf_s {
  char *base;
  size_t len;
} uv_buf_t;

typedef struct uv_timer_s {
  void *data;
} uv_timer_t;

typedef struct uv_work_s {
  void *data;
} uv_work_t;

#endif /* ISERE_RAFT_COMPAT_UV_H_ */
