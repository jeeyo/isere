# isère's optional features, and what each build is told it has.
#
# A feature is on when ISERE_WITH_<ID> is. Each has these, below:
#
#   ISERE_FEATURE_<ID>_NAME      what the summary calls it
#   ISERE_FEATURE_<ID>_NEEDS     the features it can't do without, which it turns on
#   ISERE_FEATURE_<ID>_NOTICES   whose licence notices a firmware with it must carry
#   ISERE_FEATURE_<ID>_DETAIL    more for the summary; a board or isere.cmake may set it
#   ISERE_FEATURE_<ID>_UNAVAILABLE   this copy of isère, the npm package, can't build it
#   ISERE_FEATURE_<ID>_INTERNAL  only other features use it, so it isn't suggested
#
# A board that can't have one lists it in ISERE_BOARD_LACKS (platform_features.cmake).

include_guard(GLOBAL)

set(ISERE_FEATURES OTEL NODES RAFT STORAGE)

set(ISERE_FEATURE_OTEL_NAME "OpenTelemetry metrics")
set(ISERE_FEATURE_OTEL_NOTICES "nanopb (Zlib)" "opentelemetry-proto (Apache-2.0)"
  "librdkafka (BSD-2-Clause)")
# isère's npm package leaves out what only this needs, so there it isn't suggested
if(NOT IS_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}/../3rdparty/nanopb")
  set(ISERE_FEATURE_OTEL_UNAVAILABLE ON)
endif()

# turned on by "nodes" in isere.json (cmake/nodes.cmake)
set(ISERE_FEATURE_NODES_NAME "crons shared by several devices")
set(ISERE_FEATURE_NODES_INTERNAL ON)
set(ISERE_FEATURE_NODES_NEEDS RAFT)

set(ISERE_FEATURE_RAFT_NAME "Raft")
set(ISERE_FEATURE_RAFT_INTERNAL ON)
set(ISERE_FEATURE_RAFT_NEEDS STORAGE)
set(ISERE_FEATURE_RAFT_NOTICES "dqlite (LGPL-3.0 with a static-linking exception)")

set(ISERE_FEATURE_STORAGE_NAME "persistent storage")
set(ISERE_FEATURE_STORAGE_INTERNAL ON)

# Turns on what the chosen features need, and stops if the board can't have it. Sets
# ISERE_FEATURE_<ID>_FOR to the feature that asked. A macro: it sets the caller's variables.
macro(isere_resolve_features)
  set(_pending)
  foreach(_id IN LISTS ISERE_FEATURES)
    unset(ISERE_FEATURE_${_id}_FOR)
    if(ISERE_WITH_${_id})
      list(APPEND _pending ${_id})
    endif()
  endforeach()
  while(_pending)
    list(GET _pending 0 _id)
    list(REMOVE_AT _pending 0)
    if(_id IN_LIST ISERE_BOARD_LACKS)
      set(_why "")
      if(ISERE_FEATURE_${_id}_FOR)
        set(_by ${ISERE_FEATURE_${_id}_FOR})
        set(_why ", which ${ISERE_FEATURE_${_by}_NAME} needs")
      endif()
      message(FATAL_ERROR "${TARGET_PLATFORM} can't have ${ISERE_FEATURE_${_id}_NAME}${_why}")
    endif()
    if(ISERE_FEATURE_${_id}_UNAVAILABLE)
      message(FATAL_ERROR "isère's npm package can't build ${ISERE_FEATURE_${_id}_NAME}: "
        "use a checkout of isère, with -DISERE_PATH=<checkout>")
    endif()
    foreach(_need IN LISTS ISERE_FEATURE_${_id}_NEEDS)
      if(NOT ISERE_WITH_${_need})
        set(ISERE_WITH_${_need} ON)
        set(ISERE_FEATURE_${_need}_FOR ${_id})
        list(APPEND _pending ${_need})
      endif()
    endforeach()
  endwhile()
endmacro()

# What <app> gets, in <out>: the engine, the build type and each feature, with the reason for
# those the user didn't ask for, then the features that could be turned on
function(isere_build_summary app out)
  list(LENGTH ISERE_JS_ENGINES engines)
  list(GET ISERE_JS_ENGINES 0 default)
  if(engines EQUAL 1)
    set(why "the only one it runs")
  elseif(ISERE_JS_ENGINE STREQUAL default)
    set(why "its default")
  else()
    set(why "chosen; its default is ${default}")
  endif()
  set(text "isère: ${app} for ${TARGET_PLATFORM}")
  string(APPEND text "\n     engine      ${ISERE_JS_ENGINE} (${why})")
  if(CMAKE_BUILD_TYPE)
    string(APPEND text "\n     build type  ${CMAKE_BUILD_TYPE}")
  endif()
  if(NOT "${ISERE_HANDLER_TIMEOUT_MS}" STREQUAL "")
    string(APPEND text "\n     handlers    ${ISERE_HANDLER_TIMEOUT_MS} ms at most")
  endif()
  if("${ISERE_WATCHDOG_MS}" STREQUAL "0")
    string(APPEND text "\n     watchdog    off")
  elseif(NOT "${ISERE_WATCHDOG_MS}" STREQUAL "")
    string(APPEND text "\n     watchdog    after ${ISERE_WATCHDOG_MS} ms")
  endif()
  set(notices)
  set(more)
  foreach(id IN LISTS ISERE_FEATURES)
    if(ISERE_WITH_${id})
      string(APPEND text "\n     with        ${ISERE_FEATURE_${id}_NAME}")
      if(ISERE_FEATURE_${id}_DETAIL)
        string(APPEND text ", ${ISERE_FEATURE_${id}_DETAIL}")
      endif()
      if(ISERE_FEATURE_${id}_FOR)
        set(by ${ISERE_FEATURE_${id}_FOR})
        string(APPEND text " (for ${ISERE_FEATURE_${by}_NAME})")
      endif()
      list(APPEND notices ${ISERE_FEATURE_${id}_NOTICES})
    elseif(NOT id IN_LIST ISERE_BOARD_LACKS AND NOT ISERE_FEATURE_${id}_UNAVAILABLE
           AND NOT ISERE_FEATURE_${id}_INTERNAL)
      string(APPEND more "\n     without     ${ISERE_FEATURE_${id}_NAME} (-DISERE_WITH_${id}=ON)")
    endif()
  endforeach()
  string(APPEND text "${more}")
  if(notices)
    list(REMOVE_DUPLICATES notices)
    list(JOIN notices ", " notices)
    string(APPEND text "\n     notices     the features above add: ${notices}")
  endif()
  set(${out} "${text}" PARENT_SCOPE)
endfunction()
