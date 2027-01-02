/* Persistent storage (src/block_device.c), added to the SDK's linker script: __storage_size__
 * bytes near the end of the flash. The last sector stays free, because UF2 files may carry a
 * block for the end of the flash (the workaround for erratum RP2350-E10). */
__storage_start = ORIGIN(FLASH) + LENGTH(FLASH) - 0x1000 - __storage_size__;
ASSERT(__storage_start % 0x1000 == 0, "ISERE_STORAGE_KB must be a multiple of 4")
ASSERT(__flash_binary_end <= __storage_start, "the firmware leaves too little flash for ISERE_STORAGE_KB")
