# Benchmark

On the boards, the cost depends on what the request does. The FRDM-K64F serves **175 simple requests/s** at four connections. The Pico 2 with JerryScript serves **45 requests/s** through USB Ethernet in the USB scheduling benchmark. With cached RS256 verification, the boards are much closer at **19 and 17 requests/s**, respectively. On Linux loopback, the same handlers run in the thousands of requests per second.

These are measurements from different setups. The Pico 2 used a wired macOS bridge for both the ten-second engine comparison and the earlier five-second USB scheduling runs. The FRDM-K64F and Linux headline runs used 50-second cells. The K64F client reached the board over Wi-Fi, and the Linux client ran in the same Ubuntu arm64 container as the server.

## Pico 2: QuickJS and JerryScript

Both engines ran the same JWKS app with a [small benchmark overlay](tests/benchmark/app/index.js) that adds the greeting at `/`. We used the same 150 MHz Pico 2 and wired macOS bridge for both, with four keep-alive connections and one ten-second run per workload. The built-in endpoint skips JavaScript. Cached verification checks an RS256 signature on every request using a key fetched before measurement.

| Workload | JerryScript req/s | QuickJS req/s | JerryScript p50 / p99 | QuickJS p50 / p99 |
|---|---:|---:|---:|---:|
| Built-in version endpoint | 76 | 76 | 39.6 / 99.5 ms | 39.4 / 99.8 ms |
| Hello | 47 | 55 | 64.2 / 156.4 ms | 54.6 / 117.3 ms |
| Cached RS256 verification | 17 | 20 | 183.7 / 416.1 ms | 153.9 / 299.5 ms |
| Mixed traffic | 39 | 44 | 95.2 / 253.8 ms | 81.8 / 200.1 ms |

Both engines completed these workloads without HTTP errors or engine restarts. QuickJS served about 17% more greetings and trimmed cached verification p99 from **416 ms to 299 ms**. The built-in endpoint stayed at **76 req/s** with either engine.

The lowest reported free heap was **285 KiB with JerryScript** and **166 KiB with QuickJS**. Peak HTTP task stack use was **5.3 KiB of 28 KiB** for JerryScript and **17.1 KiB of 36 KiB** for QuickJS. The firmware binaries were **761 KiB** and **1,081 KiB**, respectively. The full end-to-end test overlay made the QuickJS build run out of memory while verifying a token, so these results apply to the smaller benchmark app.

## Pico 2: waking USB on demand

The RP2350 ran at 150 MHz with JerryScript, a 128 KiB JS arena, and TinyUSB CDC-NCM at USB full speed. Both firmware builds ran the JWKS example with the end-to-end test app overlaid. Each connection carried one request at a time over keep-alive.

| Workload | 1 conn, req/s | 4 conns, req/s | 4 conns, p50 | 4 conns, p99 |
|---|---:|---:|---:|---:|
| Built-in version endpoint | 66 → 71 | 80 → 76 | 39.4 ms | 99.8 ms |
| Hello | 39 → 44 | 42 → 45 | 66.5 ms | 140.9 ms |
| Cached RS256 verification | 15 → 17 | 16 → 17 | 184.8 ms | 418.4 ms |
| Mixed traffic | 33 → 36 | 36 → 38 | 94.4 ms | 271.1 ms |

The arrows compare the 1 ms polling build with the build that wakes the USB task on controller events and queued output. Latencies are from the latter. Both runs had zero HTTP errors across all eight cells. Hello improved in these short runs, while the four-connection built-in endpoint slowed slightly. The idle CPU samples varied too much to establish a saving.

The lowest reported free heap was **283 KiB** in both benchmarks and **162 KiB** in the optimized end-to-end suite. The HTTP task used up to **16.75 KiB** of its 28 KiB stack. OpenOCD detected both cores while all 15 HTTP probes sent before, during, and after the attach returned 200. Both JerryScript USB scheduling builds had the same full-suite result: 142 passed, seven failed, and one skipped. The failures covered TLS fixture trust, handler deadlines, the 64 KiB response case, and CPU timing calibration. Recovery from an OpenOCD warm reset remains open. The firmware rebooted and waited for the USB network interface, while macOS kept the previous USB device entry. A targeted USB reset from macOS caused re-enumeration and restored HTTP on the existing bridge.

