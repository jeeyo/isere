# Raspberry Pi Pico 2 (RP2350 Arm, core 0), Raspberry Pi Pico SDK and TinyUSB.
# SDK and TinyUSB sources used by this board, pinned in sdk/README.md.
set(PICO_SDK_PATH "${CMAKE_CURRENT_LIST_DIR}/sdk")
set(PICO_TINYUSB_PATH "${PICO_SDK_PATH}/lib/tinyusb")

set(TINYUSB_OPT_OS OPT_OS_FREERTOS)
# The SDK status LED target configures the pioasm host tool. isère does not use it.
set(SKIP_PICO_STATUS_LED ON)
set(PICO_BOARD pico2)
set(PICO_PLATFORM rp2350-arm-s)
if(ARM_TOOLCHAIN_PATH)
  set(PICO_TOOLCHAIN_PATH "${ARM_TOOLCHAIN_PATH}")
endif()
# The default firmware is flashed through SWD. Set OFF for SDK UF2 output.
option(PICO_NO_PICOTOOL "Build Pico firmware without picotool" ON)
include("${PICO_SDK_PATH}/pico_sdk_init.cmake")

macro(isere_platform_init)
  enable_language(CXX)
  pico_sdk_init()
endmacro()

set(ISERE_JS_ENGINES jerryscript quickjs)
set(ISERE_BOARD_LACKS OTEL NODES RAFT STORAGE)
set(ISERE_BOARD_SUPPORT_DIR "${ISERE_DIR}/portable/common")
set(PICO2_UART_TELEMETRY "${DEBUG}")
set(ISERE_BOARD_ENV "" CACHE STRING "Environment variables set at boot")
# Leave room for a 64 KiB response string beside the resident app and prelude.
set(JERRY_GLOBAL_HEAP_SIZE "(176)" CACHE STRING "")
set(ISERE_JS_STACK_KB 16)

# Use QuickJS's single-threaded build with newlib on the RP2350.
set(ISERE_QUICKJS_DEFINITIONS EMSCRIPTEN _POSIX_MONOTONIC_CLOCK=200112L)
set(ISERE_QUICKJS_OPTIONS
  -include "${CMAKE_CURRENT_LIST_DIR}/include/quickjs_compat.h"
  -Wno-incompatible-pointer-types)
