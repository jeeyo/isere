# The times a build can set, in ms: ISERE_HANDLER_TIMEOUT_MS and ISERE_WATCHDOG_MS, each empty
# for its default. A board whose watchdog can't count long sets ISERE_BOARD_WATCHDOG_MAX_MS.

# What is wrong with them, in <out>; empty if nothing is
function(isere_check_times out)
  set(${out} "" PARENT_SCOPE)
  set(max 600000)
  set(number "^(0|[1-9][0-9]?[0-9]?[0-9]?[0-9]?[0-9]?)$")
  set(ms "${ISERE_HANDLER_TIMEOUT_MS}")
  if(NOT ms STREQUAL "" AND (NOT ms MATCHES "${number}" OR ms LESS 1 OR ms GREATER max))
    set(${out} "ISERE_HANDLER_TIMEOUT_MS must be from 1 to ${max}, not '${ms}'" PARENT_SCOPE)
    return()
  endif()
  if(ISERE_BOARD_WATCHDOG_MAX_MS)
    set(max ${ISERE_BOARD_WATCHDOG_MAX_MS})
  endif()
  # isère goes up to a second without feeding it
  set(ms "${ISERE_WATCHDOG_MS}")
  if(NOT ms STREQUAL "" AND NOT ms STREQUAL "0"
     AND (NOT ms MATCHES "${number}" OR ms LESS 2000 OR ms GREATER max))
    set(${out} "ISERE_WATCHDOG_MS must be 0 (off) or from 2000 to ${max}, not '${ms}'" PARENT_SCOPE)
  endif()
endfunction()