## FRDM-K64F: CPU cost and steady memory

The Cortex-M4F ran at 120 MHz with JerryScript, a 96 KiB JS arena, and on-board 100 Mbit/s Ethernet. At four connections, hello reached **175 req/s** with a 22.5 ms median. Cached verification reached **19 req/s** at 160.6 ms, and the mix reached **74 req/s** at 59.1 ms.

Moving request preparation into C reduced hello CPU time from **8.42 to 4.98 ms** and cached verification from **90.85 to 52.53 ms**. Throughput rose from **110 to 175 req/s** and **11 to 19 req/s**, respectively. C prepares the request headers and URL, and JerryScript uses native byte-decoding functions.

A 20-minute mixed soak at two connections served **79,273 requests at 66 req/s** with zero errors and zero engine restarts. Free heap settled at about **99 KiB**.

### Postgres: connection reuse dominates

On the K64F, a single query on a fresh TLS connection took **1.59 s** versus **49 ms** on a parked connection. SCRAM consumed about 744 ms and the TLS handshake about 800 ms. A 30-second run on a parked connection completed 492 queries with zero errors. These are historical Postgres measurements.

## Linux: the engine becomes visible

The server and client ran in the same Ubuntu 24.04 arm64 container on an Apple-silicon Mac. At four keep-alive connections:

| Workload | QuickJS req/s | QuickJS p50 | JerryScript req/s | JerryScript p50 |
|---|---:|---:|---:|---:|
| Hello | 116,331 | 0.031 ms | 21,870 | 0.137 ms |
| Cached RS256 verification | 11,973 | 0.250 ms | 6,816 | 0.447 ms |
| Uncached RS256 verification | 5,918 | 0.170 ms | 1,348 | 0.627 ms |
| Mixed traffic | 39,525 | 0.106 ms | 22,650 | 0.174 ms |

The uncached case fetches JWKS through the server's own loopback path. In that case JerryScript restarted once and returned one HTTP 500 in each 50-second cell. The regression predates the C request path changes. Opening a new connection for every hello lowered single-connection QuickJS throughput from **19,535 to 13,507 req/s**. Median startup to the first client request was **4.9 ms** on QuickJS and **4.0 ms** on JerryScript.

## Reproduce

The mix rotates through hello, verification, a static JWKS file, the built-in version endpoint, and a 404. The benchmark reports client-side throughput and latency, per-request allocations and CPU time from `Server-Timing`, and free heap from `/__metrics`.

```sh
# Use the Pico's current DHCP lease. Build once per engine in separate directories.
PICO_URL=http://10.0.0.50:8080
for engine in jerryscript quickjs; do
  cmake -S . -B "build-pico2-$engine" -DISERE_BOARD=pico2 -DISERE_JS_ENGINE="$engine" \
    '-DISERE_APP_DIRS=examples/jwks/app;tests/benchmark/app'
  cmake --build "build-pico2-$engine" -j
done

# After flashing each ELF, confirm the engine and run the same workloads.
curl -fsS "$PICO_URL/__version"
node tools/bench.mjs --url "$PICO_URL" \
  --duration 10 --conns 4 --scenarios builtin,hello,jwks-hit,mix

# The earlier USB scheduling runs used the test overlay and both JerryScript builds.
node tools/bench.mjs --url "$PICO_URL" \
  --duration 5 --conns '1 4' --scenarios builtin,hello,jwks-hit,mix

node tools/bench.mjs --url "${K64F_URL:?Set K64F_URL to the board URL}"

# Inside the Linux development container
node tools/bench.mjs --build quickjs=build-linux-quickjs --build jerryscript=build-linux-jerryscript
node tools/startup.mjs --build quickjs=build-linux-quickjs --build jerryscript=build-linux-jerryscript
```

See the [previous benchmark tables](https://github.com/jeeyo/isere/blob/450dc04/BENCHMARK.md) for the full K64F, Linux, and Postgres measurements.
