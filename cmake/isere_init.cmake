# isère's settings, read before the app's project(): the board decides the toolchain,
# which CMake fixes at project(). Included by isere_import.cmake; apps don't include it.
#
#   ISERE_BOARD                        linux (default), frdm-k64f, pico2
#   ISERE_JS_ENGINE                    quickjs or jerryscript (default: the board's first)
#   ISERE_NODES_KEY                    needed with "nodes" in isere.json, which turns on
#                                      ISERE_WITH_RAFT and ISERE_WITH_STORAGE
#   ISERE_WITH_RAFT
#   ISERE_WITH_STORAGE, ISERE_STORAGE_KB
#   ISERE_HANDLER_TIMEOUT_MS, ISERE_WATCHDOG_MS
#   ISERE_BUILD_ID, ISERE_NTP_SERVER
#
# Afterwards: project(), then isere_init(), then isere_add_app() (cmake/isere.cmake).

cmake_minimum_required(VERSION 3.19)
include_guard(GLOBAL)

get_filename_component(_isere_dir "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(ISERE_DIR "${_isere_dir}" CACHE INTERNAL "isère's source directory")

# optimised with debug info unless asked otherwise; this applies to the engines and mbedTLS too
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

set(ISERE_BOARD linux CACHE STRING "Board to build for")
if(ISERE_BOARD STREQUAL "")
  set(ISERE_BOARD linux CACHE STRING "Board to build for" FORCE)
endif()
if(NOT EXISTS "${ISERE_DIR}/portable/${ISERE_BOARD}/platform_features.cmake")
  file(GLOB _boards RELATIVE "${ISERE_DIR}/portable" "${ISERE_DIR}/portable/*/platform_features.cmake")
  string(REPLACE "/platform_features.cmake" "" _boards "${_boards}")
  message(FATAL_ERROR "unknown board '${ISERE_BOARD}'; isère has: ${_boards}")
endif()
# the toolchain is cached with the build directory, so a board can't change in one
if(DEFINED ISERE_CONFIGURED_BOARD AND NOT ISERE_CONFIGURED_BOARD STREQUAL ISERE_BOARD)
  message(FATAL_ERROR "this build directory is for ${ISERE_CONFIGURED_BOARD}; use a new one for ${ISERE_BOARD}")
endif()
set(ISERE_CONFIGURED_BOARD "${ISERE_BOARD}" CACHE INTERNAL "")

if(ISERE_BOARD MATCHES "^(frdm-k64f|pico2)$")
  set(ISERE_NTP_SERVER "pool.ntp.org" CACHE STRING "SNTP server hostname or IPv4 address")
  if(ISERE_NTP_SERVER STREQUAL "")  # as scripts pass it, and the default before
    set(ISERE_NTP_SERVER "pool.ntp.org" CACHE STRING "SNTP server hostname or IPv4 address" FORCE)
  endif()
  if(NOT ISERE_NTP_SERVER MATCHES "^[A-Za-z0-9][A-Za-z0-9.-]*$")
    message(FATAL_ERROR "ISERE_NTP_SERVER must be a hostname or IPv4 address")
  endif()
endif()

option(ISERE_WITH_RAFT "dqlite's Raft core, for consensus between nodes (in development)" OFF)
option(ISERE_WITH_STORAGE "Persistent storage for isère itself (include/storage.h; in development)" OFF)
# empty: computed per app from the app's and isère's git commits (isere_add_app)
set(ISERE_BUILD_ID "" CACHE STRING "Build identifier served at /__version")

# the board's toolchain and sizes, before project()
include("${ISERE_DIR}/portable/${ISERE_BOARD}/platform_features.cmake")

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
  message(FATAL_ERROR "portable/${ISERE_BOARD}/platform_features.cmake must set ISERE_JS_ENGINES (PORTING.md)")
endif()
list(GET ISERE_JS_ENGINES 0 _default_engine)
set(ISERE_JS_ENGINE "${_default_engine}" CACHE STRING "JavaScript engine: quickjs or jerryscript")
if(NOT ISERE_JS_ENGINE IN_LIST ISERE_JS_ENGINES)
  string(REPLACE ";" " or " _engines "${ISERE_JS_ENGINES}")
  message(FATAL_ERROR "ISERE_JS_ENGINE must be ${_engines} on ${ISERE_BOARD}, not '${ISERE_JS_ENGINE}'")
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
