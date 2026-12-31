include(${LWIP_DIR}/src/Filelists.cmake)
target_include_directories(isere_core PUBLIC ${LWIP_INCLUDE_DIRS})
target_include_directories(isere_core PRIVATE "${PICO_TINYUSB_PATH}/src")
target_link_libraries(isere_core PUBLIC lwipallapps lwipcore)
# The SDK's implementation targets carry sources; build those in the executable.
target_link_libraries(isere_core PRIVATE pico_stdlib_headers pico_rand_headers pico_unique_id_headers)

string(REPLACE "\\" "\\\\" PICO2_BOARD_ENV_C "${ISERE_BOARD_ENV}")
string(REPLACE "\"" "\\\"" PICO2_BOARD_ENV_C "${PICO2_BOARD_ENV_C}")
configure_file("${PICO2_DIR}/board_env.h.in" "${CMAKE_CURRENT_BINARY_DIR}/pico2/board_env.h" @ONLY)
target_include_directories(isere_core PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/pico2")

function(isere_platform_target tgt)
  target_link_libraries(${tgt} PRIVATE pico_stdlib pico_rand pico_unique_id tinyusb_device)
  # Upstream TinyUSB uses a single source file for its ECM and RNDIS implementations.
  target_sources(${tgt} PRIVATE "${PICO_TINYUSB_PATH}/lib/networking/rndis_reports.c")
  target_include_directories(${tgt} PRIVATE "${PICO_TINYUSB_PATH}/lib/networking")
  target_compile_definitions(${tgt} PRIVATE PICO_STDOUT_MUTEX=0 PICO_MALLOC_PANIC=0 PICO_USE_MALLOC_MUTEX=0)
  pico_enable_stdio_uart(${tgt} 1)
  pico_enable_stdio_usb(${tgt} 0)
  pico_add_extra_outputs(${tgt})
endfunction()
