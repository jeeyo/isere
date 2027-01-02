# Brings isère into an app project; include() it before project(). With isère from npm:
#
#   cmake_minimum_required(VERSION 3.19)
#   include(node_modules/@jeeyo/isere/cmake/isere_import.cmake)
#   project(my_app C CXX ASM)
#   isere_init()
#   isere_add_app(my_app APP_DIRS app)
#
# isère is found at, in order:
#   - ISERE_PATH, as a CMake variable (-DISERE_PATH=...) or an environment variable
#   - the isère this file is part of: the npm package, or a checkout (a submodule, say)
#   - for a copy of this file: an isere/ or lib/isere/ folder in the app, otherwise it is fetched
#     from GitHub at ISERE_FETCH_FROM_GIT_TAG (default main), with only the submodules the
#     chosen board needs
#
# Don't copy this file into an app that has isère: the copy goes stale.

if(DEFINED PROJECT_NAME)
  message(FATAL_ERROR "include isere_import.cmake before project(): it chooses the board's toolchain")
endif()

if(NOT ISERE_PATH AND DEFINED ENV{ISERE_PATH})
  set(ISERE_PATH "$ENV{ISERE_PATH}")
endif()

if(NOT ISERE_PATH)
  foreach(_isere_candidate
      "${CMAKE_CURRENT_LIST_DIR}/.."
      "${CMAKE_CURRENT_LIST_DIR}/isere"
      "${CMAKE_SOURCE_DIR}/isere"
      "${CMAKE_SOURCE_DIR}/lib/isere")
    if(EXISTS "${_isere_candidate}/cmake/isere_init.cmake")
      set(ISERE_PATH "${_isere_candidate}")
      break()
    endif()
  endforeach()
endif()

if(NOT ISERE_PATH)
  set(ISERE_FETCH_FROM_GIT_TAG main CACHE STRING "isère branch or tag to fetch when ISERE_PATH is not set")
  # only what the board needs: a recursive clone would pull every library's own submodules
  set(_isere_submodules 3rdparty/FreeRTOS 3rdparty/quickjs 3rdparty/jerryscript 3rdparty/mbedtls)
  if(ISERE_BOARD MATCHES "^(frdm-k64f|pico2)$" OR TARGET_PLATFORM MATCHES "^(frdm-k64f|pico2)$")
    list(APPEND _isere_submodules 3rdparty/lwip)
  endif()
  message(STATUS "Fetching isère ${ISERE_FETCH_FROM_GIT_TAG} from GitHub (set ISERE_PATH to use a local copy)")
  include(FetchContent)
  FetchContent_Populate(isere
    QUIET
    GIT_REPOSITORY https://github.com/jeeyo/isere.git
    GIT_TAG ${ISERE_FETCH_FROM_GIT_TAG}
    GIT_SHALLOW TRUE
    GIT_SUBMODULES ${_isere_submodules}
    SOURCE_DIR ${CMAKE_BINARY_DIR}/_deps/isere-src
    SUBBUILD_DIR ${CMAKE_BINARY_DIR}/_deps/isere-subbuild
    BINARY_DIR ${CMAKE_BINARY_DIR}/_deps/isere-build)
  set(ISERE_PATH "${CMAKE_BINARY_DIR}/_deps/isere-src")
  set(_ISERE_FETCHED_PATH "${ISERE_PATH}" CACHE INTERNAL "isère checkout managed by FetchContent")
endif()

get_filename_component(ISERE_PATH "${ISERE_PATH}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
if(NOT EXISTS "${ISERE_PATH}/cmake/isere_init.cmake")
  message(FATAL_ERROR "ISERE_PATH (${ISERE_PATH}) is not an isère checkout: it has no cmake/isere_init.cmake")
endif()
set(ISERE_PATH "${ISERE_PATH}" CACHE PATH "isère's source directory" FORCE)

# The manifest (including a custom ISERE_MANIFEST) selects features during
# isere_init.cmake. Bring in missing dependencies on both fresh and cached fetches.
if(ISERE_PATH STREQUAL _ISERE_FETCHED_PATH OR
    (ISERE_PATH STREQUAL "${CMAKE_BINARY_DIR}/_deps/isere-src" AND
     EXISTS "${CMAKE_BINARY_DIR}/_deps/isere-subbuild"))
  set(_isere_missing)
  set(_isere_manifest "${ISERE_MANIFEST}")
  if(NOT _isere_manifest)
    set(_isere_manifest "${CMAKE_CURRENT_SOURCE_DIR}/isere.json")
  endif()
  set(_isere_nodes)
  if(EXISTS "${ISERE_PATH}/cmake/nodes.cmake")
    include("${ISERE_PATH}/cmake/nodes.cmake")
    isere_read_nodes("${_isere_manifest}" _isere_nodes _isere_error)
  endif()
  if((ISERE_WITH_RAFT OR _isere_nodes) AND NOT EXISTS "${ISERE_PATH}/3rdparty/dqlite/src/raft.h")
    list(APPEND _isere_missing 3rdparty/dqlite)
  endif()
  if((ISERE_WITH_STORAGE OR ISERE_WITH_RAFT OR _isere_nodes) AND NOT EXISTS "${ISERE_PATH}/3rdparty/littlefs/lfs.h")
    list(APPEND _isere_missing 3rdparty/littlefs)
  endif()
  if(ISERE_WITH_OTEL)
    if(NOT EXISTS "${ISERE_PATH}/3rdparty/nanopb/pb.h")
      list(APPEND _isere_missing 3rdparty/nanopb)
    endif()
    if(NOT EXISTS "${ISERE_PATH}/3rdparty/opentelemetry-proto/opentelemetry/proto/metrics/v1/metrics.proto")
      list(APPEND _isere_missing 3rdparty/opentelemetry-proto)
    endif()
  endif()
  if(_isere_missing)
    find_package(Git REQUIRED)
    execute_process(COMMAND "${GIT_EXECUTABLE}" submodule update --init -- ${_isere_missing}
      WORKING_DIRECTORY "${ISERE_PATH}" COMMAND_ERROR_IS_FATAL ANY)
  endif()
endif()

include("${ISERE_PATH}/cmake/isere_init.cmake")
