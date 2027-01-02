# Benchmark

## Test setup

All builds used the same JWKS example with a [small overlay](tests/benchmark/app/index.js) that adds the empty response and a hello handler. The benchmark client was on the same Mac for all runs.

- **Linux** ran both engines in an Ubuntu 24.04 arm64 container, with the client using loopback in the same container.
- **FRDM-K64F** ran JerryScript on a 120 MHz Cortex-M4F with onboard Ethernet. The Mac reached it through a tunnel interface.
- **Pico 2** ran both engines on a 150 MHz RP2350, through USB full-speed CDC-NCM and a wired macOS bridge.

The empty endpoint (`GET /__bench/empty`) runs a JavaScript handler that returns HTTP 204 with no body. Hello returns a short text response. Cached RS256 verifies a signed token on each request with a warmed key cache. Uncached RS256 refetches the JWKS over loopback for each request on Linux.

## Application workloads

Latency is in milliseconds and includes the network round trip. Each row is one run with four keep-alive connections and one request in flight per connection. Linux and FRDM-K64F ran for ten seconds per row, and Pico 2 ran for eight seconds with UART metrics logging off. Across the 17 runs shown, there were zero HTTP errors or engine restarts.

### Linux

| Workload | Engine | req/s | p50 (ms) | p75 (ms) | p99 (ms) | avg (ms) | min (ms) | max (ms) |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Empty endpoint | QuickJS | 155,772 | 0.024 | 0.024 | 0.045 | 0.025 | 0.011 | 9.598 |
| Empty endpoint | JerryScript | 42,122 | 0.091 | 0.111 | 0.147 | 0.094 | 0.028 | 7.140 |
| Hello | QuickJS | 127,069 | 0.026 | 0.041 | 0.058 | 0.031 | 0.012 | 9.945 |
| Hello | JerryScript | 34,677 | 0.095 | 0.163 | 0.216 | 0.115 | 0.028 | 5.847 |
| Cached RS256 | QuickJS | 12,085 | 0.270 | 0.479 | 0.517 | 0.330 | 0.083 | 3.273 |
| Cached RS256 | JerryScript | 7,103 | 0.425 | 0.836 | 0.853 | 0.562 | 0.149 | 1.694 |
| Uncached RS256 | QuickJS | 6,322 | 0.160 | 0.163 | 0.184 | 0.632 | 0.118 | 5,001.861 |
| Uncached RS256 | JerryScript | 1,845 | 0.526 | 0.632 | 0.812 | 2.166 | 0.269 | 5,004.936 |

Both Linux engines saw an uncached verification request take about five seconds, even though p99 stayed below 1 ms.

### FRDM-K64F

| Workload | Engine | req/s | p50 (ms) | p75 (ms) | p99 (ms) | avg (ms) | min (ms) | max (ms) |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Empty endpoint | JerryScript | 235 | 12.859 | 25.356 | 26.629 | 16.998 | 6.447 | 35.287 |
| Hello | JerryScript | 182 | 17.418 | 32.707 | 34.074 | 21.910 | 8.209 | 47.228 |
| Cached RS256 | JerryScript | 18 | 164.626 | 328.487 | 331.362 | 217.578 | 64.444 | 333.723 |

### Pico 2

| Workload | Engine | req/s | p50 (ms) | p75 (ms) | p99 (ms) | avg (ms) | min (ms) | max (ms) |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Empty endpoint | JerryScript | 134 | 22.518 | 44.331 | 46.005 | 29.800 | 13.241 | 46.913 |
| Empty endpoint | QuickJS | 176 | 17.128 | 33.848 | 35.094 | 22.739 | 11.529 | 36.091 |
| Hello | JerryScript | 110 | 27.407 | 54.170 | 55.978 | 36.358 | 13.990 | 56.614 |
| Hello | QuickJS | 149 | 20.153 | 39.857 | 41.365 | 26.773 | 13.551 | 47.132 |
| Cached RS256 | JerryScript | 23 | 133.893 | 265.099 | 268.520 | 176.202 | 51.368 | 269.324 |
| Cached RS256 | QuickJS | 28 | 107.406 | 213.756 | 215.825 | 142.031 | 42.927 | 216.736 |

## Tuning and earlier experiments

### Pico 2: request logging and USB priority

In the earlier Pico 2 build, each response waited for its request metrics line to go out over the blocking 115200-baud UART. For the off run, we disabled only those records with `ISERE_NDJSON=0` and kept the compiler settings, HTTP metrics, and other UART logs the same.

| Keep-alive connections | UART request logging, req/s | UART request logging off, req/s |
| ---: | ---: | ---: |
| 1 | 47 | 124 |
| 2 | 48 | 132 |
| 4 | 48 | 133 |

At four connections, the empty endpoint's p50 fell from 62.1 to 22.9 ms and p99 fell from 152.8 to 46.7 ms. The original throughput plateau was already present at one connection. The current Pico 2 build enables UART telemetry only with `-DCMAKE_BUILD_TYPE=Debug`, which also optimizes less. Use another build type for benchmarks.

With logs off, temporary QuickJS firmware timed the USB path during the empty benchmark. Four-second windows averaged about 0.10–0.12 ms from TX enqueue to the TinyUSB copy callback and 0.42–0.45 ms from USB transfer submission to its completion callback. Raising the USB task priority from 3 to 5 moved four-connection throughput from 176 to 180 req/s in one run per setting. Both timing builds used the same instrumentation and kept HTTP metrics enabled.

We also tested the compiler and HTTP metrics switches. These are eight-second runs on the same board with four keep-alive connections and UART request logging off.

