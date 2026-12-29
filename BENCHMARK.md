# Benchmark

Two platforms, measured the same way with [`tools/bench.mjs`](tools/bench.mjs): the **NXP FRDM-K64F** (JerryScript; the hardware isère is for) and the **Linux** build (both engines; development and CI). Each cell is 50 s with one request in flight per connection, over keep-alive. Every run had no errors and no engine restarts, except jwks-miss on JerryScript (Linux): one engine restart and one 500 per cell, which the commit before these changes shows too (see [Known issue](#known-issue)).

| Scenario | Each request |
|---|---|
| hello | `GET /`: the smallest JS handler |
| jwks-hit | `GET /verify` with an RS256 token, JWKS cached |
| jwks-miss | the same with `jwks_ttl_ms: 0`, so the JWKS is fetched from the server itself over loopback first (Linux only: a board can't take the config change) |
| mix | in turn: `/`, `/verify`, `/.well-known/jwks.json` (static), `/__version`, a 404 |

## FRDM-K64F

- **Board:** Cortex-M4F at 120 MHz, FreeRTOS `ARM_CM4F`, lwIP 2.2.1 over the on-board 100 Mbit/s Ethernet, `RelWithDebInfo` with GCC 14.2.
- **Memory:** 212,616 bytes of heap, of which JerryScript's arena takes 96 KB; 4 connections; a per-request NDJSON line on the UART.
- **App:** `examples/jwks/app` with `tests/e2e/app` laid over it, as `tools/hil.sh` builds it.
- **Client:** a Mac on Wi-Fi to the same LAN (ping 3.5–9 ms, 5.0 ms on average).

| scenario | conns | req/s | p50 | p99 | CPU/req | alloc/req | peak heap | heap Δ/req after GC | min free heap |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| hello | 1 | 90 | 10.98 ms | 17.75 ms | 4.87 ms | 1056 B | 104 KB | 0.000 B | 96 KB |
| hello | 2 | 160 | 12.32 ms | 20.03 ms | 4.94 ms | 1056 B | 106 KB | 0.000 B | 96 KB |
| hello | 4 | 175 | 22.46 ms | 36.47 ms | 4.98 ms | 1056 B | 108 KB | 0.000 B | 96 KB |
| jwks-hit | 1 | 17 | 59.2 ms | 64.9 ms | 52.3 ms | 8029 B | 110 KB | 0.000 B | 95 KB |
| jwks-hit | 2 | 19 | 106.7 ms | 113.1 ms | 52.5 ms | 8028 B | 112 KB | 0.000 B | 95 KB |
| jwks-hit | 4 | 19 | 160.6 ms | 324.0 ms | 52.5 ms | 8028 B | 115 KB | 0.000 B | 93 KB |
| mix | 1 | 51 | 9.90 ms | 64.5 ms | 12.96 ms | 2481 B | 110 KB | 0.000 B | 93 KB |
| mix | 2 | 68 | 13.05 ms | 109.4 ms | 12.66 ms | 2422 B | 112 KB | 0.000 B | 93 KB |
| mix | 4 | 74 | 59.1 ms | 171.9 ms | 12.51 ms | 2374 B | 117 KB | 0.009 B | 90 KB |

- **The board is CPU-bound.** A JS hello costs 4.9 ms of CPU and an RS256 verification 52 ms, at every concurrency level, so throughput tops out at about 200 hellos or 19 verifications a second and more connections only queue.
- **Memory stays flat.** In a 20-minute soak (mix at 2 connections, `/__metrics` every 30 s): 79,273 requests at 66 req/s, p50 12.0 ms, 0 errors and 0 engine restarts. Free heap held at 101,720 bytes from the second minute to the last, and its lowest mark (92,311) never moved; JerryScript's heap stayed between 57.4 and 61.6 KB.
- **GC adds a tail to the smallest handler.** JerryScript collects every 3 KB of growth (1/32 of the arena), so nearly every request collects a little: 1,500 hellos took 4.05 ms of CPU at p50 and 7.42 ms at p99; 400 verifications 54.55 ms and 54.71 ms.
- **The client-side tail is the Wi-Fi.** `/__version`, which runs no JS, answers in 5.7 ms at p50 and 10.0 ms at p99 over keep-alive: about one Wi-Fi round trip.

To reproduce: `node tools/bench.mjs --url http://<board ip>:8080` against a board running isère's firmware (`tools/hil.sh` builds and flashes it).

### What the request path in C changed

The same app and the commit before it (`8a45aa3`), on this board, a run apart:

| scenario | CPU/req before | after | req/s at 4 conns before | after |
|---|---:|---:|---:|---:|
| hello | 8.42 ms | 4.98 ms | 110 | 175 |
| jwks-hit | 90.85 ms | 52.53 ms | 11 | 19 |
| mix | 21.22 ms | 12.51 ms | 45 | 74 |

- The request reaches JS with its headers already lower-cased and merged, adopted as the `Headers` object rather than appended one by one and then copied by `new Request()`, and its body stays in C until the handler reads it.
- `new URL()` is split in C, and `searchParams`, `origin` and `href` are computed when read.
- `Uint8Array.fromBase64` and its siblings are C functions on JerryScript, which lacks them, so the JWT example decodes a 256-byte signature in C instead of a JS loop over `atob`'s output.
- They cost 736 bytes more of JerryScript's heap at boot (measured on Linux with the board's 96 KB arena and the old app).

### Postgres (`lib/postgres.js`)

The table was measured with the client's first version (`lib/pg.js`, before it took postgres.js's API); the current one has not been measured on the board. On Linux with JerryScript and a 96 KB heap, one-query handler and `isere:sockets` included, against that version and against today's API written wholly in JS:

| client | JS heap resident | JS heap in use after GC | JS time per query (median, two runs) |
|---|---:|---:|---:|
| first version, JS | 27.4 KB | 52.0 KB | 0.264, 0.253 ms |
| postgres.js's API, JS | 37.5 KB | 62.2 KB | 0.282, 0.277 ms |
| the same with the protocol, dates and SCRAM in C (`src/pg.c`) | 32.1 KB | 56.8 KB | 0.234, 0.234 ms |

The C costs 560 bytes of flash net of the JS it replaced.

[`tools/pg_bench.mjs`](tools/pg_bench.mjs) against `examples/postgres` built for this board with the database's CA embedded (`-DPOSTGRES_CA_FILE`), and a PostgreSQL 18.1 on the LAN (one instance; TLS 1.3 only, an ECDSA P-256 certificate, SCRAM-SHA-256 with 4,096 iterations). Each request is `POST /query` with one `select 1 as one`; the server's own `Server-Timing`, the median of 7.

| request | wall | CPU (JS) | peak C heap |
|---|---:|---:|---:|
| new plain connection: TCP, SCRAM login, query | 793 ms | 793 ms | 136,034 B |
| new TLS connection: the same plus SSLRequest and the handshake | 1,592 ms | 805 ms | 164,570 B |
| parked TLS connection: the query alone | 49.0 ms | 48.9 ms | 135,315 B |

- **The login is PBKDF2.** About 744 ms of a new connection is SCRAM, nearly all of it 4,096 iterations of HMAC-SHA-256 in C. A server with fewer iterations (`scram_iterations`, PostgreSQL 16 and later) logs in faster.
- **The TLS 1.3 handshake takes about 800 ms**, ECDHE and the ECDSA certificate check on P-256 in software, and runs in C outside the JS deadline (so CPU excludes it). At its peak, a TLS connection holds about 29 KB more C heap than a plain one, most of it mbedTLS' 16 KB input buffer.
- **Parking is what makes it usable:** 49 ms a query instead of 1.6 s. In 30 s of sequential queries on the parked connection: 492 queries, p50 49.2 ms, max 49.6 ms, no errors.
- **A statement costs about 28 ms of JS** (5 in one request: 153 ms; none, only unparking and parking: 12.5 ms). Before writing each request's messages into one buffer with plain byte arithmetic, and reading replies by offset, it was 45 ms: on JerryScript, a typed array or `DataView` per 2- or 4-byte field was most of the cost.
- **Memory:** after the load test, JerryScript's heap held 53,120 B and `index.js` (the client with `isere:sockets` and the example) 28,520 B resident; the C heap's lowest free mark was 45,212 B of 210,928, set by the first TLS handshake and not moved by the load.
- **TLS 1.3** (mbedTLS through PSA crypto) made the firmware 28.9 KB larger and its static RAM 664 B larger. mbedTLS' max fragment length can't shrink the input buffer here: its TLS 1.3 client offers only `record_size_limit` (RFC 8449), which OpenSSL, and so PostgreSQL, doesn't implement.

## Linux

- **Host:** Apple-silicon Mac, Docker (colima, 6 vCPUs, 8 GB), Ubuntu 24.04 aarch64 (`tools/linux.Dockerfile`), the commit that adds these tables.
- **Server:** `RelWithDebInfo`, defaults (16 MB heap budget, 12 connections, 100 Hz tick), `ISERE_NDJSON=0`, a fresh server per cell, the same app as the board's.
- **Client:** `tools/bench.mjs` in the same container.

### QuickJS

| scenario | conns | req/s | p50 | p99 | CPU/req | alloc/req | peak heap | net/req | heap Δ/req after GC | min free heap |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| hello | 1 | 19535 | 0.050 ms | 0.069 ms | 7.6 µs | 299 B | 359 KB | 256.0 B | 0.000 B | 16018 KB |
| hello | 2 | 42434 | 0.050 ms | 0.069 ms | 6.6 µs | 299 B | 360 KB | 256.0 B | 0.000 B | 16018 KB |
| hello | 4 | 116331 | 0.031 ms | 0.078 ms | 5.1 µs | 299 B | 362 KB | 256.0 B | 0.000 B | 16015 KB |
| jwks-hit | 1 | 7556 | 0.130 ms | 0.162 ms | 79.8 µs | 92718 B | 428 KB | 256.0 B | 0.000 B | 15954 KB |
| jwks-hit | 2 | 11916 | 0.164 ms | 0.208 ms | 76.2 µs | 92718 B | 437 KB | 256.0 B | 0.000 B | 15945 KB |
| jwks-hit | 4 | 11973 | 0.250 ms | 0.538 ms | 76.2 µs | 92718 B | 453 KB | 256.0 B | 0.000 B | 15930 KB |
| jwks-miss | 1 | 5795 | 0.170 ms | 0.220 ms | 108.3 µs | 96343 B | 436 KB | 3044.0 B | -0.013 B | 15948 KB |
| jwks-miss | 2 | 5859 | 0.170 ms | 0.219 ms | 106.9 µs | 96343 B | 446 KB | 3044.0 B | -0.013 B | 15938 KB |
| jwks-miss | 4 | 5918 | 0.170 ms | 0.217 ms | 106.1 µs | 96343 B | 464 KB | 3043.8 B | 0.000 B | 15920 KB |
| mix | 1 | 15665 | 0.050 ms | 0.138 ms | 18.1 µs | 18663 B | 428 KB | 153.6 B | 0.000 B | 15954 KB |
| mix | 2 | 26845 | 0.054 ms | 0.185 ms | 18.6 µs | 18663 B | 437 KB | 153.6 B | 0.000 B | 15941 KB |
| mix | 4 | 39525 | 0.106 ms | 0.287 ms | 17.8 µs | 18663 B | 441 KB | 153.6 B | 0.000 B | 15939 KB |

Metrics cost: 114,724 req/s with, 112,420 without (within noise).

### JerryScript

| scenario | conns | req/s | p50 | p99 | CPU/req | alloc/req | peak heap | net/req | heap Δ/req after GC | min free heap |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| hello | 1 | 11734 | 0.081 ms | 0.109 ms | 37.5 µs | 361 B | 523 KB | 280.0 B | 0.000 B | 15854 KB |
| hello | 2 | 21604 | 0.090 ms | 0.120 ms | 39.0 µs | 361 B | 524 KB | 280.0 B | 0.000 B | 15854 KB |
| hello | 4 | 21870 | 0.137 ms | 0.295 ms | 39.1 µs | 361 B | 527 KB | 280.0 B | 0.000 B | 15854 KB |
| jwks-hit | 1 | 5272 | 0.192 ms | 0.236 ms | 137.5 µs | 9596 B | 529 KB | 280.0 B | 0.000 B | 15852 KB |
| jwks-hit | 2 | 6931 | 0.284 ms | 0.345 ms | 136.2 µs | 9811 B | 531 KB | 280.0 B | 0.000 B | 15851 KB |
| jwks-hit | 4 | 6816 | 0.447 ms | 0.934 ms | 139.1 µs | 9596 B | 534 KB | 280.0 B | 0.000 B | 15847 KB |
| jwks-miss | 1 | 1437 | 0.629 ms | 1.471 ms | 628.4 µs | 14888 B | 534 KB | 2382.5 B | 0.010 B | 15340 KB |
| jwks-miss | 2 | 1409 | 0.635 ms | 1.495 ms | 636.1 µs | 14880 B | 536 KB | 2381.6 B | 0.010 B | 15339 KB |
| jwks-miss | 4 | 1348 | 0.627 ms | 1.477 ms | 624.6 µs | 14884 B | 541 KB | 2381.0 B | 0.010 B | 15334 KB |
| mix | 1 | 12338 | 0.061 ms | 0.206 ms | 35.4 µs | 2229 B | 529 KB | 168.0 B | 0.000 B | 15852 KB |
| mix | 2 | 19482 | 0.054 ms | 0.321 ms | 37.5 µs | 2298 B | 531 KB | 169.7 B | 0.000 B | 15851 KB |
| mix | 4 | 22650 | 0.174 ms | 0.510 ms | 38.1 µs | 2536 B | 534 KB | 168.0 B | 0.000 B | 15848 KB |

Metrics cost: 32,548 req/s with, 32,012 without (within noise).

### Known issue

jwks-miss on JerryScript runs out of engine heap once in each 50 s cell: one engine restart, answered as one 500. The commit before these changes (`8a45aa3`) does the same (one restart and one 500 in 53,098 requests), so it predates them; it did not happen at `281f738`, where these tables were last measured. QuickJS and the board (which has no jwks-miss) are not affected.

### Against the commit before

Each cell 15 s, the same container, one after the other:

| engine | scenario | CPU/req before | after | req/s at 4 conns before | after |
|---|---|---:|---:|---:|---:|
| QuickJS | hello | 8.1 µs | 5.1 µs | 78,103 | 114,440 |
| QuickJS | jwks-hit | 116.8 µs | 76.1 µs | 8,061 | 12,025 |
| QuickJS | mix | 27.2 µs | 17.7 µs | 29,501 | 39,918 |
| JerryScript | hello | 45.2 µs | 38.8 µs | 19,337 | 22,006 |
| JerryScript | jwks-hit | 274.9 µs | 139.1 µs | 3,539 | 6,818 |
| JerryScript | mix | 73.5 µs | 38.0 µs | 12,473 | 22,667 |

### A new connection for every request

For clients that can't keep a connection open, such as devices that wake, post and sleep (`tools/bench.mjs --close`). `builtin` is `/__version`, which runs no JS, so it measures connection handling alone. Not yet measured on the FRDM-K64F.

| scenario | conns | QuickJS req/s | p50 | p99 | JerryScript req/s | p50 | p99 |
|---|---:|---:|---:|---:|---:|---:|---:|
| builtin | 1 | 15703 | 0.062 ms | 0.100 ms | 15599 | 0.062 ms | 0.099 ms |
| builtin | 4 | 28457 | 0.137 ms | 0.249 ms | 27956 | 0.140 ms | 0.259 ms |
| hello | 1 | 13523 | 0.069 ms | 0.113 ms | 9565 | 0.099 ms | 0.151 ms |
| hello | 4 | 29307 | 0.130 ms | 0.245 ms | 20416 | 0.191 ms | 0.265 ms |

Against keep-alive, a new connection per request costs a hello about 30% of its throughput at one connection (13.5k vs 19.5k req/s on QuickJS); the engine's own cost per request is unchanged.

### Startup

| engine | boot to first request (inside / client) | boot phases µs (runtime, context, prelude, module) | per-request call | p50 latency |
|---|---|---|---:|---:|
| quickjs | 3.73 ms / 4.9 ms | 24 / 658 / 606 / 751 | 11 µs | 175 µs |
| jerryscript | 3.04 ms / 4.0 ms | 207 / 0 / 678 / 1287 | 27 µs | 152 µs |

Boot is measured from `main()` (inside) and from spawning the process (client), with the prelude's parts compiled on first use (the default), and includes compiling every module of the app; all of it is paid once, and a request only pays the call.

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
| min free heap | `/__metrics`: the lowest free heap during the cell, of 212,616 bytes on the FRDM-K64F and of the 16 MB budget on Linux |

- **net/req** is taken when the response is written, so it includes garbage the next collection frees; **heap Δ/req after GC** is what stays.
- JerryScript's alloc and net figures are its arena's growth during the request plus ArrayBuffer storage; allocations freed within one stretch of work don't show.
- At one connection, throughput is bound by the client's round trip more than by the server.
- **Metrics cost** is `/` at 4 connections with `ISERE_METRICS=1` and `=0`, alternated twice.
