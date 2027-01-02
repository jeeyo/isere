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
if(ISERE_UART_TELEMETRY)
  list(APPEND ISERE_CORE_SOURCES ${PICO2_DIR}/src/uart_records.c)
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
