# isère

![workflow](https://github.com/jeeyo/isere/actions/workflows/ci.yml/badge.svg)

isère is a small serverless runtime for microcontrollers. You write HTTP endpoints in JavaScript, in the Cloudflare Workers style, and isère serves them from a microcontroller board, on FreeRTOS, with QuickJS or JerryScript.

The aim is to show that a microcontroller can host a small, real-world service: verifying JWTs against a cached JWKS, publishing its own keys, and reporting live CPU and memory figures for every request.

```js
// app/index.js: every request that isn't a file in app/ comes here
export default {
  async fetch(request, env) {
    return new Response('hello from isère\n')
  },
}
```

## Build your own app

An app is a directory: `index.js` handles every request, other files in it are treated as static files and served as they are, and `isere.json` at the project root names the app, gives the handler its `env` and says when its cron jobs run.

```cmake
cmake_minimum_required(VERSION 3.19)
include(node_modules/@jeeyo/isere/cmake/isere_import.cmake)    # npm install @jeeyo/isere
project(my_app C CXX ASM)
isere_init()
isere_add_app(my_app APP_DIRS app)
```

```sh
cmake -B build-k64f -DISERE_BOARD=frdm-k64f && cmake --build build-k64f
```

For Pico 2 firmware, configure with `-DISERE_BOARD=pico2` in a separate build directory. See the [Pico 2 board guide](portable/pico2/AGENTS.md) and the [USB Ethernet guide](portable/pico2/USB_ETHERNET.md) for bridging to a wired LAN on macOS or Linux.

Start with our template [`jeeyo/isere-hello-world`](https://github.com/jeeyo/isere-hello-world) or check out [`examples`](examples).

## Modules

- [x] `crypto`
- [x] `fetch`: HTTP and HTTPS (requires a CA bundle)
- [x] `URL`
- [x] Cron triggers: `scheduled()`, with Cloudflare's syntax, on one device or [shared by several](AGENTS.md#crons-on-several-devices) that carry on when some fail
- [x] Server-side WebSockets, with RFC 6455 framing, keepalive and a fuzzed frame parser

The full list of API is in [`AGENTS.md`](AGENTS.md).

## Supported boards

- [x] Linux simulator
- [x] NXP FRDM-K64F: Cortex-M4F at 120 MHz, 256 KB SRAM, Ethernet
- [ ] Raspberry Pi Pico 2: RP2350 Cortex-M33, 520 KB SRAM, USB CDC-NCM. DHCP and HTTP verified through a wired macOS bridge. [Full hardware suite results](BENCHMARK.md#pico-2-waking-usb-on-demand).
- [ ] ST NUCLEO-H5E5ZJ: Cortex-M33 at 250 MHz, 1.5 MB SRAM, Ethernet

A board is listed as supported once it passes the same test suite and benchmark on hardware ([PORTING.md](PORTING.md)).

## Apps

- [isere-ha.mr](https://github.com/jeeyo/isere-ha.mr): ha.mr's link compressor on an FRDM-K64F, a URL shortener with no database, live at [jeee.you/ha.mr](https://jeee.you/ha.mr)
- [isere-doom-worker](https://github.com/jeeyo/isere-doom-worker): multiplayer Doom's WebSocket message router on an FRDM-K64F

## More

- [tools/README.md](tools/README.md): building, running, the test suite and the validation loops
- [BENCHMARK.md](BENCHMARK.md): benchmark results
- [PORTING.md](PORTING.md): porting isère to a new platform, including the FreeRTOS configuration

## Acknowledgment

Licences and notices are in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md); include them with any firmware you distribute.

- [FreeRTOS](https://github.com/FreeRTOS/FreeRTOS-Kernel), the kernel every port runs on
- [QuickJS-ng](https://github.com/quickjs-ng/quickjs) and [JerryScript](https://github.com/jerryscript-project/jerryscript), the two JavaScript engines
- [lwIP](https://github.com/lwip-tcpip/lwip), the TCP/IP stack on the FRDM-K64F and Pico 2
- [littlefs](https://github.com/littlefs-project/littlefs), the file system for persistent storage on the FRDM-K64F
- [Mbed TLS](https://github.com/Mbed-TLS/mbedtls), for HTTPS `fetch` and `crypto.subtle`
- [dqlite](https://github.com/canonical/dqlite)'s Raft core, by which devices that share crons agree
- [nanopb](https://github.com/nanopb/nanopb) and [opentelemetry-proto](https://github.com/open-telemetry/opentelemetry-proto), for OpenTelemetry export
- [NXP's MCUXpresso SDK](https://github.com/nxp-mcuxpresso/mcux-sdk) and [Arm CMSIS](https://github.com/ARM-software/CMSIS_5), whose drivers and device files are vendored for the FRDM-K64F

Special thanks to

- [libuv](https://github.com/libuv/libuv) for [src/internals/uv_poll.c](src/internals/uv_poll.c)
- [picohttpparser](https://github.com/h2o/picohttpparser), whose stateless design the HTTP parser follows
- [librdkafka](https://github.com/confluentinc/librdkafka) for OpenTelemetry nanopb encoding
