# Raspberry Pi Pico 2

Working with isère on the Raspberry Pi Pico 2 (RP2350): building, flashing, reading its log, debugging. How every isère app works is in the root [`AGENTS.md`](../../AGENTS.md); how this port is built is in [`PORTING.md`](../../PORTING.md).

**Status: builds, not yet validated on hardware.** The e2e suite has not run on a Pico 2. Treat behaviour on the board as unproven, and record what you find here and in `PORTING.md`.

| | |
|---|---|
| MCU | RP2350: two Cortex-M33 cores at 150 MHz, 520 KB SRAM, 4 MB flash on the Pico 2 |
| RTOS | FreeRTOS SMP on both cores, 1000 Hz tick (lwIP counts its timeouts in ticks) |
| JS engine | QuickJS by default; JerryScript with a 70 KB arena (`JERRY_GLOBAL_HEAP_SIZE`) |
| Network | **USB**, not Ethernet: TinyUSB CDC-ECM/RNDIS with pico-sdk's lwIP; the board is `192.168.7.1`, and gives the computer an address by DHCP |
| Connections | 4 (`ISERE_TCP_MAX_CONNECTIONS`); httpd stack 24 KB, JS stack budget 16 KB (tight for QuickJS: check `httpd_stack_used` first) |
| Debug and log | a Raspberry Pi Debug Probe: SWD, and the board's UART0 |

## What you need

```
computer ──USB── Debug Probe ──"D" (SWD) cable── Pico 2 SWD header (SWCLK / GND / SWDIO)
                             └─"U" (UART) cable── GP0 (UART0 TX) → probe RX, GP1 (UART0 RX) ← probe TX, GND
computer ──USB── Pico 2 (power, and the network: 192.168.7.1)
```

- `cmake`, `node` (22+), and an ARM toolchain: `brew install --cask gcc-arm-embedded`, or the one the Pico VS Code extension installs under `~/.pico-sdk/toolchain/` (then set `PICO_TOOLCHAIN_PATH`).
- **OpenOCD with RP2350 support**: Raspberry Pi's fork (the Pico VS Code extension puts it under `~/.pico-sdk/openocd/<version>/`), or any build with `target/rp2350.cfg`; set `OPENOCD` to it. Homebrew's `open-ocd` may lack it.
- Submodules: `git submodule update --init 3rdparty/FreeRTOS 3rdparty/quickjs 3rdparty/jerryscript 3rdparty/pico-sdk`, then `git -C 3rdparty/pico-sdk submodule update --init lib/tinyusb lib/lwip` (not `--recursive`).
- On Apple silicon, macOS asks "Allow accessory to connect?" the first time each USB device appears: allow both the probe and the Pico 2.

## Build

```sh
cmake -B build-pico2 -DISERE_BOARD=pico2 -DJS_RUNTIME=quickjs      # or jerryscript
cmake --build build-pico2 -j
```

- The firmware is `build-pico2/<target>.elf`, with a `.uf2` next to it (pico-sdk's extra outputs). isère's own is `isere.elf`.
- pico-sdk resolves its libraries per executable, so isère's core is an INTERFACE library here and its sources compile in each app: the first build of an app takes longer than on other boards.
- `PICO_SDK_PATH` overrides isère's submodule.

## Flash and run

Over SWD with the probe (works even when the previous build crashed, and needs no BOOTSEL button):

```sh
openocd -s <openocd's scripts dir> -f interface/cmsis-dap.cfg -f target/rp2350.cfg -c "adapter speed 5000" \
  -c "program build-pico2/<target>.elf verify reset exit"
```

Without a probe: hold BOOTSEL while plugging the Pico 2 in, then copy `<target>.uf2` to the `RP2350` drive.

## The log (UART)

The probe's UART is a `/dev/cu.usbmodem*` device (set `HIL_SERIAL` if there are several). On macOS, configure and read it on one handle, since settings reset on close:

```sh
(stty -f /dev/cu.usbmodem<probe> 115200 raw -echo; exec cat) < /dev/cu.usbmodem<probe>
```

The network appears as a new USB interface on the computer, whose MAC is `02:02:84:6a:96:00` (`PICO_MAC` in `tools/hil.sh`); once it has an IPv4 address, the board answers at `http://192.168.7.1:8080/`.

## Debugging

- **GDB:** run the `openocd` above without `-c "program ..."` (it serves GDB on `:3333`), then `arm-none-eabi-gdb build-pico2/<target>.elf -ex "target extended-remote :3333" -ex "monitor reset halt"`. With FreeRTOS SMP, check both cores (`monitor targets`).
- **Stacks first:** the 24 KB httpd stack with a 16 KB JS budget is the likeliest overflow, especially on QuickJS. Read `device.httpd_stack_used` at `/__metrics` after exercising the app, and keep `configCHECK_FOR_STACK_OVERFLOW 2` with a hook while sizing.
- **No network:** if no interface appears, check the USB cable carries data and macOS allowed the accessory; `tools/hil.sh` waits for the interface by its MAC.
- **Randomness:** mbedTLS needs `mbedtls_hardware_poll()` from the RP2350's TRNG on a board (`PORTING.md`, Randomness and TLS).

## Testing on the board

```sh
tools/hil.sh --board pico2                         # QuickJS: build, flash, wait for USB networking, the suite, wrk
tools/hil.sh --board pico2 --runtime jerryscript
ISERE_URL=http://192.168.7.1:8080 node --test --test-concurrency=1 'tests/e2e/*.test.mjs'
```

`hil.sh` waits until `/__version` reports the build it just flashed, so it can't test stale firmware. The first passing run on hardware is what moves this port from "builds" to "validated": update the status above, `PORTING.md` and the README's board list when it happens.
