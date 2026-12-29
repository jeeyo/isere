# Persistent storage (ISERE_WITH_STORAGE, include/storage.h). A port has one of
#
#   portable/<platform>/src/fs.c             include/storage.h on the platform's own file system
#   portable/<platform>/src/block_device.c   the board's driver (include/block_device.h) for
#                                            src/littlefs.c, which brings the file system
#
# tests/storage builds both kinds from the same sources.

include_guard(GLOBAL)

set(ISERE_LITTLEFS_DIR "${ISERE_DIR}/3rdparty/littlefs")

# the sources of the platform's storage in <out>, and the library isere_littlefs if they need it
function(isere_storage_sources platform out)
  set(port "${ISERE_DIR}/portable/${platform}/src")
  if(EXISTS "${port}/fs.c")
    set(sources "${port}/fs.c")
  elseif(EXISTS "${port}/block_device.c")
    isere_add_littlefs()
    set(sources "${ISERE_DIR}/src/littlefs.c" "${port}/block_device.c")
  else()
    message(FATAL_ERROR "ISERE_WITH_STORAGE: ${platform} has no storage yet; "
      "it needs portable/${platform}/src/block_device.c or fs.c (PORTING.md, Persistent storage)")
  endif()
  set(${out} "${sources}" PARENT_SCOPE)
endfunction()

function(isere_add_littlefs)
  if(NOT EXISTS "${ISERE_LITTLEFS_DIR}/lfs.h")
    message(FATAL_ERROR "ISERE_WITH_STORAGE needs one more submodule on this board, in a checkout of isère:\n"
      "  git -C ${ISERE_DIR} submodule update --init 3rdparty/littlefs")
  endif()
  add_library(isere_littlefs STATIC "${ISERE_LITTLEFS_DIR}/lfs.c" "${ISERE_LITTLEFS_DIR}/lfs_util.c")
  target_include_directories(isere_littlefs PUBLIC "${ISERE_LITTLEFS_DIR}")
  # its buffers are static (src/littlefs.c)
  target_compile_definitions(isere_littlefs PUBLIC LFS_NO_MALLOC LFS_NO_DEBUG)
endfunction()
