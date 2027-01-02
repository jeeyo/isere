# Raspberry Pi Pico 2

The RP2350 port runs JerryScript by default or QuickJS when selected. It uses upstream FreeRTOS on Arm core 0 and lwIP over TinyUSB CDC-NCM on the Pico's USB device port. The Pico runs its own IPv4 DHCP client and gets its address, subnet, gateway and DNS from the attached network. It can receive HTTP connections on port 8080 and initiate connections with `fetch()` and `isere:sockets`. CI builds firmware with both engines. A Pico 2 on a wired macOS bridge has passed LAN DHCP, inbound and outbound HTTP, USB reconnect and HTTP during an SWD attach. The full JerryScript suite passed on the same setup. The Linux and Windows host setups still need hardware validation. QuickJS passes the smaller benchmark workloads. The full end-to-end app still fails on QuickJS, starting with crypto and JWT requests. Start with a smaller app when measuring QuickJS on the board.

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

Put the compiler on `PATH` or set `-DARM_TOOLCHAIN_PATH=/path/to/toolchain/bin`. Builds produce `isere.elf` and `isere.bin` (or the app's target name). The default JerryScript arena is 176 KiB. SWD builds work without picotool. With [picotool](https://github.com/raspberrypi/picotool) 2.1.1 or later installed, set `-DPICO_NO_PICOTOOL=OFF` to enable UF2 output.

## Flash and read the log

Use an OpenOCD build with RP2350 support. Connect the CMSIS-DAP Picoprobe or Raspberry Pi Debug Probe to SWDIO, SWCLK and GND. For UART logging, connect the probe RX to GP0 (UART0 TX) and GND. Use the Pico 2's own USB connector for the network link and power.

```sh
openocd -f interface/cmsis-dap.cfg -f target/rp2350.cfg \
  -c 'adapter speed 5000' \
  -c 'program build-pico2/isere.elf verify reset exit'
```

After DHCP assigns an address, the first boot waits up to ten seconds for SNTP before serving HTTP. For a lab with a local time server, build with `-DISERE_NTP_SERVER=<hostname-or-ip>`. For SWD debugging, run OpenOCD with the same interface and target options, then use `arm-none-eabi-gdb build-pico2/isere.elf` and `target extended-remote localhost:3333`.

## UART output

Use a separate debug build for boot, network, application, and runtime logs plus request, cron, and device samples.

```sh
cmake -S . -B build-pico2-debug -DISERE_BOARD=pico2 -DDEBUG=ON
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

Run this from an isère checkout on a host reachable by the Pico. Replace the example host address with the Mac bridge address or another reachable address on the test machine. Generate the CA before building so the firmware and the TLS test peer use the same fixture. The JWT expiry checks require a synchronized clock. If the Pico cannot reach the default SNTP service, add `-DISERE_NTP_SERVER=<reachable-server>` to the test build.

```sh
export ISERE_TEST_HOST=10.0.0.49
export ISERE_TEST_TLS_DIR="$(mktemp -d "${TMPDIR:-/tmp}/isere-tls.XXXXXX")"
node --input-type=module -e '
  import { testCertificates } from "./tests/e2e/lib/tls.mjs";
  testCertificates({ dir: process.env.ISERE_TEST_TLS_DIR, extraIp: process.env.ISERE_TEST_HOST });
'

cmake -S . -B build-pico2-suite -DISERE_BOARD=pico2 -DISERE_JS_ENGINE=jerryscript -DDEBUG=OFF \
  '-DISERE_APP_DIRS=examples/jwks/app;tests/e2e/app' \
  -DISERE_APP_CA_FILE="$ISERE_TEST_TLS_DIR/ca.pem" \
  -DISERE_BOARD_ENV=ISERE_HANDLER_TIMEOUT_MS=2000
cmake --build build-pico2-suite -j
```

Flash `build-pico2-suite/isere.elf` and use the Pico's DHCP lease for `ISERE_URL`. The client connects to the Pico at that address, and the Pico connects back to the TLS fixture at `ISERE_TEST_HOST`.

```sh
export ISERE_URL=http://10.0.0.50:8080
node --test --test-concurrency=1 tests/e2e/*.test.mjs
```
