# isère

![workflow](https://github.com/jeeyo/isere/actions/workflows/ci.yml/badge.svg)

isère is a small serverless runtime for microcontrollers. You write HTTP endpoints in JavaScript, in the Cloudflare Workers style, and isère serves them from a microcontroller board (an NXP FRDM-K64F), on FreeRTOS, with QuickJS or JerryScript.

The aim is to show that a microcontroller can host a small, real-world service: verifying JWTs against a cached JWKS, publishing its own keys, and reporting live CPU and memory figures for every request. It is a personal project, not a general-purpose platform.

```js
// app/index.js: every request that isn't a file in app/ comes here
export default {
  async fetch(request, env) {
    return new Response('hello from isère\n')
  },
}
```

## Build your own app

An app is a directory: `index.js` handles every request, other files in it are served as they are (an `index.html` at its directory too: `app/index.html` at `/`), and `isere.json` at the project root names the app and gives the handler its `env`. There is no routing table; `index.js` branches on the path itself. Your project includes isère the way projects include the Raspberry Pi Pico SDK:

```cmake
cmake_minimum_required(VERSION 3.19)
include(isere_import.cmake)    # copied from cmake/; finds isère and the board's toolchain
project(my_app C CXX ASM)
isere_init()
isere_add_app(my_app APP_DIRS app)
```

```sh
cmake -B build-k64f -DISERE_BOARD=frdm-k64f -DJS_RUNTIME=jerryscript && cmake --build build-k64f
```

[`AGENTS.md`](AGENTS.md) is the guide to writing an app (an app's own `AGENTS.md` describes only that app and points to `isere/AGENTS.md`). Start from [`jeeyo/isere-hello-world`](https://github.com/jeeyo/isere-hello-world), a GitHub template whose copy lives in [`examples/hello-world`](examples/hello-world) here. [`examples/jwks`](examples/jwks) is a larger one: JWT verification against a cached JWKS. isère's own firmware is built the same way, from `examples/jwks/app` (plus `tests/e2e/app` for the tests).

## Modules

- [x] `crypto`: `crypto.subtle` verification (RS256, ES256), SHA-2 digests, `crypto.getRandomValues`
- [x] `fetch`: HTTP and HTTPS (HTTPS needs a CA bundle, which boards don't have yet)
- [x] `URL`: `URL` and `URLSearchParams`
- [x] Server-side WebSockets the Workers way (`WebSocketPair`), with RFC 6455 framing, keepalive and a fuzzed frame parser

The full list of what an app can use is in [`AGENTS.md`](AGENTS.md).

## Supported boards

- [x] Linux simulator: for development, the test suite and CI ([guide](portable/linux/AGENTS.md))
- [x] NXP FRDM-K64F ([spec](https://www.nxp.com/design/design-center/development-boards-and-designs/FRDM-K64F), [guide](portable/frdm-k64f/AGENTS.md)): Cortex-M4F at 120 MHz, 256 KB SRAM, Ethernet; JerryScript; the full test suite passes on hardware
- [ ] ST NUCLEO-H5E5ZJ ([spec](https://www.st.com/en/evaluation-tools/nucleo-h5e5zj.html)): Cortex-M33 at 250 MHz, STM32H5E5

A board is listed as supported once it passes the same test suite and benchmark on hardware ([PORTING.md](PORTING.md)).

## Apps

- [isere-ha.mr](https://github.com/jeeyo/isere-ha.mr): ha.mr's link compressor on an FRDM-K64F, a URL shortener with no database, live at [jeee.you/ha.mr](https://jeee.you/ha.mr)
- [isere-doom-worker](https://github.com/jeeyo/isere-doom-worker): multiplayer Doom's WebSocket message router on an FRDM-K64F

## More

- [tools/README.md](tools/README.md): building, running, the test suite and the validation loops
- [BENCHMARK.md](BENCHMARK.md): benchmark results
- [PORTING.md](PORTING.md): porting isère to a new platform, including the FreeRTOS configuration

## Acknowledgment

Special thanks to

- [maxnet](https://github.com/maxnet/pico-webserver/) for the TinyUSB RNDIS to lwIP glue for the Raspberry Pi Pico
- [libuv](https://github.com/libuv/libuv) for [src/internals/uv_poll.c](src/internals/uv_poll.c)
- [picohttpparser](https://github.com/h2o/picohttpparser), whose stateless design the HTTP parser follows
- [librdkafka](https://github.com/confluentinc/librdkafka) for OpenTelemetry nanopb encoding
