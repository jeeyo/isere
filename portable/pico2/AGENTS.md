# Raspberry Pi Pico 2

The RP2350 port runs JerryScript by default or QuickJS when selected. It uses upstream FreeRTOS on Arm core 0 and lwIP over TinyUSB CDC-NCM on the Pico's USB device port. The Pico runs its own IPv4 DHCP client and gets its address, subnet, gateway and DNS from the attached network. It can receive HTTP connections on port 8080 and initiate connections with `fetch()` and `isere:sockets`. CI builds firmware with both engines. A Pico 2 on a wired macOS bridge has passed LAN DHCP, inbound and outbound HTTP, USB reconnect and HTTP during an SWD attach. The full JerryScript suite passed on the same setup.

Not validated on hardware yet: Linux and Windows hosts, and storage through power cuts (resets are).

## Build

Use CMake, Python 3 and Arm GNU Toolchain 14.2.Rel1 (`arm-none-eabi-gcc`). The [vendored SDK and TinyUSB files](sdk/README.md) are included in isère source checkouts and the npm package.

```sh
# From an isère source checkout. An npm app already has these libraries.
git submodule update --init 3rdparty/FreeRTOS 3rdparty/jerryscript 3rdparty/lwip 3rdparty/mbedtls

cmake -S . -B build-pico2 -DISERE_BOARD=pico2
cmake --build build-pico2 -j

# QuickJS uses a separate build directory.
git submodule update --init 3rdparty/quickjs
cmake -S . -B build-pico2-quickjs -DISERE_BOARD=pico2 -DISERE_JS_ENGINE=quickjs
cmake --build build-pico2-quickjs -j
```

