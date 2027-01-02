# isère's settings, read before the app's project(): the board decides the toolchain,
# which CMake fixes at project(). Included by isere_import.cmake; apps don't include it.
#
#   ISERE_BOARD (or TARGET_PLATFORM)   linux (default), frdm-k64f, pico2
#   ISERE_JS_ENGINE                    quickjs or jerryscript (default: the board's first)
#   ISERE_NODES_KEY                    needed with "nodes" in isere.json, which turns on
#                                      ISERE_WITH_RAFT and ISERE_WITH_STORAGE
#   ISERE_WITH_RAFT
#   ISERE_WITH_STORAGE, ISERE_STORAGE_KB
#   ISERE_HANDLER_TIMEOUT_MS, ISERE_WATCHDOG_MS
#   ISERE_WITH_OTEL, ISERE_OTEL_HOST, ISERE_OTEL_PORT, DEBUG, ISERE_BUILD_ID, ISERE_NTP_SERVER
#
# Afterwards: project(), then isere_init(), then isere_add_app() (cmake/isere.cmake).

cmake_minimum_required(VERSION 3.19)
include_guard(GLOBAL)

get_filename_component(_isere_dir "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(ISERE_DIR "${_isere_dir}" CACHE INTERNAL "isère's source directory")

# these options carry the ISERE_ prefix now. An old name set to something other than its
# old default would be ignored silently, so stop; a default left in an old build
# directory's cache is just dropped.
set(_isere_old_defaults "WITH_OTEL=OFF" "OTEL_HOST=127.0.0.1" "OTEL_PORT=4318")
foreach(_old_default IN LISTS _isere_old_defaults)
  string(REPLACE "=" ";" _pair "${_old_default}")
  list(GET _pair 0 _old)
  list(GET _pair 1 _default)
  if(DEFINED ${_old})
    if(NOT "${${_old}}" STREQUAL "${_default}")
      message(FATAL_ERROR "${_old} was renamed to ISERE_${_old}; set that instead "
        "(in an existing build directory: cmake -U ${_old} -DISERE_${_old}=${${_old}})")
    endif()
    unset(${_old} CACHE)
    unset(${_old})
  endif()
endforeach()

# removed: it set environment variables at boot, whatever their names
if(DEFINED ISERE_BOARD_ENV)
  if(NOT "${ISERE_BOARD_ENV}" STREQUAL "")
    message(FATAL_ERROR "ISERE_BOARD_ENV was removed. Use -DISERE_HANDLER_TIMEOUT_MS, -DISERE_WATCHDOG_MS "
      "or -DISERE_NTP_SERVER, and isere.json's env for the app's own settings "
      "(in an existing build directory, add -U ISERE_BOARD_ENV)")
  endif()
  unset(ISERE_BOARD_ENV CACHE)
  unset(ISERE_BOARD_ENV)
endif()

# optimised with debug info unless asked otherwise; this applies to the engines and mbedTLS too
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

# the board: ISERE_BOARD, or TARGET_PLATFORM as isère's own scripts pass it
set(ISERE_BOARD "" CACHE STRING "Board to build for (alias of TARGET_PLATFORM)")
if(ISERE_BOARD AND DEFINED TARGET_PLATFORM AND NOT TARGET_PLATFORM STREQUAL ISERE_BOARD)
  message(FATAL_ERROR "ISERE_BOARD=${ISERE_BOARD} and TARGET_PLATFORM=${TARGET_PLATFORM} disagree; set one of them")
endif()
if(ISERE_BOARD)
  set(TARGET_PLATFORM "${ISERE_BOARD}" CACHE STRING "Platform to compile isère for")
endif()
set(TARGET_PLATFORM linux CACHE STRING "Platform to compile isère for")
if(NOT EXISTS "${ISERE_DIR}/portable/${TARGET_PLATFORM}/platform_features.cmake")
  file(GLOB _boards RELATIVE "${ISERE_DIR}/portable" "${ISERE_DIR}/portable/*/platform_features.cmake")
  string(REPLACE "/platform_features.cmake" "" _boards "${_boards}")
  message(FATAL_ERROR "unknown board '${TARGET_PLATFORM}'; isère has: ${_boards}")
endif()
# the toolchain is cached with the build directory, so a board can't change in one
if(DEFINED ISERE_CONFIGURED_BOARD AND NOT ISERE_CONFIGURED_BOARD STREQUAL TARGET_PLATFORM)
  message(FATAL_ERROR "this build directory is for ${ISERE_CONFIGURED_BOARD}; use a new one for ${TARGET_PLATFORM}")
endif()
set(ISERE_CONFIGURED_BOARD "${TARGET_PLATFORM}" CACHE INTERNAL "")

if(TARGET_PLATFORM MATCHES "^(frdm-k64f|pico2)$")
  set(ISERE_NTP_SERVER "pool.ntp.org" CACHE STRING "SNTP server hostname or IPv4 address")
  if(ISERE_NTP_SERVER STREQUAL "")  # as scripts pass it, and the default before
    set(ISERE_NTP_SERVER "pool.ntp.org" CACHE STRING "SNTP server hostname or IPv4 address" FORCE)
  endif()
  if(NOT ISERE_NTP_SERVER MATCHES "^[A-Za-z0-9][A-Za-z0-9.-]*$")
    message(FATAL_ERROR "ISERE_NTP_SERVER must be a hostname or IPv4 address")
  endif()
endif()

option(DEBUG "Debug mode" OFF)
option(ISERE_WITH_OTEL "OpenTelemetry exporter" OFF)
if(ISERE_WITH_OTEL AND NOT TARGET_PLATFORM STREQUAL "linux")
  message(FATAL_ERROR "ISERE_WITH_OTEL is supported on Linux")
endif()
set(ISERE_OTEL_HOST "127.0.0.1" CACHE STRING "OpenTelemetry Collector OTLP/HTTP host")
set(ISERE_OTEL_PORT 4318 CACHE STRING "OpenTelemetry Collector OTLP/HTTP port")
option(ISERE_WITH_RAFT "dqlite's Raft core, for consensus between nodes (in development)" OFF)
option(ISERE_WITH_STORAGE "Persistent storage for isère itself (include/storage.h; in development)" OFF)
option(ISERE_RAFT_TEST "Run a Raft node with test routes at /__raft (tests/raft/cluster.test.mjs)" OFF)
if(ISERE_RAFT_TEST AND NOT ISERE_WITH_RAFT)
  message(FATAL_ERROR "ISERE_RAFT_TEST needs ISERE_WITH_RAFT")
endif()
# empty: computed per app from the app's and isère's git commits (isere_add_app)
set(ISERE_BUILD_ID "" CACHE STRING "Build identifier served at /__version")

# the board's toolchain and sizes, before project()
include("${ISERE_DIR}/portable/${TARGET_PLATFORM}/platform_features.cmake")

# times, in ms. Empty: isère's defaults (src/engine.c, src/watchdog.c) or the board's
# (isere_config.h). On Linux the environment variables of the same names win.
include("${ISERE_DIR}/cmake/times.cmake")
set(ISERE_HANDLER_TIMEOUT_MS "" CACHE STRING "How long a handler may take, in ms (empty: 5000)")
set(ISERE_WATCHDOG_MS "" CACHE STRING "How long before the watchdog resets, in ms, 0 for never (empty: the board's default)")
isere_check_times(_error)
if(_error)
  message(FATAL_ERROR "${_error}")
endif()

# the engine: one the board can run (ISERE_JS_ENGINES, set above), by default its first
if(NOT ISERE_JS_ENGINES)
  message(FATAL_ERROR "portable/${TARGET_PLATFORM}/platform_features.cmake must set ISERE_JS_ENGINES (PORTING.md)")
endif()
# its old name still works. It isn't kept, so if it is there it was just given, and wins.
if(DEFINED JS_RUNTIME)
  message(NOTICE "JS_RUNTIME is now ISERE_JS_ENGINE, and will go in a later version; using ${JS_RUNTIME}")
  set(ISERE_JS_ENGINE "${JS_RUNTIME}" CACHE STRING "JavaScript engine: quickjs or jerryscript" FORCE)
  unset(JS_RUNTIME CACHE)
  unset(JS_RUNTIME)
endif()
list(GET ISERE_JS_ENGINES 0 _default_engine)
set(ISERE_JS_ENGINE "${_default_engine}" CACHE STRING "JavaScript engine: quickjs or jerryscript")
if(NOT ISERE_JS_ENGINE IN_LIST ISERE_JS_ENGINES)
  string(REPLACE ";" " or " _engines "${ISERE_JS_ENGINES}")
  message(FATAL_ERROR "ISERE_JS_ENGINE must be ${_engines} on ${TARGET_PLATFORM}, not '${ISERE_JS_ENGINE}'")
endif()

# the devices that share the app's crons, by "nodes" in its isere.json. isere_add_app() makes
# sure that this is the file it gets.
include("${ISERE_DIR}/cmake/nodes.cmake")
set(ISERE_WITH_NODES OFF)
set(ISERE_NODES_KEY "" CACHE STRING "The key the devices in isere.json's nodes share")
if(NOT ISERE_MANIFEST)
  set(ISERE_MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/isere.json")
endif()
isere_read_nodes("${ISERE_MANIFEST}" ISERE_NODES _error)
if(_error)
  message(FATAL_ERROR "${ISERE_MANIFEST}: ${_error}")
endif()
if(ISERE_NODES)
  if(ISERE_NODES_KEY STREQUAL "" AND DEFINED ENV{ISERE_NODES_KEY})
    set(ISERE_NODES_KEY "$ENV{ISERE_NODES_KEY}")
  endif()
  isere_check_nodes_key("${ISERE_NODES_KEY}" _error)
  if(_error)
    message(FATAL_ERROR "${ISERE_MANIFEST}: ${_error}")
  endif()
  set(ISERE_WITH_NODES ON)
endif()

# what the chosen features need, and what the board can't have
include("${ISERE_DIR}/cmake/features.cmake")
isere_resolve_features()

# unless the board has set its own default
set(ISERE_STORAGE_KB 64 CACHE STRING "What a board sets aside for it, at least 20 KB")
if(ISERE_WITH_STORAGE AND (NOT ISERE_STORAGE_KB MATCHES "^[0-9]+$" OR ISERE_STORAGE_KB LESS 20))
  message(FATAL_ERROR "ISERE_STORAGE_KB must be a number of at least 20, not '${ISERE_STORAGE_KB}'")
endif()

include("${ISERE_DIR}/cmake/isere.cmake")
