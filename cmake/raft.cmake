# Consensus between isère nodes and its storage (ISERE_WITH_RAFT), as static libraries:
#
#   isere_raft       the Raft core of dqlite (3rdparty/dqlite), without its libuv I/O,
#                    SQLite or anything else of dqlite's; used through struct raft_io
#   isere_littlefs   littlefs (3rdparty/littlefs), where a board keeps Raft's state
#
# Both are compiled from the submodules as they are. tests/raft builds dqlite's own
# Raft tests from the same source list.

include_guard(GLOBAL)

set(ISERE_DQLITE_DIR "${ISERE_DIR}/3rdparty/dqlite")
set(ISERE_LITTLEFS_DIR "${ISERE_DIR}/3rdparty/littlefs")

if(NOT EXISTS "${ISERE_DQLITE_DIR}/src/raft.h" OR NOT EXISTS "${ISERE_LITTLEFS_DIR}/lfs.h")
  message(FATAL_ERROR "ISERE_WITH_RAFT needs two more submodules; run:\n"
    "  git -C ${ISERE_DIR} submodule update --init 3rdparty/dqlite 3rdparty/littlefs")
endif()

# every src/raft/*.c of dqlite's except its libuv I/O (uv*.c, syscall.c) and its test
# fixture (fixture.c); src/lib/sm.c checks state transitions
set(ISERE_RAFT_SOURCES)
foreach(_name byte callbacks client configuration convert election entry err flags heap log
    membership progress raft recv recv_append_entries recv_append_entries_result
    recv_install_snapshot recv_request_vote recv_request_vote_result recv_timeout_now
    replication snapshot start state tick)
  list(APPEND ISERE_RAFT_SOURCES "${ISERE_DQLITE_DIR}/src/raft/${_name}.c")
endforeach()
list(APPEND ISERE_RAFT_SOURCES "${ISERE_DQLITE_DIR}/src/lib/sm.c")
# the encoding of its messages, which needs nothing of libuv's but a struct
list(APPEND ISERE_RAFT_SOURCES "${ISERE_DQLITE_DIR}/src/raft/uv_encoding.c")

set(ISERE_RAFT_INCLUDE_DIRS
  "${ISERE_DIR}/src/raft/compat"
  "${ISERE_DQLITE_DIR}"
  "${ISERE_DQLITE_DIR}/include")

function(isere_add_raft_libraries)
  add_library(isere_raft STATIC ${ISERE_RAFT_SOURCES})
  target_include_directories(isere_raft PUBLIC ${ISERE_RAFT_INCLUDE_DIRS})
  target_compile_definitions(isere_raft PRIVATE _GNU_SOURCE)
  target_compile_options(isere_raft PRIVATE -std=gnu11 -w)
  if(CMAKE_SYSTEM_NAME STREQUAL Generic)
    target_include_directories(isere_raft PRIVATE "${ISERE_DIR}/src/raft/compat/newlib")
    target_compile_options(isere_raft PRIVATE -include raft_board.h)
  else()
    # a board has no use for tracing; elsewhere LIBDQLITE_TRACE turns it on
    target_sources(isere_raft PRIVATE "${ISERE_DQLITE_DIR}/src/tracing.c")
  endif()

  add_library(isere_littlefs STATIC "${ISERE_LITTLEFS_DIR}/lfs.c" "${ISERE_LITTLEFS_DIR}/lfs_util.c")
  target_include_directories(isere_littlefs PUBLIC "${ISERE_LITTLEFS_DIR}")
  target_compile_definitions(isere_littlefs PRIVATE LFS_NO_DEBUG)
endfunction()
