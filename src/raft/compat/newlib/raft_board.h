#ifndef ISERE_RAFT_COMPAT_RAFT_BOARD_H_
#define ISERE_RAFT_COMPAT_RAFT_BOARD_H_

// Included before each of dqlite's Raft sources on a board (cmake/raft.cmake), for
// what they assume of a 64-bit Linux host.

#include <stdatomic.h>
#include <stdint.h>

// src/lib/sm.c numbers its state machines with a 64-bit atomic, which a Cortex-M4 has no
// instruction for. All of isère's Raft work runs on the httpd task, so a plain counter does.
#define atomic_uint_least64_t uint64_t

// TRACE_ARG() picks a function by exact type and has none for int: int32_t is long on
// arm-none-eabi. Tracing is for debugging dqlite, so boards go without.
#include "src/tracing.h"
#undef CRASH_TRACE
#define CRASH_TRACE(...) ((void)0)
#undef tracef0
#define tracef0(LEVEL, ...) ((void)0)

#endif /* ISERE_RAFT_COMPAT_RAFT_BOARD_H_ */