| QuickJS build | Empty req/s | Hello req/s | Cached RS256 req/s |
| --- | ---: | ---: | ---: |
| Default (-O2), metrics on | 176 | 149 | 28 |
| Release (-O3), metrics on | 170 | 145 | 27 |
| Default (-O2), metrics off | 190 | 160 | 28 |

Configure with `CFLAGS=-DISERE_METRICS=0` to test the build without request accounting. Release grew the benchmark binary from 1,081 to 1,237 KiB.

For the soak, the standard QuickJS build rotated through hello, cached verification, static JWKS, the version endpoint, and an expected 404. It completed **5,724 mixed requests** over 60 seconds at **95 req/s**, with zero errors or engine restarts. The lowest reported free heap was **157 KiB**, and HTTP task stack use peaked at **17.1 KiB** of 36 KiB.

### Pico 2: waking USB on demand

Switching from 1 ms polling to waking the USB task on controller events and queued output moved four-connection JerryScript hello from 42 to 45 req/s in five-second runs. Idle CPU samples varied too much to establish a saving.

### Pico 2 hardware validation

The JerryScript end-to-end suite passed 149 tests with one expected skip on the wired macOS bridge. It exercised inbound HTTP, outbound TCP and TLS, deadline handling, and WebSockets. The test build used an embedded test CA, a local SNTP source, and a two-second handler deadline. See the [hardware suite setup](portable/pico2/AGENTS.md#run-the-full-hardware-suite).

A 64 KiB response built with `String.prototype.repeat()` used to need a second 64 KiB buffer during string creation. JerryScript now writes large repeated strings directly into their final buffer. The Pico 2 also reserves a 176 KiB JerryScript arena, up from 128 KiB. The full suite's minimum reported free C heap was 67 KiB.

QuickJS completed the smaller benchmark app. With the full end-to-end app, it passed 82 tests, failed 66, and skipped two. The first failures were HTTP 500 responses during crypto and JWT tests. Larger HTTP requests and WebSocket tests subsequently failed as well.

The cause was memory. A 32-bit Arm Linux build (run with `qemu-arm`) fails the same way when its heap is limited to 400 KB. At rest the full app held 342 KB there: QuickJS's half-empty 4 KiB arenas and the source text of functions took about 100 KB of it. With the board's settings since then (1 KiB arenas, no source text, garbage collected earlier) it holds 234 KB, and the suite passes with a 420 KB heap. From 400 KB down to 340 KB only the 64 KiB response fails, with a 503: it is in memory twice while it is sent. The board behaves as the model said: with these settings the suite passes 147 tests with three skips, and the third skip is the 64 KiB response, which answers 503.

Running the suite also showed a fault after JerryScript ran out of heap. isère started the replacement engine before freeing the old one, and a Pico 2 has no room for both. Requests could then take pieces of the freed memory, and in one run no engine fitted again, with 432 KB free: every handler answered 500 until a reset. isère now tries again as soon as the old engine is freed. In a counted run, all four restarts needed that second try and all four succeeded.

Other checks on the board: after each of three SWD resets, HTTP was back on the macOS bridge in about 32 seconds without replugging the cable. The storage probe recovered a whole record, at least as new as the last one synced, after 15 of 15 resets at random moments while it was writing, and so did the FRDM-K64F. In a cluster with two Linux processes, the Pico 2 led and ran crons, and voted again after a reset while leading, after its storage was erased, and after changing to the QuickJS firmware. No minute was missed or ran twice over six minutes.

### FRDM-K64F: CPU cost and steady memory

Moving request preparation into C lowered hello CPU time from 8.42 to 4.98 ms and raised throughput from 110 to 175 req/s in the earlier setup. A 20-minute mixed soak served 79,273 requests with zero HTTP errors or engine restarts. Free heap settled at about 99 KiB.

### Postgres: connection reuse dominates

On the FRDM-K64F, a single query on a fresh TLS connection took 1.59 s versus 49 ms on a parked connection. A 30-second run on a parked connection completed 492 queries with zero errors.

## Reproduce

Configure a separate build directory for each board and engine. Use `linux`, `frdm-k64f`, or `pico2` as the board. Use JerryScript on the FRDM-K64F. For the embedded boards, follow their [FRDM-K64F](portable/frdm-k64f/AGENTS.md) or [Pico 2](portable/pico2/AGENTS.md) build and flash guides.

```sh
BOARD=pico2
ENGINE=quickjs
cmake -S . -B "build-${BOARD}-${ENGINE}" -DISERE_BOARD="$BOARD" -DISERE_JS_ENGINE="$ENGINE" \
  '-DISERE_APP_DIRS=examples/jwks/app;tests/benchmark/app'
cmake --build "build-${BOARD}-${ENGINE}" -j

# After flashing, set BOARD_URL to the board's HTTP address. Use 10 seconds on FRDM-K64F.
node tools/bench.mjs --url "$BOARD_URL" --duration 8 --conns 4 \
  --scenarios empty,hello,jwks-hit

# Inside the Linux development container, after building both engines.
node tools/bench.mjs --build quickjs=build-linux-quickjs --build jerryscript=build-linux-jerryscript \
  --duration 10 --conns 4 --scenarios empty,hello,jwks-hit,jwks-miss --overhead 0

# Optional soak pass over the mixed workload.
node tools/bench.mjs --url "$BOARD_URL" --duration 60 --conns 4 --scenarios mix
```

The runner also records per-request CPU and allocation data from `Server-Timing` and free heap from `/__metrics`. Use `--json` or `--md` to save the output.
