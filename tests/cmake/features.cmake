# cmake/features.cmake, with made-up features: cmake -P tests/cmake/features.cmake
cmake_minimum_required(VERSION 3.19)
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/features.cmake)

function(expect what text)
  if(NOT "${what}" STREQUAL "${text}")
    message(FATAL_ERROR "expected:\n${text}\ngot:\n${what}")
  endif()
endfunction()

# a needs b, b needs c; d stands alone; e needs c too
set(ISERE_FEATURES A B C D E)
foreach(id IN LISTS ISERE_FEATURES)
  set(ISERE_FEATURE_${id}_NAME "feature ${id}")
endforeach()
set(ISERE_FEATURE_A_NEEDS B)
set(ISERE_FEATURE_B_NEEDS C)
set(ISERE_FEATURE_E_NEEDS C)
set(ISERE_FEATURE_B_NOTICES "x (MIT)")
set(ISERE_FEATURE_C_NOTICES "x (MIT)" "y (BSD)")
set(ISERE_FEATURE_C_INTERNAL ON)
set(ISERE_FEATURE_C_DETAIL "64 KB")
set(TARGET_PLATFORM board)
set(ISERE_JS_ENGINES one two)
set(ISERE_JS_ENGINE one)

if(REFUSED)   # run below, in a process of its own
  set(ISERE_WITH_A ON)
  set(ISERE_BOARD_LACKS C)
  isere_resolve_features()
  return()
endif()

isere_resolve_features()
isere_build_summary("app 1" text)
expect("${text}" "isère: app 1 for board
     engine      one (its default)
     without     feature A (-DISERE_WITH_A=ON)
     without     feature B (-DISERE_WITH_B=ON)
     without     feature D (-DISERE_WITH_D=ON)
     without     feature E (-DISERE_WITH_E=ON)")

set(ISERE_WITH_A ON)
set(ISERE_WITH_E ON)
set(ISERE_BOARD_LACKS D)
set(ISERE_JS_ENGINE two)
set(CMAKE_BUILD_TYPE Debug)
set(ISERE_HANDLER_TIMEOUT_MS 1000)
set(ISERE_WATCHDOG_MS 0)
isere_resolve_features()
isere_build_summary("app 1" text)
expect("${text}" "isère: app 1 for board
     engine      two (chosen; its default is one)
     build type  Debug
     handlers    1000 ms at most
     watchdog    off
     with        feature A
     with        feature B (for feature A)
     with        feature C, 64 KB (for feature E)
     with        feature E
     notices     the features above add: x (MIT), y (BSD)")

execute_process(COMMAND ${CMAKE_COMMAND} -DREFUSED=1 -P ${CMAKE_CURRENT_LIST_FILE}
  RESULT_VARIABLE rc ERROR_VARIABLE err)
if(rc EQUAL 0 OR NOT err MATCHES "board can't have feature C, which feature B[ \n]+needs")
  message(FATAL_ERROR "the board's lack of C went unnoticed (${rc}): ${err}")
endif()
message(STATUS "features: ok")
