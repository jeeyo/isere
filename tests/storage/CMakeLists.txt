# include/storage.h, tested on both kinds of platform: with files (portable/linux) and on
# simulated devices that lose power (src/littlefs.c). Run by tools/storage.sh.
cmake_minimum_required(VERSION 3.19)
project(isere_storage_tests C)

get_filename_component(ISERE_DIR "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
include("${ISERE_DIR}/cmake/storage.cmake")

add_compile_options(-std=gnu11 -g -O1 -Wall -UNDEBUG -fsanitize=address,undefined -fno-sanitize-recover=undefined)
add_link_options(-fsanitize=address,undefined)
add_compile_definitions(_GNU_SOURCE)
include_directories("${ISERE_DIR}/include")

isere_storage_sources(linux files_sources)
add_executable(storage-files test_storage.c ${files_sources})

isere_add_littlefs()
# it reports each write that a power cut stops
target_compile_definitions(isere_littlefs PRIVATE LFS_NO_WARN LFS_NO_ERROR)
# a board sets the size for its device's blocks
foreach(cache 256 512 4096)
  add_executable(storage-device-${cache} test_storage.c device_sim.c "${ISERE_DIR}/src/littlefs.c")
  # the area's size is a variable here: the tests change it
  target_compile_definitions(storage-device-${cache} PRIVATE
    DEVICE_SIM ISERE_STORAGE_CACHE_SIZE=${cache} ISERE_STORAGE_SIZE=sim_size)
  target_compile_options(storage-device-${cache} PRIVATE -include "${CMAKE_CURRENT_LIST_DIR}/device_sim.h")
  target_link_libraries(storage-device-${cache} PRIVATE isere_littlefs)
endforeach()
