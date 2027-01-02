# Pico 2 SDK sources

This directory contains the files used to cross-build the Arm firmware for
Pico 2. The firmware uses the SDK for board configuration, startup, linking,
clocks, timers, UART, randomness and USB controller integration. It uses
isère's existing FreeRTOS, lwIP and Mbed TLS dependencies.

| Upstream | Revision | Licence |
|---|---|---|
| [Raspberry Pi Pico SDK 2.2.0](https://github.com/raspberrypi/pico-sdk/tree/a1438dff1d38bd9c65dbd693f0e5db4b9ae91779) | `a1438dff1d38bd9c65dbd693f0e5db4b9ae91779` | [BSD-3-Clause](LICENSE.TXT) |
| [TinyUSB](https://github.com/hathach/tinyusb/tree/86ad6e56c1700e85f1c5678607a762cfe3aa2f47), at the SDK's pin | `86ad6e56c1700e85f1c5678607a762cfe3aa2f47` | [MIT](lib/tinyusb/LICENSE) |

The upstream directory structure is preserved. isère patches
[`ncm_device.c`](lib/tinyusb/src/class/net/ncm_device.c) and
[`ncm.h`](lib/tinyusb/src/class/net/ncm.h) for data-interface notifications,
host NTB negotiation and alignment, and receive-buffer handling. The set includes
the CMake files read during configuration and the sources, headers, linker
scripts and boot tools used by the build, and what picotool needs to be built
from it (`src/host` and a few headers). The SDK's CMake files also reference
some disabled TinyUSB class sources. isère skips the SDK status LED target,
which needs the PIO assembler.

When updating, take the Pico SDK and its matching TinyUSB revision together.
Check which local NCM changes the new TinyUSB revision already includes.
Use a Ninja build of the full upstream SDK and inspect `build.ninja` and
`ninja -t deps` for the files used by the Pico 2 configuration and build.
Verify a fresh source build and a build from the npm package, with picotool
installed and without. See the [board guide](../AGENTS.md) for the build commands.
