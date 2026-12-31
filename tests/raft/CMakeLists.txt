# dqlite's own tests for the Raft core isère uses, built from vendored sources without libuv
# or SQLite: every core test of its Makefile.am except test_compress.c and
# test_encoding_limits.c, which test files isère leaves out. Run by tools/raft.sh.
cmake_minimum_required(VERSION 3.19)
project(isere_raft_tests C)

get_filename_component(ISERE_DIR "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
include("${ISERE_DIR}/cmake/raft.cmake")

set(D "${ISERE_DQLITE_DIR}")

# not isere_raft: the tests need assertions on, and dqlite's simulated cluster (fixture.c)
add_library(raft_test_support STATIC
  ${ISERE_RAFT_SOURCES}
  ${D}/src/raft/fixture.c
  ${D}/src/tracing.c
  ${D}/test/lib/munit.c
  ${D}/test/raft/lib/cluster.c
  ${D}/test/raft/lib/fault.c
  ${D}/test/raft/lib/fsm.c
  ${D}/test/raft/lib/heap.c)
target_include_directories(raft_test_support PUBLIC ${ISERE_RAFT_INCLUDE_DIRS})
target_compile_definitions(raft_test_support PUBLIC _GNU_SOURCE)
# vla-bound: munit declares a zero-length array for tests without parameters
target_compile_options(raft_test_support PUBLIC -std=gnu11 -g -O1 -w -UNDEBUG
  -fsanitize=address,undefined -fno-sanitize=vla-bound -fno-sanitize-recover=undefined)
target_link_options(raft_test_support PUBLIC -fsanitize=address,undefined)
# the simulator counts messages by type in arrays one short (N_MESSAGE_TYPES is 6, and
# RAFT_IO_TIMEOUT_NOW is type 6), so the count spills into the next field of its struct
set_source_files_properties(${D}/src/raft/fixture.c PROPERTIES COMPILE_OPTIONS "-fno-sanitize=bounds")
if(APPLE)
  target_sources(raft_test_support PRIVATE macos.c)
  target_compile_options(raft_test_support PUBLIC -include ${CMAKE_CURRENT_LIST_DIR}/macos.h)
endif()

function(raft_test name dir)
  list(TRANSFORM ARGN PREPEND "${D}/test/raft/${dir}/test_" OUTPUT_VARIABLE sources)
  list(TRANSFORM sources APPEND ".c")
  add_executable(${name} "${D}/test/raft/${dir}/main_core.c" ${sources})
  target_link_libraries(${name} PRIVATE raft_test_support)
endfunction()

raft_test(raft-unit unit byte configuration err flags log queue)
raft_test(raft-integration integration apply assign barrier bootstrap digest election
  fixture heap init membership recover replication snapshot start strerror tick transfer
  voter_contacts)
raft_test(raft-fuzzy fuzzy election liveness membership replication)

# isère's store for Raft's state, on storage that loses power (test_store.c): the worst that
# include/storage.h allows, and littlefs on simulated devices
include("${ISERE_DIR}/cmake/storage.cmake")
isere_add_littlefs()
# it reports each write that a power cut stops
target_compile_definitions(isere_littlefs PRIVATE LFS_NO_WARN LFS_NO_ERROR)

function(store_test name)
  add_executable(${name} test_store.c ${ISERE_DIR}/src/raft/store.c ${ARGN})
  target_include_directories(${name} PRIVATE ${ISERE_DIR}/src/raft ${ISERE_DIR}/include)
  target_compile_options(${name} PRIVATE -Wall -Wno-unused-parameter)
  target_link_libraries(${name} PRIVATE raft_test_support)
endfunction()

store_test(raft-store)

set(DEVICE ${ISERE_DIR}/tests/storage/device_sim)
foreach(cache 256 512)
  store_test(raft-store-device-${cache} ${DEVICE}.c ${ISERE_DIR}/src/littlefs.c)
  target_compile_definitions(raft-store-device-${cache} PRIVATE
    DEVICE_SIM ISERE_STORAGE_CACHE_SIZE=${cache} ISERE_STORAGE_SIZE=sim_size)
  target_compile_options(raft-store-device-${cache} PRIVATE "SHELL:-include ${DEVICE}.h")
  target_link_libraries(raft-store-device-${cache} PRIVATE isere_littlefs)
endforeach()

# starting together, and taking part again without what was stored (test_join.c)
add_executable(raft-join test_join.c ${ISERE_DIR}/src/raft/join.c)
target_include_directories(raft-join PRIVATE ${ISERE_DIR}/src/raft)
target_compile_options(raft-join PRIVATE -Wall -Wno-unused-parameter)
target_link_libraries(raft-join PRIVATE raft_test_support)
