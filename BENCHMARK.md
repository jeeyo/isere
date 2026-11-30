# Benchmark

Two platforms, measured the same way with [`tools/bench.mjs`](tools/bench.mjs): the **NXP FRDM-K64F** (JerryScript; the hardware isère is for) and the **Linux** build (both engines; development and CI). Each cell is 50 s with one request in flight per connection, over keep-alive. Every run had no errors and no engine restarts.

| Scenario | Each request |
|---|---|
| hello | `GET /`: the smallest JS handler |
| jwks-hit | `GET /verify` with an RS256 token, JWKS cached |
| jwks-miss | the same with `jwks_ttl_ms: 0`, so the JWKS is fetched from the server itself over loopback first (Linux only: a board can't take the config change) |
| mix | in turn: `/`, `/verify`, `/.well-known/jwks.json` (static), `/__version`, a 404 |

## FRDM-K64F

- **Board:** Cortex-M4F at 120 MHz, FreeRTOS `ARM_CM4F`, lwIP 2.2.1 over the on-board 100 Mbit/s Ethernet, `RelWithDebInfo` with GCC 14.2.
- **Memory:** 217 KB of heap, of which JerryScript's arena takes 96 KB; 4 connections; a per-request NDJSON line on the UART.
- **Client:** a Mac on Wi-Fi to the same LAN (ping 3–5 ms).

| scenario | conns | req/s | p50 | p99 | CPU/req | alloc/req | peak heap | heap Δ/req after GC | min free heap |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| hello | 1 | 106 | 7.76 ms | 39.66 ms | 2.99 ms | 296 B | 105 KB | 0.000 B | 94 KB |
| hello | 2 | 219 | 8.14 ms | 23.29 ms | 3.05 ms | 296 B | 106 KB | 0.000 B | 94 KB |
| hello | 4 | 263 | 15.08 ms | 23.77 ms | 3.08 ms | 296 B | 109 KB | 0.000 B | 94 KB |
| jwks-hit | 1 | 10 | 95.5 ms | 99.7 ms | 89.9 ms | 8087 B | 111 KB | 0.000 B | 94 KB |
| jwks-hit | 2 | 11 | 181.7 ms | 204.4 ms | 90.1 ms | 8087 B | 113 KB | 0.000 B | 94 KB |
| jwks-hit | 4 | 11 | 273.1 ms | 547.5 ms | 90.1 ms | 8087 B | 116 KB | 0.000 B | 92 KB |
| mix | 1 | 42 | 6.18 ms | 98.3 ms | 18.5 ms | 1900 B | 111 KB | 0.000 B | 92 KB |
| mix | 2 | 48 | 7.44 ms | 183.1 ms | 18.6 ms | 2047 B | 113 KB | 0.000 B | 92 KB |
| mix | 4 | 51 | 93.0 ms | 278.1 ms | 18.6 ms | 2071 B | 118 KB | 0.013 B | 89 KB |

- **The board is CPU-bound.** A JS hello costs 3 ms of CPU and an RS256 verification 90 ms, at every concurrency level, so throughput tops out at about 330 hellos or 11 verifications a second and more connections only queue.
- **Memory stays flat.** In a 20-minute soak (mix at 2 connections) free heap held at 99,868 bytes from the second minute on and its lowest mark (91,603) never moved; JerryScript's heap stayed between 25.8 and 32.5 KB.
- **No GC pauses.** JerryScript collects every 3 KB of growth (1/32 of the arena), so nearly every request collects a little: 1,500 hellos took 3.48 ms of CPU at p50 and 3.55 ms at p99; 400 verifications 90.85 ms and 91.2 ms.
- **The client-side tail is the Wi-Fi.** A hello's p99 at one connection (13–40 ms across runs) comes from Wi-Fi delay bursts that also show when pinging the router; the board's own wall time stays at 3.5 ms. A second run of the whole matrix matched the first to within 0.3% of CPU per request.
- `/__version`, which runs no JS, answers in 4.4 ms over keep-alive: about one Wi-Fi round trip.

To reproduce: `node tools/bench.mjs --url http://<board ip>:8080` against a board running isère's firmware (`tools/hil.sh` builds and flashes it).

## Linux

- **Host:** Apple-silicon Mac, Docker (colima, 6 vCPUs, 8 GB), Ubuntu 24.04 aarch64 (`tools/linux.Dockerfile`), commit `281f738`.
- **Server:** `RelWithDebInfo`, defaults (16 MB heap budget, 12 connections, 100 Hz tick), `ISERE_NDJSON=0`, a fresh server per cell.
- **Client:** `tools/bench.mjs` in the same container.

### QuickJS

| scenario | conns | req/s | p50 | p99 | CPU/req | alloc/req | peak heap | net/req | heap Δ/req after GC | min free heap |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| hello | 1 | 16301 | 0.059 ms | 0.132 ms | 8.4 µs | 4296 B | 367 KB | 4296.0 B | 0.000 B | 15988 KB |
| hello | 2 | 38282 | 0.057 ms | 0.117 ms | 6.4 µs | 4296 B | 368 KB | 4296.0 B | 0.000 B | 15988 KB |
| hello | 4 | 97886 | 0.031 ms | 0.171 ms | 4.7 µs | 4296 B | 370 KB | 4296.0 B | 0.000 B | 15988 KB |
| jwks-hit | 1 | 5276 | 0.181 ms | 0.301 ms | 127.0 µs | 93120 B | 419 KB | 256.0 B | 0.000 B | 15957 KB |
| jwks-hit | 2 | 7644 | 0.250 ms | 0.420 ms | 120.8 µs | 93120 B | 424 KB | 256.0 B | 0.000 B | 15954 KB |
| jwks-hit | 4 | 7629 | 0.401 ms | 0.979 ms | 121.9 µs | 93120 B | 443 KB | 256.0 B | 0.000 B | 15938 KB |
| jwks-miss | 1 | 4334 | 0.221 ms | 0.341 ms | 158.1 µs | 100833 B | 426 KB | 3044.0 B | 0.000 B | 15957 KB |
| jwks-miss | 2 | 4323 | 0.221 ms | 0.347 ms | 158.2 µs | 98391 B | 432 KB | 3043.9 B | 0.000 B | 15950 KB |
| jwks-miss | 4 | 4312 | 0.222 ms | 0.341 ms | 158.8 µs | 96745 B | 457 KB | 3043.8 B | -0.018 B | 15927 KB |
| mix | 1 | 12194 | 0.057 ms | 0.216 ms | 27.4 µs | 18675 B | 419 KB | 102.4 B | 0.000 B | 15958 KB |
| mix | 2 | 20487 | 0.054 ms | 0.314 ms | 27.0 µs | 18675 B | 424 KB | 102.4 B | 0.000 B | 15954 KB |
| mix | 4 | 28056 | 0.146 ms | 0.450 ms | 25.6 µs | 18675 B | 427 KB | 102.4 B | 0.000 B | 15954 KB |

Metrics cost: 125,890 req/s with, 130,333 without (3.4%).

### JerryScript

| scenario | conns | req/s | p50 | p99 | CPU/req | alloc/req | peak heap | net/req | heap Δ/req after GC | min free heap |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| hello | 1 | 14423 | 0.068 ms | 0.097 ms | 18.2 µs | 1267 B | 542 KB | 280.0 B | 0.000 B | 15809 KB |
| hello | 2 | 28334 | 0.067 ms | 0.106 ms | 18.0 µs | 1267 B | 543 KB | 280.0 B | 0.000 B | 15809 KB |
| hello | 4 | 49291 | 0.074 ms | 0.143 ms | 15.3 µs | 1267 B | 546 KB | 280.0 B | 0.000 B | 15809 KB |
| jwks-hit | 1 | 3009 | 0.327 ms | 0.400 ms | 276.5 µs | 8138 B | 548 KB | 280.0 B | 0.000 B | 15809 KB |
| jwks-hit | 2 | 3632 | 0.545 ms | 0.641 ms | 266.6 µs | 8138 B | 550 KB | 280.0 B | 0.000 B | 15809 KB |
| jwks-hit | 4 | 3483 | 0.868 ms | 1.984 ms | 278.0 µs | 8138 B | 553 KB | 280.0 B | 0.000 B | 15809 KB |
| jwks-miss | 1 | 1030 | 0.941 ms | 1.686 ms | 899.1 µs | 14450 B | 551 KB | 2364.3 B | 0.000 B | 15809 KB |
| jwks-miss | 2 | 1012 | 0.940 ms | 1.800 ms | 909.6 µs | 14453 B | 554 KB | 2363.5 B | 0.000 B | 15809 KB |
| jwks-miss | 4 | 1012 | 0.959 ms | 1.760 ms | 911.3 µs | 14447 B | 558 KB | 2363.0 B | 0.000 B | 15809 KB |
| mix | 1 | 8712 | 0.055 ms | 0.398 ms | 61.7 µs | 1909 B | 548 KB | 112.0 B | 0.000 B | 15809 KB |
| mix | 2 | 12542 | 0.051 ms | 0.631 ms | 59.9 µs | 1909 B | 550 KB | 112.0 B | 0.000 B | 15809 KB |
| mix | 4 | 14784 | 0.307 ms | 0.916 ms | 59.3 µs | 1909 B | 553 KB | 112.4 B | 0.000 B | 15809 KB |

Metrics cost: 48,898 req/s with, 48,524 without (within noise).

### A new connection for every request

For clients that can't keep a connection open, such as devices that wake, post and sleep (`tools/bench.mjs --close`). `builtin` is `/__version`, which runs no JS, so it measures connection handling alone. Not yet measured on the FRDM-K64F.

| scenario | conns | QuickJS req/s | p50 | p99 | JerryScript req/s | p50 | p99 |
|---|---:|---:|---:|---:|---:|---:|---:|
| builtin | 1 | 14727 | 0.066 ms | 0.107 ms | 14936 | 0.066 ms | 0.100 ms |
| builtin | 4 | 26330 | 0.145 ms | 0.278 ms | 28475 | 0.137 ms | 0.215 ms |
| hello | 1 | 11830 | 0.080 ms | 0.147 ms | 11244 | 0.085 ms | 0.125 ms |
| hello | 4 | 26732 | 0.137 ms | 0.330 ms | 31211 | 0.119 ms | 0.246 ms |

Against keep-alive, a new connection per request costs a hello about a quarter of its throughput at one connection (11.8k vs 16.3k req/s on QuickJS); the engine's own cost per request is unchanged.

### Startup

| engine | boot to first request (inside / client) | boot phases µs (runtime, context, prelude, module) | per-request call | p50 latency |
|---|---|---|---:|---:|
| quickjs | 6.32 ms / 9.1 ms | 105 / 409 / 636 / 1950 | 10 µs | 197 µs |
| jerryscript | 6.06 ms / 7.2 ms | 370 / 1 / 679 / 1363 | 21 µs | 139 µs |

Boot is measured from `main()` (inside) and from spawning the process (client), and includes compiling every module of the app; all of it is paid once, and a request only pays the call.

To reproduce:

```sh
docker run --rm -v "$PWD":/app -w /app isere-linux node tools/bench.mjs \
  --build quickjs=build-linux-quickjs --build jerryscript=build-linux-jerryscript
docker run --rm -v "$PWD":/app -w /app isere-linux node tools/startup.mjs \
  --build quickjs=build-linux-quickjs --build jerryscript=build-linux-jerryscript
```

## Reading the tables

| Column | Source |
|---|---|
| req/s, p50, p99 | the client, end to end |
| CPU/req, alloc/req, peak heap, net/req | each response's `Server-Timing` header, averaged (peak: the highest) |
| heap Δ/req after GC | `/__metrics?gc=1` before and after the cell, divided by its requests: memory the server keeps |
| min free heap | `/__metrics`: the lowest free heap during the cell, of 217 KB on the FRDM-K64F and of the 16 MB budget on Linux |

- **net/req** is taken when the response is written, so it includes garbage the next collection frees; **heap Δ/req after GC** is what stays.
- JerryScript's alloc and net figures are its arena's growth during the request plus ArrayBuffer storage; allocations freed within one stretch of work don't show.
- At one connection, throughput is bound by the client's round trip more than by the server.
- **Metrics cost** is `/` at 4 connections with `ISERE_METRICS=1` and `=0`, alternated twice.