Put the compiler on `PATH` or set `-DARM_TOOLCHAIN_PATH=/path/to/toolchain/bin`. Builds produce `isere.elf` for SWD, and `isere.uf2` to copy to the drive the Pico 2 shows when it is plugged in with BOOTSEL held (or the app's target name). [picotool](https://github.com/raspberrypi/picotool) makes the UF2: install 2.1.1 or later (`brew install picotool`), or the first build of each build directory downloads and compiles it, which needs a C++ compiler for your computer. The default JerryScript arena is 176 KiB.

### USB IDs

The board shows up on USB as `cafe:40a0`, which is for development. A product needs a vendor and product ID of its own: set them with `-DPICO2_USB_VID=0x... -DPICO2_USB_PID=0x...`.

### QuickJS and memory

JerryScript has an arena of its own (176 KiB). QuickJS shares the C heap with connections, TLS and `fetch`, so the larger the app, the less is left for requests. The port builds QuickJS with 1 KiB allocation arenas and without the source text of functions, so `toString()` on a function gives `[native code]`, as on JerryScript. Garbage is collected before it takes half of what was free at boot. A response body is in memory twice while it is sent, so a large app may have no room for one of 64 KiB and answer 503. Read `js.heap_used` and `device.heap_min_free` at `/__metrics` to see what an app leaves.

## Persistent storage and shared crons

[`nodes`](../../AGENTS.md#crons-on-several-devices) in `isere.json` lets several boards share their crons. It keeps what they agreed on in the Pico's flash chip, in `ISERE_STORAGE_KB` (default 64, a multiple of 4) just below the last 4 KiB sector. The last sector stays free because a UF2 file may write to it. Flashing firmware through SWD or UF2 leaves the area alone as long as its size stays the same. Erasing the whole chip loses it.

The firmware runs from the same flash chip, so everything stops while a sector is erased: typically tens of milliseconds, and up to 400 ms by the flash chip's data sheet. USB holds the host off meanwhile.

To test the storage on a board, flash the probe and read its UART:

```sh
cmake -S tests/storage/board -B build-pico2-storage -DISERE_BOARD=pico2 -DCMAKE_BUILD_TYPE=Debug
cmake --build build-pico2-storage -j
```

`build-pico2-storage/isere_storage_hil.elf` writes and syncs 500 numbered records. Reset or unplug the board while it prints `storage probe synced`. The next boot checks the record, prints `storage probe recovered` with a number at least as large as the last one synced, and goes on.

## Flash and read the log

Use an OpenOCD build with RP2350 support. Connect the CMSIS-DAP Picoprobe or Raspberry Pi Debug Probe to SWDIO, SWCLK and GND. For UART logging, connect the probe RX to GP0 (UART0 TX) and GND. Use the Pico 2's own USB connector for the network link and power.

```sh
openocd -f interface/cmsis-dap.cfg -f target/rp2350.cfg \
  -c 'adapter speed 5000' \
  -c 'program build-pico2/isere.elf verify reset exit'
```

After DHCP assigns an address, the first boot waits up to ten seconds for SNTP before serving HTTP. For a lab with a local time server, build with `-DISERE_NTP_SERVER=<hostname-or-ip>`. For SWD debugging, run OpenOCD with the same interface and target options, then use `arm-none-eabi-gdb build-pico2/isere.elf` and `target extended-remote localhost:3333`.

## Watchdog

The RP2350's watchdog resets the board when the firmware hangs, crashes or can't start a JS engine for 15 seconds, and `device.watchdog_reset` in `/__metrics` is `true` afterwards. USB Ethernet reconnects by itself, as after an SWD reset. The watchdog stands still while a debugger halts the core. To keep a crashed board as it is, build with `-DISERE_WATCHDOG_MS=0`. The longest it can wait is 16.7 seconds.

## UART output

Use a separate debug build for boot, network, application, and runtime logs plus request, cron, and device samples.

```sh
cmake -S . -B build-pico2-debug -DISERE_BOARD=pico2 -DCMAKE_BUILD_TYPE=Debug
cmake --build build-pico2-debug -j
```

Flash `build-pico2-debug/isere.elf` using the OpenOCD command above. At 115200 baud, 8N1, look for `isere: USB Ethernet ready, waiting for DHCP` and `isere: ip <address>` in the JSON log bodies. Standard firmware leaves the UART stream off and serves HTTP metrics. See the [UART export guide](UART.md) for host capture and Collector setup.

## Attach to an existing LAN

See [Ethernet over USB](USB_ETHERNET.md) for the CDC-NCM link, macOS and Linux bridge setup, and reset recovery.

## Hardware acceptance

1. Check USB enumeration and verify both bridge members are active. Find the Pico in the router’s DHCP lease table. With telemetry enabled, compare it with the address in the UART log. Use the [networking guide](USB_ETHERNET.md) for host-specific commands.
2. From another LAN machine, run `curl -fsS http://<pico-ip>:8080/__version` and `curl -fsS http://<pico-ip>:8080/__metrics`.
3. In an isère checkout, build with `'-DISERE_APP_DIRS=examples/jwks/app;tests/e2e/app'` for outbound smoke tests. Request `/__test/fetch` with `curl -fsS --get --data-urlencode 'url=http://<lan-hostname>:8000/' http://<pico-ip>:8080/__test/fetch`. Serve a known response on a separate LAN machine and check that the Pico returns its status and body. Repeat via a server beyond the LAN gateway to exercise default routing and DNS. For HTTPS, use an app with the server's trust root embedded via `CA_FILE`.
4. Keep the board powered, disconnect and reconnect the USB data link, then check the lease and repeat both traffic directions. Also test powering up without a USB link and attaching it after boot.
5. On Windows 11, verify that Device Manager loads `UsbNcm.sys` and that the USB adapter has no device error. On a Windows host bridged to the test LAN, repeat the DHCP and HTTP checks.

### Run the full hardware suite

`tools/hil.sh` builds, flashes, waits for the board and runs the suite and a benchmark. Generate the TLS fixture below first, and pass the Pico's DHCP lease:

```sh
BOARD_HOST=192.0.2.50 tools/hil.sh --board pico2                    # JerryScript
BOARD_HOST=192.0.2.50 tools/hil.sh --board pico2 --engine quickjs
```

Set `HIL_PROBE=<serial number>` when more than one debug probe is connected, so that it flashes the right board. The steps by hand follow.

Run this from an isère checkout on a host reachable by the Pico. Replace the example host address with the Mac bridge address or another reachable address on the test machine. Generate the CA before building so the firmware and the TLS test peer use the same fixture. The JWT expiry checks require a synchronized clock. If the Pico cannot reach the default SNTP service, add `-DISERE_NTP_SERVER=<reachable-server>` to the test build.

```sh
export ISERE_TEST_HOST=192.0.2.49
export ISERE_TEST_TLS_DIR="$(mktemp -d "${TMPDIR:-/tmp}/isere-tls.XXXXXX")"
node --input-type=module -e '
  import { testCertificates } from "./tests/e2e/lib/tls.mjs";
  testCertificates({ dir: process.env.ISERE_TEST_TLS_DIR, extraIp: process.env.ISERE_TEST_HOST });
'

cmake -S . -B build-pico2-suite -DISERE_BOARD=pico2 -DISERE_JS_ENGINE=jerryscript \
  '-DISERE_APP_DIRS=examples/jwks/app;tests/e2e/app' \
  -DISERE_APP_CA_FILE="$ISERE_TEST_TLS_DIR/ca.pem" \
  -DISERE_HANDLER_TIMEOUT_MS=2000
cmake --build build-pico2-suite -j
```

Flash `build-pico2-suite/isere.elf` and use the Pico's DHCP lease for `ISERE_URL`. The client connects to the Pico at that address, and the Pico connects back to the TLS fixture at `ISERE_TEST_HOST`.

```sh
export ISERE_URL=http://192.0.2.50:8080
node --test --test-concurrency=1 tests/e2e/*.test.mjs
```
