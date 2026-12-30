# "nodes" in isere.json: the devices that share the app's crons, so that each run happens on
# one of them, and on another when that one is down (include/cron_nodes.h).
#
#   { "triggers": { "crons": [...] }, "nodes": ["192.0.2.11", "192.0.2.12", "192.0.2.13"] }
#
# Each is the IPv4 address of a device, with :<port> where the nodes shouldn't use 7171.

include_guard(GLOBAL)

set(ISERE_NODES_DEFAULT_PORT 7171)

# The nodes in isere.json as "<ip>:<port>,...", in <out>; empty without any. What is wrong with
# them goes to <error>.
function(isere_read_nodes manifest out error)
  set(${out} "" PARENT_SCOPE)
  set(${error} "" PARENT_SCOPE)
  if(NOT EXISTS "${manifest}")
    return()
  endif()
  file(READ "${manifest}" json)
  string(JSON type ERROR_VARIABLE missing TYPE "${json}" nodes)
  if(missing)
    return()   # also if it isn't JSON: tools/bundle_app.cmake says so
  endif()
  set(n 0)
  if(type STREQUAL "ARRAY")
    string(JSON n LENGTH "${json}" nodes)
  endif()
  if(n LESS 2 OR n GREATER 7)
    set(${error} "\"nodes\" must be an array of 2 to 7 IPv4 addresses, best an odd number" PARENT_SCOPE)
    return()
  endif()
  string(JSON crons ERROR_VARIABLE missing LENGTH "${json}" triggers crons)
  if(missing OR crons EQUAL 0)
    set(${error} "\"nodes\" lists the devices that share the app's crons, and it has none (\"triggers\": { \"crons\": [...] })" PARENT_SCOPE)
    return()
  endif()

  set(nodes)
  math(EXPR last "${n} - 1")
  set(byte "(25[0-5]|2[0-4][0-9]|1[0-9][0-9]|[1-9]?[0-9])")
  foreach(i RANGE ${last})
    string(JSON node GET "${json}" nodes ${i})
    set(address "${node}")
    if(NOT address MATCHES ":")
      string(APPEND address ":${ISERE_NODES_DEFAULT_PORT}")
    endif()
    string(REGEX REPLACE "^.*:" "" port "${address}")
    if(NOT address MATCHES "^${byte}[.]${byte}[.]${byte}[.]${byte}:[1-9][0-9]*$" OR port GREATER 65535)
      set(${error} "\"${node}\" in \"nodes\" is not an IPv4 address (192.0.2.11, or 192.0.2.11:7171)" PARENT_SCOPE)
      return()
    endif()
    if(address IN_LIST nodes)
      set(${error} "\"${node}\" is in \"nodes\" twice" PARENT_SCOPE)
      return()
    endif()
    list(APPEND nodes "${address}")
  endforeach()
  list(JOIN nodes "," nodes)
  set(${out} "${nodes}" PARENT_SCOPE)
endfunction()

# what is wrong with the key the nodes share, in <error>
function(isere_check_nodes_key key error)
  set(${error} "" PARENT_SCOPE)
  set(how "Make one with\n  openssl rand -hex 32\nand give it to every build of this app as -DISERE_NODES_KEY=<key> or in the environment. Keep it out of the repository.")
  if(key STREQUAL "")
    set(${error} "the devices in isere.json's \"nodes\" need a key they share, by which they know each other. ${how}" PARENT_SCOPE)
  elseif(NOT key MATCHES "^[A-Za-z0-9+/=_.-]+$")
    set(${error} "ISERE_NODES_KEY may only use letters, digits and + / = _ . -. ${how}" PARENT_SCOPE)
  else()
    string(LENGTH "${key}" len)
    if(len LESS 16)
      set(${error} "ISERE_NODES_KEY is too short, it needs at least 16 characters. ${how}" PARENT_SCOPE)
    endif()
  endif()
endfunction()
