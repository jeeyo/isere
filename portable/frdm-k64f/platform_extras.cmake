# the board's settings on isère's core (included by _isere_build_core, after the core exists)
target_include_directories(isere_core PUBLIC ${K64F_INCLUDE_DIRS})
target_compile_definitions(isere_core PUBLIC ${K64F_DEFINITIONS})
# Keep the semicolon-separated assignments and quoted JSON together as one C string.
string(REPLACE "\\" "\\\\" K64F_BOARD_ENV_C "${ISERE_BOARD_ENV}")
string(REPLACE "\"" "\\\"" K64F_BOARD_ENV_C "${K64F_BOARD_ENV_C}")
configure_file("${K64F_DIR}/board_env.h.in" "${CMAKE_CURRENT_BINARY_DIR}/k64f/board_env.h" @ONLY)
target_include_directories(isere_core PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/k64f")

# lwIP: the targets lwipcore and lwipallapps
include(${LWIP_DIR}/src/Filelists.cmake)
target_link_libraries(isere_core PUBLIC lwipallapps lwipcore m)

target_include_directories(isere_mbedtls PRIVATE ${K64F_INCLUDE_DIRS})

if(ISERE_JS_ENGINE STREQUAL quickjs)
  # the binding includes quickjs-ng's headers, so it needs the engine's flags
  # (ISERE_QUICKJS_DEFINITIONS and _OPTIONS, from platform_features.cmake)
  set_source_files_properties(${ISERE_DIR}/src/runtimes/quickjs/vm.c PROPERTIES
    COMPILE_DEFINITIONS "${ISERE_QUICKJS_DEFINITIONS}"
    COMPILE_OPTIONS "${ISERE_QUICKJS_OPTIONS}")
elseif(ISERE_JS_ENGINE STREQUAL jerryscript)
  target_include_directories(jerry-core PRIVATE ${K64F_INCLUDE_DIRS})
endif()

# each firmware image: the linker script, a map file, the .elf name and a raw .bin for flashing
function(isere_platform_target tgt)
  set(dir ${CMAKE_CURRENT_FUNCTION_LIST_DIR})
  target_link_options(${tgt} PRIVATE -T${dir}/isere_flash.ld -Wl,-Map=$<TARGET_FILE_DIR:${tgt}>/${tgt}.map)
  if(ISERE_WITH_STORAGE)
    math(EXPR storage_size "${ISERE_STORAGE_KB} * 1024")
    # -u: isère itself doesn't use the storage yet, and the build should show what it takes
    target_link_options(${tgt} PRIVATE -Wl,--defsym=__storage_size__=${storage_size} -Wl,-u,isere_storage_open)
  endif()
  set_target_properties(${tgt} PROPERTIES SUFFIX ".elf" LINK_DEPENDS ${dir}/isere_flash.ld)
  add_custom_command(TARGET ${tgt} POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:${tgt}> $<TARGET_FILE_DIR:${tgt}>/${tgt}.bin
    COMMAND ${CMAKE_SIZE} $<TARGET_FILE:${tgt}>
    VERBATIM)
endfunction()
