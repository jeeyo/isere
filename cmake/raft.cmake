# Consensus between isère nodes (ISERE_WITH_RAFT): isere_raft, a static library of dqlite's
# Raft core (3rdparty/dqlite), without its libuv I/O, SQLite or anything else of dqlite's; used
# through struct raft_io. Its state goes into include/storage.h, which the feature turns on.
#
# It is compiled from the submodule as it is. tests/raft builds dqlite's own Raft tests from the
# same source list.

include_guard(GLOBAL)

set(ISERE_DQLITE_DIR "${ISERE_DIR}/3rdparty/dqlite")

if(NOT EXISTS "${ISERE_DQLITE_DIR}/src/raft.h")
  message(FATAL_ERROR "ISERE_WITH_RAFT needs one more submodule, in a checkout of isère:\n"
    "  git -C ${ISERE_DIR} submodule update --init 3rdparty/dqlite")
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

function(isere_add_raft)
  add_library(isere_raft STATIC ${ISERE_RAFT_SOURCES})
  target_include_directories(isere_raft PUBLIC ${ISERE_RAFT_INCLUDE_DIRS})
  target_compile_definitions(isere_raft PRIVATE _GNU_SOURCE)
  target_compile_options(isere_raft PRIVATE -std=gnu11 -w)
  if(CMAKE_SYSTEM_NAME MATCHES "^(Generic|PICO)$")  # a board; PICO is the Pico SDK
    target_include_directories(isere_raft PRIVATE "${ISERE_DIR}/src/raft/compat/newlib")
    target_compile_options(isere_raft PRIVATE -include raft_board.h)
  else()
    # a board has no use for tracing; elsewhere LIBDQLITE_TRACE turns it on
    target_sources(isere_raft PRIVATE "${ISERE_DQLITE_DIR}/src/tracing.c")
  endif()
endfunction()
