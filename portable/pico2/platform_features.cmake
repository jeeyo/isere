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
include("${PICO_SDK_PATH}/pico_sdk_init.cmake")

macro(isere_platform_init)
  enable_language(CXX)
  pico_sdk_init()
endmacro()

set(ISERE_JS_ENGINES jerryscript quickjs)
set(ISERE_BOARD_SUPPORT_DIR "${ISERE_DIR}/portable/common")
# The flash chip persistent storage is in (W25Q32RV): its sectors, and how often each can be
# erased at least.
set(ISERE_STORAGE_SECTOR_KB 4)
set(ISERE_STORAGE_ERASES 100000)
# Keep a full 32-cron command (including Raft headers) in littlefs metadata.
set(ISERE_CRON_STORAGE_CACHE_SIZE 512)
# The UART log and metrics, in a debug build only: serial output this slow delays requests.
string(TOUPPER "${CMAKE_BUILD_TYPE}" _build_type)
if(_build_type STREQUAL "DEBUG")
  set(PICO2_UART_TELEMETRY ON)
else()
  set(PICO2_UART_TELEMETRY OFF)
endif()
# What the board calls itself on USB. The defaults are for development: a product needs its own.
set(PICO2_USB_VID 0xcafe CACHE STRING "USB vendor ID")
set(PICO2_USB_PID 0x40a0 CACHE STRING "USB product ID")
foreach(_id PICO2_USB_VID PICO2_USB_PID)
  if(NOT ${_id} MATCHES "^0x[0-9a-fA-F][0-9a-fA-F]?[0-9a-fA-F]?[0-9a-fA-F]?$")
    message(FATAL_ERROR "${_id} must be a 16-bit number such as 0xcafe, not '${${_id}}'")
  endif()
endforeach()
# its watchdog counts up to 2^24 microseconds
set(ISERE_BOARD_WATCHDOG_MAX_MS 16700)
# Leave room for a 64 KiB response string beside the resident app and prelude.
set(JERRY_GLOBAL_HEAP_SIZE "(176)" CACHE STRING "")
set(ISERE_JS_STACK_KB 16)

# Use QuickJS's single-threaded build with newlib on the RP2350.
# It groups small blocks by size in arenas of 4 KiB, of which an app leaves dozens partly
# empty, and keeps the source text of every function for toString(). Smaller arenas and no
# source text (patches/quickjs/0002) leave that memory to requests.
set(ISERE_QUICKJS_DEFINITIONS EMSCRIPTEN _POSIX_MONOTONIC_CLOCK=200112L
  JS_ARENA_SIZE=1024 ISERE_NO_FUNCTION_SOURCE)
set(ISERE_QUICKJS_OPTIONS
  -include "${CMAKE_CURRENT_LIST_DIR}/include/quickjs_compat.h"
  -Wno-incompatible-pointer-types)
