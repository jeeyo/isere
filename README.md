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

An app is a directory: `index.js` handles every request, other files in it are treated as static files and served as they are, and `isere.json` at the project root names the app and gives the handler its `env`.

```cmake
cmake_minimum_required(VERSION 3.19)
include(node_modules/@jeeyo/isere/cmake/isere_import.cmake)    # npm install @jeeyo/isere
project(my_app C CXX ASM)
isere_init()
isere_add_app(my_app APP_DIRS app)
```

```sh
cmake -B build-k64f -DISERE_BOARD=frdm-k64f -DJS_RUNTIME=jerryscript && cmake --build build-k64f
```

Start with our template [`jeeyo/isere-hello-world`](https://github.com/jeeyo/isere-hello-world) or check out [`examples`](examples).

## Modules

- [x] `crypto`
- [x] `fetch`: HTTP and HTTPS (requires a CA bundle)
- [x] `URL`
- [x] Server-side WebSockets, with RFC 6455 framing, keepalive and a fuzzed frame parser

The full list of API is in [`AGENTS.md`](AGENTS.md).

## Supported boards

- [x] Linux simulator
- [x] NXP FRDM-K64F: Cortex-M4F at 120 MHz, 256 KB SRAM, Ethernet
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

- [FreeRTOS](https://github.com/FreeRTOS/FreeRTOS-Kernel) (through [Raspberry Pi's fork](https://github.com/raspberrypi/FreeRTOS-Kernel)), the kernel every port runs on
- [QuickJS-ng](https://github.com/quickjs-ng/quickjs) and [JerryScript](https://github.com/jerryscript-project/jerryscript), the two JavaScript engines
- [lwIP](https://github.com/lwip-tcpip/lwip), the TCP/IP stack on the boards
- [Mbed TLS](https://github.com/Mbed-TLS/mbedtls), for HTTPS `fetch` and `crypto.subtle`
- [dqlite](https://github.com/canonical/dqlite)'s Raft and [littlefs](https://github.com/littlefs-project/littlefs), behind `ISERE_WITH_RAFT`
- [nanopb](https://github.com/nanopb/nanopb) and [opentelemetry-proto](https://github.com/open-telemetry/opentelemetry-proto), for OpenTelemetry export
- [pico-sdk](https://github.com/raspberrypi/pico-sdk) and [TinyUSB](https://github.com/hathach/tinyusb), for the Raspberry Pi Pico 2 port (its USB descriptors and config come from TinyUSB's examples)
- [NXP's MCUXpresso SDK](https://github.com/nxp-mcuxpresso/mcux-sdk) and [Arm CMSIS](https://github.com/ARM-software/CMSIS_5), whose drivers and device files are vendored for the FRDM-K64F

Special thanks to

- [maxnet](https://github.com/maxnet/pico-webserver/) for the TinyUSB RNDIS to lwIP glue for the Raspberry Pi Pico
- [libuv](https://github.com/libuv/libuv) for [src/internals/uv_poll.c](src/internals/uv_poll.c)
- [picohttpparser](https://github.com/h2o/picohttpparser), whose stateless design the HTTP parser follows
- [librdkafka](https://github.com/confluentinc/librdkafka) for OpenTelemetry nanopb encoding
