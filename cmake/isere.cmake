# isère as a library for apps. After project():
#
#   isere_init()                                   builds isère's core once
#   isere_add_app(<target> APP_DIRS <dir>... [MANIFEST <isere.json>] [CA_FILE <pem>] [BUILD_ID <id>])
#
# <target> is an ordinary executable afterwards. Call both in the top-level CMakeLists.txt.
# Targets isère creates: isere_core, isere_quickjs, isere_jerry_internal, isere_mbedtls,
# jerry-core, jerry-ext, amalgam, otelproto, isere_littlefs, isere_raft.
# A board may add its own.

include_guard(GLOBAL)

macro(isere_init)
  if(TARGET isere_core)
    message(FATAL_ERROR "isere_init() was already called")
  endif()
  if(NOT DEFINED PROJECT_NAME)
    message(FATAL_ERROR "call isere_init() after project()")
  endif()
  get_property(_isere_languages GLOBAL PROPERTY ENABLED_LANGUAGES)
  foreach(_isere_lang C ASM)
    if(NOT _isere_lang IN_LIST _isere_languages)
      enable_language(${_isere_lang})
    endif()
  endforeach()
  if(COMMAND isere_platform_init)
    isere_platform_init()
  endif()
  _isere_build_core()
endmacro()

function(_isere_git_describe dir out)
  set(id "unknown")
  find_package(Git QUIET)
  if(GIT_FOUND)
    execute_process(COMMAND ${GIT_EXECUTABLE} rev-parse --short HEAD
      WORKING_DIRECTORY "${dir}" OUTPUT_VARIABLE sha OUTPUT_STRIP_TRAILING_WHITESPACE
      RESULT_VARIABLE rc ERROR_QUIET)
    if(rc EQUAL 0 AND sha)
      set(id "${sha}")
      execute_process(COMMAND ${GIT_EXECUTABLE} status --porcelain --untracked-files=no
        WORKING_DIRECTORY "${dir}" OUTPUT_VARIABLE dirty ERROR_QUIET)
      if(dirty)
        string(APPEND id "-dirty")
      endif()
    endif()
  endif()
  set(${out} "${id}" PARENT_SCOPE)
endfunction()

# isère's own identity: its commit in a git checkout, its version in the npm package, where
# git would answer for the app's repository
function(_isere_identity out)
  if(NOT EXISTS "${ISERE_DIR}/.git" AND EXISTS "${ISERE_DIR}/package.json")
    file(READ "${ISERE_DIR}/package.json" package)
    string(JSON id GET "${package}" version)
  else()
    _isere_git_describe("${ISERE_DIR}" id)
    string(REGEX REPLACE "-dirty$" "" id "${id}")
  endif()
  set(${out} "${id}" PARENT_SCOPE)
endfunction()

# Fixes isère carries for a third-party library until upstream has them: applies
# patches/<name>/*.patch to its checkout at configure time. Applying is idempotent
# (a patch already in place is skipped), so reconfiguring and fresh checkouts both work.
function(_isere_apply_patches name dir)
  file(GLOB patches "${ISERE_DIR}/patches/${name}/*.patch")
  if(NOT patches)
    return()
  endif()
  find_package(Git REQUIRED)
  list(SORT patches)
  # Vendored sources without their own .git must not use the enclosing project's index.
  get_filename_component(parent "${dir}" DIRECTORY)
  set(git_apply "${CMAKE_COMMAND}" -E env "GIT_CEILING_DIRECTORIES=${parent}" "${GIT_EXECUTABLE}" apply)
  foreach(patch IN LISTS patches)
    execute_process(COMMAND ${git_apply} --reverse --check "${patch}"
      WORKING_DIRECTORY "${dir}" RESULT_VARIABLE applied OUTPUT_QUIET ERROR_QUIET)
    if(applied EQUAL 0)
      continue()
    endif()
    execute_process(COMMAND ${git_apply} "${patch}"
      WORKING_DIRECTORY "${dir}" RESULT_VARIABLE failed ERROR_VARIABLE err)
    if(failed)
      message(FATAL_ERROR "can't apply ${patch} to ${dir}:\n${err}"
        "Is the ${name} submodule at the commit isère pins? git -C ${ISERE_DIR} submodule update ${dir}")
    endif()
    get_filename_component(patch_name "${patch}" NAME)
    message(STATUS "isère: applied ${name}/${patch_name}")
  endforeach()
endfunction()

