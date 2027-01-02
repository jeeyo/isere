set(PICO2_DIR "${ISERE_DIR}/portable/pico2")
set(FREERTOS_PORT "${FREERTOS_DIR}/portable/GCC/ARM_CM33_NTZ/non_secure")
set(LWIP_DIR "${ISERE_DIR}/3rdparty/lwip")
if(NOT EXISTS "${LWIP_DIR}/src/Filelists.cmake")
  message(FATAL_ERROR "Pico 2 needs lwIP. Run git -C \"${ISERE_DIR}\" submodule update --init 3rdparty/lwip")
endif()

list(APPEND ISERE_CORE_SOURCES
  ${ISERE_DIR}/portable/common/lwip/tcp.c
  ${PICO2_DIR}/src/usb_descriptor.c
  ${FREERTOS_PORT}/port.c
  ${FREERTOS_PORT}/portasm.c
  ${FREERTOS_DIR}/portable/MemMang/heap_3.c
  ${LWIP_DIR}/contrib/ports/freertos/sys_arch.c
)
if(PICO2_UART_TELEMETRY)
  list(APPEND ISERE_CORE_SOURCES ${PICO2_DIR}/src/uart_records.c)
endif()
if(ISERE_WITH_NODES)
  string(REPLACE "," ";" _pico2_nodes "${ISERE_NODES}")
  list(LENGTH _pico2_nodes _pico2_node_count)
  # One socket in each direction per peer, plus room to replace an inbound
  # connection that is still open when the peer reconnects.
  math(EXPR _pico2_raft_sockets "2 * (${_pico2_node_count} - 1) + 1")
  set(LWIP_DEFINITIONS ISERE_PICO2_RAFT_SOCKETS=${_pico2_raft_sockets})
endif()
if(ISERE_JS_ENGINE STREQUAL quickjs)
  # Fetching and parsing JWKS needs more C stack with QuickJS.
  set(ISERE_JS_STACK_KB 24)
  list(APPEND ISERE_CORE_SOURCES ${PICO2_DIR}/src/quickjs_clock.c)
endif()

set(LWIP_INCLUDE_DIRS
  ${PICO2_DIR}/include
  ${FREERTOS_DIR}/include
  ${FREERTOS_PORT}
  ${LWIP_DIR}/src/include
  ${LWIP_DIR}/contrib/ports/freertos/include
)
