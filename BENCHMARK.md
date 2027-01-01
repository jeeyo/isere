# Benchmark

## Empty endpoint

`GET /__bench/empty` invokes a JavaScript handler that returns HTTP 204 with no body. This measures the round trip through HTTP parsing, JavaScript dispatch, response headers, and the network.

All latency columns are in milliseconds. Each row is one ten-second run with four keep-alive connections and one request in flight per connection. Min and max are individual observed requests.

| Platform | Engine | req/s | p50 | p75 | p99 | avg | min | max |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Linux | QuickJS | 155,772 | 0.024 | 0.024 | 0.045 | 0.025 | 0.011 | 9.598 |
| Linux | JerryScript | 42,122 | 0.091 | 0.111 | 0.147 | 0.094 | 0.028 | 7.140 |
| FRDM-K64F | JerryScript | 235 | 12.859 | 25.356 | 26.629 | 16.998 | 6.447 | 35.287 |
| Pico 2 | JerryScript | 48 | 62.336 | 122.405 | 152.182 | 82.708 | 27.191 | 154.231 |
| Pico 2 | QuickJS | 53 | 56.064 | 111.013 | 138.642 | 74.811 | 24.765 | 139.967 |

On the Pico 2, the empty endpoint and hello were within 2 ms of each other at p50 on both engines. These round trips include the device's network path, which differs across platforms.

## Test setup

All builds used the same JWKS example with a [small overlay](tests/benchmark/app/index.js) that adds the empty response and a hello handler. The benchmark client was on the same Mac for all runs.

- **Linux** ran both engines in an Ubuntu 24.04 arm64 container, with the client using loopback in the same container.
- **FRDM-K64F** ran JerryScript on a 120 MHz Cortex-M4F with onboard Ethernet. The Mac reached it through a tunnel interface.
- **Pico 2** ran both engines on a 150 MHz RP2350, through USB full-speed CDC-NCM and a wired macOS bridge.

The built-in version endpoint bypasses JavaScript. Hello returns a short text response. Cached RS256 verifies a signed token on each request with a warmed key cache. Uncached RS256 refetches the JWKS over loopback for each request on Linux. Mixed traffic rotates through hello, cached verification, a static JWKS file, the version endpoint, and an expected 404.

## Application workloads

Latency is in milliseconds. The settings match the empty-endpoint runs. Across all 27 rows, there were zero HTTP errors or engine restarts.

### Linux

| Workload | Engine | req/s | p50 | p75 | p99 | avg | min | max |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Built-in version | QuickJS | 108,897 | 0.032 | 0.046 | 0.063 | 0.036 | 0.007 | 12.247 |
| Built-in version | JerryScript | 110,192 | 0.029 | 0.047 | 0.064 | 0.036 | 0.007 | 19.138 |
| Hello | QuickJS | 127,069 | 0.026 | 0.041 | 0.058 | 0.031 | 0.012 | 9.945 |
| Hello | JerryScript | 34,677 | 0.095 | 0.163 | 0.216 | 0.115 | 0.028 | 5.847 |
| Cached RS256 | QuickJS | 12,085 | 0.270 | 0.479 | 0.517 | 0.330 | 0.083 | 3.273 |
| Cached RS256 | JerryScript | 7,103 | 0.425 | 0.836 | 0.853 | 0.562 | 0.149 | 1.694 |
| Mixed traffic | QuickJS | 41,970 | 0.102 | 0.121 | 0.273 | 0.095 | 0.008 | 7.550 |
| Mixed traffic | JerryScript | 22,507 | 0.170 | 0.228 | 0.517 | 0.177 | 0.007 | 4.220 |
| Uncached RS256 | QuickJS | 6,322 | 0.160 | 0.163 | 0.184 | 0.632 | 0.118 | 5,001.861 |
| Uncached RS256 | JerryScript | 1,845 | 0.526 | 0.632 | 0.812 | 2.166 | 0.269 | 5,004.936 |

Both Linux engines saw an uncached verification request take about five seconds, even though p99 stayed below 1 ms.

### FRDM-K64F