# everything but main.c and the app: built once, linked into every app
function(_isere_build_core)
  set(ROOT "${ISERE_DIR}")
  set(FREERTOS_DIR "${ISERE_DIR}/3rdparty/FreeRTOS")
  set(QUICKJS_DIR "${ISERE_DIR}/3rdparty/quickjs")
  set(JERRYSCRIPT_DIR "${ISERE_DIR}/3rdparty/jerryscript")
  set(MBEDTLS_DIR "${ISERE_DIR}/3rdparty/mbedtls")
  set(NANOPB_DIR "${ISERE_DIR}/3rdparty/nanopb")
  set(OTELPROTO_DIR "${ISERE_DIR}/3rdparty/opentelemetry-proto")

  if(NOT EXISTS "${FREERTOS_DIR}/tasks.c")
    message(FATAL_ERROR "isère's submodules are not checked out; run:\n"
      "  git -C ${ISERE_DIR} submodule update --init 3rdparty/FreeRTOS 3rdparty/quickjs 3rdparty/jerryscript 3rdparty/mbedtls")
  endif()

  if(NOT ISERE_BOARD_SUPPORT_DIR)
    set(ISERE_BOARD_SUPPORT_DIR "${ISERE_DIR}/portable/${TARGET_PLATFORM}/src")
  endif()

  set(ISERE_CORE_SOURCES
    ${ISERE_DIR}/src/outbound.c
    ${ISERE_DIR}/src/cron.c
    ${ISERE_DIR}/src/cron_match.c
    ${ISERE_DIR}/src/crypto.c
    ${ISERE_DIR}/src/engine.c
    ${ISERE_DIR}/src/fetch.c
    ${ISERE_DIR}/src/hooks.c
    ${ISERE_DIR}/src/http_parser.c
    ${ISERE_DIR}/src/httpd.c
    ${ISERE_DIR}/src/loop.c
    ${ISERE_DIR}/src/watchdog.c
    ${ISERE_DIR}/src/mem.c
    ${ISERE_DIR}/src/metrics.c
    ${ISERE_DIR}/src/pg.c
    ${ISERE_DIR}/src/pg_scram.c
    ${ISERE_DIR}/src/socket.c
    ${ISERE_DIR}/src/ws.c
    ${ISERE_DIR}/src/internals/uv_poll.c
    ${ISERE_BOARD_SUPPORT_DIR}/logger.c
    ${ISERE_BOARD_SUPPORT_DIR}/rtc.c
    ${ISERE_DIR}/portable/${TARGET_PLATFORM}/src/tcp.c
    ${ISERE_DIR}/portable/${TARGET_PLATFORM}/src/platform.c
    ${FREERTOS_DIR}/croutine.c
    ${FREERTOS_DIR}/event_groups.c
    ${FREERTOS_DIR}/list.c
    ${FREERTOS_DIR}/queue.c
    ${FREERTOS_DIR}/stream_buffer.c
    ${FREERTOS_DIR}/tasks.c
    ${FREERTOS_DIR}/timers.c
  )
  if(ISERE_JS_ENGINE STREQUAL quickjs)
    list(APPEND ISERE_CORE_SOURCES ${ISERE_DIR}/src/runtimes/quickjs/vm.c)
  else()
    list(APPEND ISERE_CORE_SOURCES
      ${ISERE_DIR}/src/runtimes/jerryscript/vm.c
      ${ISERE_DIR}/src/runtimes/jerryscript/jerry-port.c)
  endif()
  if(ISERE_WITH_OTEL)
    list(APPEND ISERE_CORE_SOURCES ${ISERE_DIR}/src/otel.c)
  endif()
  if(ISERE_WITH_STORAGE)
    include(${ISERE_DIR}/cmake/storage.cmake)
    isere_storage_sources(${TARGET_PLATFORM} storage_sources)
    list(APPEND ISERE_CORE_SOURCES ${storage_sources})
  endif()

  if(ISERE_WITH_NODES)
    list(APPEND ISERE_CORE_SOURCES ${ISERE_DIR}/src/cron_nodes.c)
  endif()
  if(ISERE_WITH_RAFT)
    list(APPEND ISERE_CORE_SOURCES ${ISERE_DIR}/src/raft/io.c ${ISERE_DIR}/src/raft/join.c ${ISERE_DIR}/src/raft/store.c)
    if(ISERE_RAFT_TEST)
      list(APPEND ISERE_CORE_SOURCES ${ISERE_DIR}/tests/raft/node.c)
    endif()
  endif()

  # the board's FreeRTOS port, heap, drivers: appended to ISERE_CORE_SOURCES
  include(${ISERE_DIR}/portable/${TARGET_PLATFORM}/platform_sources.cmake OPTIONAL)

  # OBJECT, so link-time overrides (vector tables, strong IRQ handlers, syscalls, FreeRTOS
  # hooks) reach the link as they would from the app's own sources
  add_library(isere_core OBJECT ${ISERE_CORE_SOURCES})

  set(libs)

  # mbedTLS: only the modules isere_mbedtls_config.h enables end up in the binary
  file(GLOB mbedtls_sources ${MBEDTLS_DIR}/library/*.c)
  add_library(isere_mbedtls STATIC ${mbedtls_sources})
  target_include_directories(isere_mbedtls PUBLIC ${MBEDTLS_DIR}/include ${ISERE_DIR}/include)
  target_compile_definitions(isere_mbedtls PUBLIC MBEDTLS_CONFIG_FILE="isere_mbedtls_config.h")
  # its assembly for Arm needs more registers than unoptimised code leaves
  target_compile_options(isere_mbedtls PRIVATE $<$<CONFIG:Debug>:-O1>)
  list(APPEND libs isere_mbedtls)

  set(object_libs)
  if(ISERE_JS_ENGINE STREQUAL quickjs)
    _isere_apply_patches(quickjs "${QUICKJS_DIR}")
    set(quickjs_sources
      ${QUICKJS_DIR}/quickjs.c
      ${QUICKJS_DIR}/dtoa.c
      ${QUICKJS_DIR}/libregexp.c
      ${QUICKJS_DIR}/libunicode.c)
    # its own target, so the board's flags (ISERE_QUICKJS_DEFINITIONS/OPTIONS) apply
    # wherever the app is defined
    add_library(isere_quickjs OBJECT ${quickjs_sources})
    target_include_directories(isere_quickjs PRIVATE ${QUICKJS_DIR})
    target_compile_definitions(isere_quickjs PRIVATE _GNU_SOURCE __STDC_FORMAT_MACROS=1 ISERE_PROMISE_CONTEXT ${ISERE_QUICKJS_DEFINITIONS})
    target_compile_options(isere_quickjs PRIVATE ${ISERE_QUICKJS_OPTIONS})
    list(APPEND object_libs isere_quickjs)
  else()
    # one context per engine instance, switched by the binding
    set(JERRY_EXTERNAL_CONTEXT ON CACHE BOOL "" FORCE)
    set(JERRY_PROMISE_CALLBACK ON CACHE BOOL "" FORCE)
    set(JERRY_ERROR_MESSAGES ON CACHE BOOL "" FORCE)
    set(JERRY_MEM_STATS ON CACHE BOOL "" FORCE)
    # lets the handler deadline stop a script that never yields
    set(JERRY_VM_HALT ON CACHE BOOL "" FORCE)
    set(JERRY_LINE_INFO ON CACHE BOOL "" FORCE)
    # deep recursion raises a RangeError instead of overflowing the httpd task's stack
    set(JERRY_STACK_LIMIT ${ISERE_JS_STACK_KB} CACHE STRING "" FORCE)

    # JerryScript's CMakeLists predates CMake 3.5, which CMake 4 no longer accepts by default
    if(CMAKE_VERSION VERSION_GREATER_EQUAL 4.0 AND NOT DEFINED CMAKE_POLICY_VERSION_MINIMUM)
      set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
    endif()
    if(NOT TARGET amalgam)
      add_custom_target(amalgam)
    endif()
    _isere_apply_patches(jerryscript "${JERRYSCRIPT_DIR}")
    # not under <build>/isere: that is isère's own Linux executable
    add_subdirectory(${JERRYSCRIPT_DIR}/jerry-core ${CMAKE_BINARY_DIR}/isere_deps/jerry-core)
    add_subdirectory(${JERRYSCRIPT_DIR}/jerry-ext ${CMAKE_BINARY_DIR}/isere_deps/jerry-ext)
    list(APPEND libs jerry-core jerry-ext)

    # src/runtimes/jerryscript/stack.c needs JerryScript's private headers
    add_library(isere_jerry_internal OBJECT ${ISERE_DIR}/src/runtimes/jerryscript/stack.c)
    target_link_libraries(isere_jerry_internal PRIVATE jerry-core)
    target_include_directories(isere_jerry_internal PRIVATE $<TARGET_PROPERTY:jerry-core,INCLUDE_DIRECTORIES>)
    list(APPEND object_libs isere_jerry_internal)

    target_include_directories(isere_core PUBLIC
      ${JERRYSCRIPT_DIR}/jerry-core/include
      ${JERRYSCRIPT_DIR}/jerry-ext/include)
  endif()

  if(ISERE_WITH_OTEL)
    target_compile_definitions(isere_core PUBLIC
      ISERE_WITH_OTEL
      ISERE_OTEL_HOST="${ISERE_OTEL_HOST}"
      ISERE_OTEL_PORT=${ISERE_OTEL_PORT})
    set(CMAKE_MODULE_PATH ${CMAKE_MODULE_PATH} ${NANOPB_DIR}/extra)
    find_package(Nanopb REQUIRED)
    set(PROTOC_OPTIONS --experimental_allow_proto3_optional)
    nanopb_generate_cpp(TARGET otelproto RELPATH ${OTELPROTO_DIR}
      ${OTELPROTO_DIR}/opentelemetry/proto/metrics/v1/metrics.proto
      ${OTELPROTO_DIR}/opentelemetry/proto/common/v1/common.proto
      ${OTELPROTO_DIR}/opentelemetry/proto/resource/v1/resource.proto)
    list(APPEND libs otelproto)
  endif()

  if(ISERE_WITH_NODES)
    target_compile_definitions(isere_core PUBLIC ISERE_WITH_NODES)
  endif()
  if(ISERE_WITH_RAFT)
    include(${ISERE_DIR}/cmake/raft.cmake)
    isere_add_raft()
    list(APPEND libs isere_raft)
    if(ISERE_RAFT_TEST)
      target_compile_definitions(isere_core PUBLIC ISERE_RAFT_TEST)
    endif()
  endif()

  if(ISERE_WITH_NODES AND ISERE_STORAGE_SECTOR_KB)
    math(EXPR cron_sectors "${ISERE_STORAGE_KB} / ${ISERE_STORAGE_SECTOR_KB}")
    if(cron_sectors LESS 16)
      message(FATAL_ERROR "Distributed cron needs at least 16 storage sectors for its log and snapshots")
    endif()
    math(EXPR cron_snapshot_entries "${cron_sectors} - 8")
    if(cron_snapshot_entries GREATER 32)
      set(cron_snapshot_entries 32)
    endif()
    math(EXPR cron_snapshot_trailing "${cron_snapshot_entries} / 4")
    target_compile_definitions(isere_core PRIVATE ISERE_CRON_SNAPSHOT_ENTRIES=${cron_snapshot_entries}
      ISERE_CRON_SNAPSHOT_TRAILING=${cron_snapshot_trailing})
    if(ISERE_CRON_STORAGE_CACHE_SIZE)
      set(ISERE_STORAGE_CACHE_SIZE ${ISERE_CRON_STORAGE_CACHE_SIZE})
    endif()
  endif()
  if(ISERE_WITH_STORAGE)
    math(EXPR storage_size "${ISERE_STORAGE_KB} * 1024")
    target_compile_definitions(isere_core PUBLIC ISERE_WITH_STORAGE ISERE_STORAGE_SIZE=${storage_size})
    if(ISERE_STORAGE_CACHE_SIZE)
      target_compile_definitions(isere_core PUBLIC ISERE_STORAGE_CACHE_SIZE=${ISERE_STORAGE_CACHE_SIZE})
    endif()
    if(TARGET isere_littlefs)
      list(APPEND libs isere_littlefs)
    endif()
  endif()

  target_compile_definitions(isere_core PUBLIC
    ISERE_ENGINE_NAME="${ISERE_JS_ENGINE}"
    ISERE_JS_STACK_SIZE=\(${ISERE_JS_STACK_KB}*1024\)
    __STDC_FORMAT_MACROS=1
    _GNU_SOURCE)
  foreach(time ISERE_HANDLER_TIMEOUT_MS ISERE_WATCHDOG_MS)
    if(NOT "${${time}}" STREQUAL "")
      target_compile_definitions(isere_core PRIVATE ${time}=${${time}})
    endif()
  endforeach()
  target_include_directories(isere_core PUBLIC
    ${ISERE_DIR}/include
    ${ISERE_DIR}/portable/include
    ${ISERE_DIR}/portable/${TARGET_PLATFORM}/include
    ${FREERTOS_DIR}/include
    ${QUICKJS_DIR})

  if(DEBUG)
    target_compile_options(isere_core PUBLIC -O0 -g)
    if(TARGET jerry-core)
      target_compile_options(jerry-core PRIVATE -O0 -g)
      target_compile_options(jerry-ext PRIVATE -O0 -g)
    endif()
  endif()

  target_link_libraries(isere_core PUBLIC ${libs})

  # the board's include directories, flags and libraries on the core, and its
  # isere_platform_target(<app>) for per-firmware steps (linker script, image outputs)
  include(${ISERE_DIR}/portable/${TARGET_PLATFORM}/platform_extras.cmake OPTIONAL)

  # objects of OBJECT libraries reach only the targets that link them directly
  set_property(GLOBAL PROPERTY ISERE_LINK_OBJECT_LIBS ${object_libs})
endfunction()

function(isere_add_app tgt)
  cmake_parse_arguments(ARG "" "BUILD_ID;MANIFEST;CA_FILE" "APP_DIRS" ${ARGN})
  if(NOT TARGET isere_core)
    message(FATAL_ERROR "isere_add_app(${tgt}): call isere_init() after project() first")
  endif()
  if(NOT ARG_APP_DIRS)
    message(FATAL_ERROR "isere_add_app(${tgt}): give at least one APP_DIRS directory")
  endif()

  set(app_dirs)
  set(app_depends ${ISERE_DIR}/src/prelude.js ${ISERE_DIR}/tools/bundle_app.cmake ${ISERE_DIR}/tools/cron.cmake)
  file(GLOB prelude_parts CONFIGURE_DEPENDS ${ISERE_DIR}/src/prelude/*.js)
  list(APPEND app_depends ${prelude_parts})
  file(GLOB libs CONFIGURE_DEPENDS ${ISERE_DIR}/lib/*.js)
  list(APPEND app_depends ${libs})
  foreach(dir IN LISTS ARG_APP_DIRS)
    get_filename_component(dir "${dir}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    if(NOT IS_DIRECTORY "${dir}")
      message(FATAL_ERROR "isere_add_app(${tgt}): ${dir} is not a directory")
    endif()
    list(APPEND app_dirs "${dir}")
    file(GLOB_RECURSE app_files CONFIGURE_DEPENDS LIST_DIRECTORIES false "${dir}/*")
    list(APPEND app_depends ${app_files})
  endforeach()

  # isere.json: the app's name, description, version and env; next to the CMakeLists.txt
  # that calls this, unless MANIFEST names another (it is optional)
  if(ARG_MANIFEST)
    get_filename_component(manifest "${ARG_MANIFEST}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    if(NOT EXISTS "${manifest}")
      message(FATAL_ERROR "isere_add_app(${tgt}): MANIFEST ${manifest} does not exist")
    endif()
  elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/isere.json")
    set(manifest "${CMAKE_CURRENT_SOURCE_DIR}/isere.json")
  else()
    set(manifest "")
  endif()
  if(manifest)
    list(APPEND app_depends "${manifest}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${manifest}")
  endif()

  # Raft and the storage are built for the nodes in isere.json, which was read before project()
  isere_read_nodes("${manifest}" nodes error)
  if(error)
    message(FATAL_ERROR "${manifest}: ${error}")
  endif()
  if(NOT nodes STREQUAL ISERE_NODES)
    message(FATAL_ERROR "isere_add_app(${tgt}): the \"nodes\" in ${manifest} are not those in ${ISERE_MANIFEST}, "
      "which isère was built for; before including isere_import.cmake, set(ISERE_MANIFEST ${manifest})")
  endif()

  # CA certificates for TLS, embedded in place of a file (ISERE_CA_FILE still wins on Linux)
  set(ca_file "")
  if(ARG_CA_FILE)
    get_filename_component(ca_file "${ARG_CA_FILE}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    if(NOT EXISTS "${ca_file}")
      message(FATAL_ERROR "isere_add_app(${tgt}): CA_FILE ${ca_file} does not exist")
    endif()
    list(APPEND app_depends "${ca_file}")
  endif()

  # the app: modules, static files, the manifest and the prelude, regenerated when any of them change
  set(gen "${CMAKE_CURRENT_BINARY_DIR}/isere_gen/${tgt}")
  string(REPLACE ";" "|" app_dirs_arg "${app_dirs}")
  add_custom_command(
    OUTPUT ${gen}/app_bundle.c
    COMMAND ${CMAKE_COMMAND} "-DAPP_DIRS=${app_dirs_arg}" "-DMANIFEST=${manifest}" "-DAPP_TARGET=${tgt}"
      "-DCA_FILE=${ca_file}" -DLIB_DIR=${ISERE_DIR}/lib -DPRELUDE=${ISERE_DIR}/src/prelude.js
      -DOUTPUT=${gen}/app_bundle.c -P ${ISERE_DIR}/tools/bundle_app.cmake
    DEPENDS ${app_depends}
    COMMENT "Bundling ${tgt}'s app from ${app_dirs}"
    VERBATIM
  )

  # the build ID: given, or the app's commit plus isère's (just isère's for isère's own build)
  if(ARG_BUILD_ID)
    set(ISERE_APP_BUILD_ID "${ARG_BUILD_ID}")
  elseif(ISERE_BUILD_ID)
    set(ISERE_APP_BUILD_ID "${ISERE_BUILD_ID}")
  else()
    _isere_identity(isere_sha)
    get_filename_component(app_root "${CMAKE_SOURCE_DIR}" REALPATH)
    get_filename_component(isere_root "${ISERE_DIR}" REALPATH)
    if(app_root STREQUAL isere_root)
      set(ISERE_APP_BUILD_ID "${isere_sha}")
    else()
      _isere_git_describe("${CMAKE_SOURCE_DIR}" app_sha)
      set(ISERE_APP_BUILD_ID "${app_sha}+isere.${isere_sha}")
    endif()
  endif()
  # configure_file rewrites it only when the ID changes, so a new ID recompiles one file
  configure_file(${ISERE_DIR}/cmake/build_info.c.in ${gen}/build_info.c @ONLY)

  add_executable(${tgt} ${ISERE_DIR}/src/main.c ${gen}/app_bundle.c ${gen}/build_info.c)
  if(ISERE_WITH_NODES)
    configure_file(${ISERE_DIR}/cmake/nodes.c.in ${gen}/nodes.c @ONLY)
    target_sources(${tgt} PRIVATE ${gen}/nodes.c)
  endif()
  target_link_libraries(${tgt} PRIVATE isere_core)
  get_property(object_libs GLOBAL PROPERTY ISERE_LINK_OBJECT_LIBS)
  foreach(lib IN LISTS object_libs)
    target_sources(${tgt} PRIVATE $<TARGET_OBJECTS:${lib}>)
  endforeach()

  if(COMMAND isere_platform_target)
    isere_platform_target(${tgt})
  endif()

  set(app "${tgt}")
  if(manifest)
    file(READ "${manifest}" json)
    foreach(key name version)
      string(JSON ${key} ERROR_VARIABLE missing GET "${json}" ${key})
      if(missing)
        set(${key} "")
      endif()
    endforeach()
    if(name)
      set(app "${name}")
    endif()
    string(STRIP "${app} ${version}" app)
  endif()
  set(ISERE_FEATURE_OTEL_DETAIL "sent to ${ISERE_OTEL_HOST}:${ISERE_OTEL_PORT}")
  if(TARGET isere_littlefs)
    set(ISERE_FEATURE_STORAGE_DETAIL "${ISERE_STORAGE_KB} KB set aside")
    set(ISERE_FEATURE_STORAGE_NOTICES "littlefs (BSD-3-Clause)")
  else()
    set(ISERE_FEATURE_STORAGE_DETAIL "in files")
  endif()
  if(ISERE_WITH_NODES)
    string(REPLACE "," ";" nodes "${ISERE_NODES}")
    list(LENGTH nodes n)
    math(EXPR spare "(${n} - 1) / 2")
    set(ISERE_FEATURE_NODES_DETAIL "${n} in isere.json of which ${spare} may be down")
  endif()
  isere_build_summary("${app}" summary)
  message(STATUS "${summary}")
  if(ISERE_WITH_NODES AND ISERE_STORAGE_SECTOR_KB)
    include("${ISERE_DIR}/tools/cron.cmake")
    isere_cron_storage_years("${manifest}" ${ISERE_STORAGE_KB} ${ISERE_STORAGE_SECTOR_KB} ${ISERE_STORAGE_ERASES} years)
    if(years LESS 5)
      math(EXPR years "${years} + 1")
      message(WARNING "A claim for each run is written to flash on every device, and with these crons "
        "${ISERE_STORAGE_KB} KB of it may wear out in less than ${years} years. Raise ISERE_STORAGE_KB, or run them less often.")
    endif()
  endif()
endfunction()
