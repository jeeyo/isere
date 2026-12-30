set(K64F_DIR ${ISERE_DIR}/portable/frdm-k64f)
set(K64F_SDK ${K64F_DIR}/sdk)

# the network stack: this port's tcp.c and ethernetif.c are written for it
set(LWIP_DIR ${ISERE_DIR}/3rdparty/lwip)
if(NOT EXISTS "${LWIP_DIR}/src/Filelists.cmake")
  message(FATAL_ERROR "the FRDM-K64F needs one more submodule; run:\n"
    "  git -C ${ISERE_DIR} submodule update --init 3rdparty/lwip")
endif()

list(APPEND ISERE_CORE_SOURCES
  ${K64F_DIR}/src/board.c
  ${K64F_DIR}/src/ethernetif.c
  ${K64F_DIR}/src/syscalls.c
  ${K64F_SDK}/device/startup_MK64F12.S
  ${K64F_SDK}/device/system_MK64F12.c
  ${K64F_SDK}/board/clock_config.c
  ${K64F_SDK}/board/pin_mux.c
  ${K64F_SDK}/drivers/fsl_clock.c
  ${K64F_SDK}/drivers/fsl_common.c
  ${K64F_SDK}/drivers/fsl_common_arm.c
  ${K64F_SDK}/drivers/fsl_enet.c
  ${K64F_SDK}/drivers/fsl_gpio.c
  ${K64F_SDK}/drivers/fsl_rnga.c
  ${K64F_SDK}/drivers/fsl_smc.c
  ${K64F_SDK}/drivers/fsl_sysmpu.c
  ${K64F_SDK}/drivers/fsl_uart.c
  ${FREERTOS_DIR}/portable/GCC/ARM_CM4F/port.c
  ${FREERTOS_DIR}/portable/MemMang/heap_5.c
  ${LWIP_DIR}/contrib/ports/freertos/sys_arch.c
)

set(K64F_INCLUDE_DIRS
  ${K64F_DIR}/include
  ${K64F_SDK}/CMSIS
  ${K64F_SDK}/device
  ${K64F_SDK}/drivers
  ${K64F_SDK}/board
  ${FREERTOS_DIR}/include
  ${FREERTOS_DIR}/portable/GCC/ARM_CM4F
  ${LWIP_DIR}/src/include
  ${LWIP_DIR}/contrib/ports/freertos/include
)
set(K64F_DEFINITIONS CPU_MK64FN1M0VLL12 __STARTUP_CLEAR_BSS)

# lwIP's libraries are built from its own Filelists.cmake (platform_extras.cmake) with these
set(LWIP_INCLUDE_DIRS ${K64F_INCLUDE_DIRS})
set(LWIP_DEFINITIONS ${K64F_DEFINITIONS})