| Workload | Engine | req/s | p50 | p75 | p99 | avg | min | max |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Built-in version | JerryScript | 1,319 | 2.929 | 3.084 | 6.044 | 3.028 | 1.331 | 13.014 |
| Hello | JerryScript | 182 | 17.418 | 32.707 | 34.074 | 21.910 | 8.209 | 47.228 |
| Cached RS256 | JerryScript | 18 | 164.626 | 328.487 | 331.362 | 217.578 | 64.444 | 333.723 |
| Mixed traffic | JerryScript | 74 | 58.976 | 69.077 | 175.637 | 53.723 | 2.216 | 229.423 |

### Pico 2

| Workload | Engine | req/s | p50 | p75 | p99 | avg | min | max |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Built-in version | JerryScript | 76 | 39.596 | 77.720 | 98.487 | 52.490 | 19.381 | 101.145 |
| Built-in version | QuickJS | 76 | 39.409 | 77.508 | 99.705 | 52.422 | 19.247 | 101.048 |
| Hello | JerryScript | 47 | 63.933 | 125.978 | 156.391 | 84.848 | 26.446 | 157.812 |
| Hello | QuickJS | 54 | 55.942 | 110.524 | 137.964 | 74.514 | 23.654 | 139.860 |
| Cached RS256 | JerryScript | 17 | 183.432 | 345.915 | 418.364 | 232.748 | 64.421 | 419.098 |
| Cached RS256 | QuickJS | 20 | 153.786 | 288.726 | 299.177 | 193.797 | 56.265 | 299.689 |
| Mixed traffic | JerryScript | 39 | 95.175 | 137.017 | 261.481 | 103.358 | 27.040 | 288.451 |
| Mixed traffic | QuickJS | 44 | 81.571 | 116.005 | 196.710 | 90.519 | 25.953 | 239.031 |

## Earlier experiments

### Pico 2: waking USB on demand

Switching from 1 ms polling to waking the USB task on controller events and queued output moved four-connection JerryScript hello from 42 to 45 req/s in five-second runs. Idle CPU samples varied too much to establish a saving. The full JerryScript hardware suite had 142 passes, seven failures, and one skip. The failures involved TLS fixture trust, handler deadlines, a 64 KiB response, and CPU timing calibration. The larger test app exhausted QuickJS heap during JWT verification.

### FRDM-K64F: CPU cost and steady memory

Moving request preparation into C lowered hello CPU time from 8.42 to 4.98 ms and raised throughput from 110 to 175 req/s in the earlier setup. A 20-minute mixed soak served 79,273 requests with zero HTTP errors or engine restarts. Free heap settled at about 99 KiB.

### Postgres: connection reuse dominates

On the FRDM-K64F, a single query on a fresh TLS connection took 1.59 s versus 49 ms on a parked connection. A 30-second run on a parked connection completed 492 queries with zero errors.

See the [previous benchmark](https://github.com/jeeyo/isere/blob/2daea16/BENCHMARK.md) for the earlier engine and USB scheduling comparisons, memory high-water marks, SWD reset behavior, and Linux startup results.

## Reproduce

Configure a separate build directory for each board and engine. Use `linux`, `frdm-k64f`, or `pico2` as the board. Use JerryScript on the FRDM-K64F. For the embedded boards, follow their [FRDM-K64F](portable/frdm-k64f/AGENTS.md) or [Pico 2](portable/pico2/AGENTS.md) build and flash guides.

```sh
BOARD=pico2
ENGINE=quickjs
cmake -S . -B "build-${BOARD}-${ENGINE}" -DISERE_BOARD="$BOARD" -DISERE_JS_ENGINE="$ENGINE" \
  '-DISERE_APP_DIRS=examples/jwks/app;tests/benchmark/app'
cmake --build "build-${BOARD}-${ENGINE}" -j

# After flashing, set BOARD_URL to the board's HTTP address.
node tools/bench.mjs --url "$BOARD_URL" --duration 10 --conns 4 \
  --scenarios empty,builtin,hello,jwks-hit,mix

# Inside the Linux development container, after building both engines.
node tools/bench.mjs --build quickjs=build-linux-quickjs --build jerryscript=build-linux-jerryscript \
  --duration 10 --conns 4 --scenarios empty,builtin,hello,jwks-hit,mix,jwks-miss --overhead 0
```

The runner also records per-request CPU and allocation data from `Server-Timing` and free heap from `/__metrics`. Use `--json` or `--md` to save the output.
