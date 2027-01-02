# Validation loops

Two scripts run the same black-box test suite, `tests/e2e/*.test.mjs`. It's written with Node's built-in [`node:test`](https://nodejs.org/api/test.html) runner and has no dependencies.

| Script | Target | Use it |
|---|---|---|
| `tools/linux.sh` | Linux build on this machine | first, on every change: about three minutes per iteration, including fuzzing and valgrind |
| `tools/hil.sh` | a real board: the NXP FRDM-K64F through its OpenSDA port, or a Raspberry Pi Pico 2 through a debug probe | once the Linux loop is green |

Both write `hil-results/<build-id>/`, containing:
- `summary.json`: each step's outcome and timing
- `run.log`
- `build.log`
- `tests.log` and `tests.xml` (JUnit)
- `bench-c*.txt`
- `server.log` (Linux) or `serial.log` and `openocd.log` (a board)

The exit codes are 0 for passed, 1 for failed tests, and 2 for a build, flash or boot failure.

## Building and running the Linux build

```sh
git submodule update --init 3rdparty/FreeRTOS 3rdparty/quickjs 3rdparty/jerryscript 3rdparty/mbedtls
cmake -B build                            # QuickJS; or -DISERE_JS_ENGINE=jerryscript
cmake --build build -j
./build/isere                             # http://127.0.0.1:8080
```

Configuring ends with a summary of what the build will have: the engine, the build type, and the optional features with the reason for each.

**What you choose for a build:**

| CMake option | Values | Default |
|---|---|---|
| `ISERE_BOARD` | `linux`, `frdm-k64f`, `pico2`; fixed per build directory (other ports: `PORTING.md`) | `linux` |
| `ISERE_JS_ENGINE` | `quickjs` or `jerryscript` on Linux and Pico 2, `jerryscript` on FRDM-K64F | `quickjs` on Linux, `jerryscript` on the boards |
| `CMAKE_BUILD_TYPE` | CMake's own: `Debug` for debugging, `RelWithDebInfo`, `Release`, `MinSizeRel` | `RelWithDebInfo` |

**Optional features** ([`cmake/features.cmake`](../cmake/features.cmake)):

| CMake option | Adds | Default |
|---|---|---|
| `ISERE_WITH_OTEL` | OpenTelemetry metrics (Linux only) | `OFF` |
| `ISERE_OTEL_HOST`, `ISERE_OTEL_PORT` | where its collector is | `127.0.0.1`, `4318` |
| `ISERE_WITH_RAFT` | dqlite's Raft core and isère's I/O for it (`src/raft`), for consensus between nodes. Turns on `ISERE_WITH_STORAGE`, and needs `3rdparty/dqlite` | on with `nodes` in `isere.json` |
| `ISERE_NODES_KEY` | the key the devices in `isere.json`'s `nodes` share ([AGENTS.md](../AGENTS.md#crons-on-several-devices)); also taken from the environment | none, and then `nodes` stops the build |
| `ISERE_WITH_STORAGE` | persistent storage for isère itself ([PORTING.md](../PORTING.md#persistent-storage)); on its own it does nothing for an app. On a board it needs `3rdparty/littlefs` | on with `nodes` in `isere.json` |
| `ISERE_STORAGE_KB` | what a board sets aside for it. Don't change it once a board has used it | 64, or the board's own default |

With OpenTelemetry enabled, Linux sends cumulative metrics to `/v1/metrics` over
OTLP/HTTP. A Git checkout with `3rdparty/nanopb` and `3rdparty/opentelemetry-proto`,
`protoc`, and Python's protobuf module are required to build it. The environment can
override `ISERE_OTEL_HOST` and `ISERE_OTEL_PORT`. Set `ISERE_OTEL_INSTANCE_ID` to identify
an instance explicitly (otherwise it uses hostname and PID) and `ISERE_OTEL_INTERVAL_MS`
to change the 15-second export interval. `ISERE_METRICS=0` disables request accounting and export.

The exporter includes device, JS, HTTP, connection, WebSocket, configured cron, and
cluster metrics when those features are present. It reports HTTP processing duration per
compiled route, event-loop lag sampled every 100 ms, and cron schedule-to-start delay
per expression as histograms in seconds. HTTP processing duration starts when request
handling begins and ends before the response is sent. Cron delay includes any wait for
a claim or dispatch and excludes manually triggered test runs. The last and maximum loop
lag and per-cron delay summaries are also available in `/__metrics`.

**For isère's own development, tests and unusual setups:**

| CMake option | Meaning | Default |
|---|---|---|
| `ARM_TOOLCHAIN_PATH` | `arm-none-eabi-gcc`'s directory (FRDM-K64F and Pico 2) | `PATH` or `.toolchain/` |
| `ISERE_APP_DIRS` | app directories to embed (`;`-separated); isère's own build only (the scripts add `tests/e2e/app`) | `examples/jwks/app` |
| `ISERE_BUILD_ID` | the ID served at `/__version` | the git commit; for an app, `<app commit>+isere.<isère commit>` |
| `ISERE_NTP_SERVER` | SNTP hostname or IPv4 address (FRDM-K64F and Pico 2) | `pool.ntp.org` |
| `DEBUG` | Compile isère core with `-O0 -g` and enable UART logs and metric samples on Pico 2 | `OFF` |
| `PICO2_USB_VID`, `PICO2_USB_PID` | The USB IDs a Pico 2 reports; the defaults are for development | `0xcafe`, `0x40a0` |
| `ISERE_HANDLER_TIMEOUT_MS` | how long a handler may take, in ms | 5000 |
| `ISERE_WATCHDOG_MS` | how long the server may hang or be without a JS engine before the watchdog resets the board, in ms: 0 turns it off, otherwise at least 2000, and at most 16700 on the Pico 2 | 15000; off on Linux |
| `ISERE_RAFT_TEST` | with `ISERE_WITH_RAFT`: runs a Raft node with test routes at `/__raft`, for `raft.sh cluster`. Not for anything else: the routes are open to everyone | `OFF` |

What the app is and needs goes in its `isere.json`, and what the board needs (memory sizes, engines, network stack) in its `platform_features.cmake`, so neither is an option here.

Older names still work: `JS_RUNTIME` for `ISERE_JS_ENGINE`, `TARGET_PLATFORM` for `ISERE_BOARD`, and `--runtime` for the scripts' `--engine`. `WITH_OTEL`, `OTEL_HOST` and `OTEL_PORT` stop the build and name their replacement, and so does `ISERE_BOARD_ENV`, which is gone.

Two more are only for measuring and testing isère on a board. They are C macros, given when configuring a new build directory: `CFLAGS=-DISERE_METRICS=0 cmake ...` leaves out the accounting of requests, and `CFLAGS=-DISERE_TEST_ENGINES=1 cmake ...` is `ISERE_TEST_ENGINES` below.

The same options apply to an app project that includes isère (see [`examples/hello-world`](../examples/hello-world)), which also takes `ISERE_PATH` to build against another isère checkout.

| Environment (Linux) | Meaning |
|---|---|
| `ISERE_CONFIG` | JSON merged over `env` from `isere.json`, e.g. `{"jwks_url":"https://…"}` |
| `ISERE_JS_LAZY=0` | load all of the prelude up front |
| `ISERE_HANDLER_TIMEOUT_MS` | handler deadline (default 5000, or what it was built with) |
| `ISERE_CRON_LIMIT_MS` | how long a cron's run may take (default 60000) |
| `ISERE_WATCHDOG_MS` | how long the server may hang or be without a JS engine before the process ends with exit code 70 (off by default, or what it was built with) |
| `ISERE_TEST_ENGINES` | for tests: how many JS engine instances may be started, after which none can be |
| `ISERE_TEST_SCHEDULED=1` | `GET /__scheduled?cron=<expression>&time=<ms>` starts a run, for whoever can reach the server: for development only |
| `ISERE_CRON_CLOCK=<start>,<speed>` | for tests: the crons' clock counts from `<start>` (Unix time in ms) at `<speed>` times real time; at 0 no minute comes |
| `ISERE_NODE` | which of `nodes` in `isere.json` this one is, where its address doesn't tell |
| `ISERE_NODES` | `<ip>:<port>,...` in place of `nodes` in `isere.json`, for several on one computer. `=<ip>:<port>` after one says where to reach it, for tests |
| `ISERE_NODES_ELECTION_MS` | for tests: how long without a leader before a new one is elected (default 10000) |
| `ISERE_HTTP_PORT` | where the server listens (default 8080), for several on one computer |
| `ISERE_HEAD_BUDGET`, `ISERE_BODY_BUDGET` | per-connection budgets (default 8 KB and 16 KB) |
| `ISERE_MAX_CONNECTIONS` | connection pool (default 12; the FRDM-K64F has 4) |
| `ISERE_HEAP_SIZE` | heap budget (default 16 MB) |
| `ISERE_CA_FILE` | CA bundle for HTTPS `fetch` |
| `ISERE_METRICS=0`, `ISERE_NDJSON=0`, `ISERE_CPU_CLOCK=thread` | Metrics switches. For Pico 2 firmware, use `-DDEBUG=ON` to enable UART logs and metric samples. |

## The test suite

| File | Covers |
|---|---|
| `smoke.test.mjs` | `/__version`, the JS handler, 404, sequential and keep-alive requests, malformed requests, clients disconnecting mid-request, HEAD |
| `http.test.mjs` | in-place parsing (criterion 3): long header values, many headers, chunked bodies, 431/413 budgets, ambiguous framing (400), two requests in one segment, a request a few bytes at a time, memory proportional to the request |
| `app.test.mjs` | files served as they are (index.html at its directory too, text as UTF-8) and everything else through index.js, modules and dotfiles not served, 405 for files, exact paths, files and built-ins never touching the engine, module state kept between requests, resident memory of index.js, a failing request freeing its memory |
| `risky.test.mjs` | handlers that throw, never answer, loop, recurse without end, allocate a lot, return NUL bytes, bad headers or statuses, leave timers behind (after #33's findings) |
| `metrics.test.mjs` | `Server-Timing`, `/__metrics`, NDJSON, and calibration within ±10% (criterion 6) |
| `jwt.test.mjs` | JWT verification (criterion 2) against the server's own JWKS over loopback, an external JWKS over HTTP and over HTTPS: valid, bad signature, expired, malformed, unknown `kid`, rotation, cooldown, TTL, unreachable host, ≥1 KB tokens, RS256 and ES256 |
| `loopback.test.mjs` | verifying through the server's own endpoint with the connection pool full (criterion 4) |
| `cleanup.test.mjs` | one test per way a request can leave something behind in the engine (the heaps must not grow with it), plus a clean shutdown (criterion 10) |
| `load.test.mjs` | 1, 2 and 4 concurrent clients over a mix of endpoints, keep-alive and not |
| `watchdog.test.mjs` | the watchdog ends a server that hangs in C or can't start a JS engine again, and leaves idle, busy and recovered ones alone |
| `endurance.test.mjs` | 45,000 requests, past where JerryScript used to hang, with the heap ending where it started |
| `leak.test.mjs` | valgrind: memory errors, and lost or retained memory that grows with the request count |

`tests/cron` tests crons with an app of its own (`tests/cron/app`): `run.mjs` compares when expressions are due with a second reading of the syntax, over four years, and `scheduled.test.mjs` covers `scheduled()` and the scheduler. `tools/linux.sh` runs both. `tests/cron/nodes` has crons shared by several nodes; `tools/raft.sh crons` runs it.

`tools/raft.sh` also runs the first-start and storage-loss simulator in `tests/raft/test_join.c`. It uses the real Raft core to check election and log safety under crashes, delayed and dropped messages, partitions and storage erases. It checks that all nodes can vote and commit again when faults stop after formation with a majority's storage intact. A separate run allows erases during formation and loss of a majority and checks safety. To reproduce a failing seed, run `build-raft/raft/raft-join <seed> 1`, with `any` for the second run.

The cron Raft transport tags messages with the founding storage IDs and sends the actual term in a denied pre-vote reply when the sender is ahead. Until a peer confirms that formation finished, erasing one of the prepared disks can leave the other nodes waiting. A replacement in an established cluster waits for all peers to report their terms before it starts catching up. `tools/raft.sh crons` also checks first start and recovery after storage loss on Linux.

Test-only endpoints live in `tests/e2e/app/`, which both loops build in. Tests that need the Linux build skip themselves on a board: environment variables, valgrind, server output.

You can run the suite directly with Node 22 or newer:

```sh
ISERE_BUILD_DIR=build-linux-quickjs node --test --test-concurrency=1 'tests/e2e/*.test.mjs'
ISERE_URL=http://<board ip>:8080 node --test --test-concurrency=1 'tests/e2e/*.test.mjs'   # a running board
```

For outbound socket tests on hardware, set `ISERE_TEST_HOST` to a host address the board can reach. For TLS cases, generate a reusable fixture and set `ISERE_TEST_TLS_DIR` before building the firmware. The [Pico 2 hardware suite guide](../portable/pico2/AGENTS.md#run-the-full-hardware-suite) shows how to create it. `tools/hil.sh` embeds `ca.pem` from that directory when it builds the firmware.

Against the Linux build, each file starts its own `isere` on port 8080 (override it with `ISERE_PORT`) and stops it with SIGINT; a non-zero exit fails the file. Set `ISERE_VALGRIND=0` to skip valgrind.

## `tools/linux.sh`

```sh
tools/linux.sh                          # QuickJS: build, 30 s fuzz, tests with valgrind, 10 s wrk per level
tools/linux.sh --engine jerryscript
tools/linux.sh --no-valgrind --no-bench --fuzz 0   # quickest iteration
```

The build goes to `build-linux-<engine>/`, with `examples/jwks/app/` and `tests/e2e/app/` embedded. You need cmake, make, curl, Node 22+, valgrind, clang (for the fuzzer) and wrk. [`linux.Dockerfile`](linux.Dockerfile) has all of them, and CI uses the same list:

```sh
docker build -t isere-linux -f tools/linux.Dockerfile tools
docker run --rm -v "$PWD":/app -w /app isere-linux tools/linux.sh
```

`wrk` fails the step on any socket error or non-2xx response. Connections stay alive, so there should be none.

## Other tools

| Script | What it does |
|---|---|
| [`bench.mjs`](bench.mjs) | The benchmark (criterion 7): each engine at 1, 2 and 4 connections over hello, JWKS cache hit and cache miss, plus what metrics cost. Use `--scenarios empty` with the benchmark app for an empty response, or `--scenarios mix` for a soak run. Reports p50, p75, p99, average, minimum and maximum client latency. |
| [`startup.mjs`](startup.mjs) | Boot time and per-request phase timings for each engine and mode (criterion 10). |
| [`raft.sh`](raft.sh) | dqlite's own tests of its Raft core (`ISERE_WITH_RAFT`), on its simulated cluster, with ASan/UBSan, and isère's store for Raft's state (`src/raft/store.c`) on simulated storage that loses power, littlefs on flash and cards included. On Linux or macOS; needs `git submodule update --init 3rdparty/dqlite 3rdparty/littlefs`. **`raft.sh cluster`** (Linux) runs three isère processes that agree on a log through `src/raft`, kills, pauses and cuts them off from each other, and checks that nothing acknowledged is lost ([`tests/raft/cluster.test.mjs`](../tests/raft/cluster.test.mjs)); it needs Node.js and takes about a minute after the build. **`raft.sh crons`** does the same to three that share crons, and checks that a scheduled slot starts at most once and later runs resume after faults ([`tests/cron/nodes`](../tests/cron/nodes)). |
| [`package.sh`](package.sh) | Builds the npm package that apps install, into `build-package/`. CI publishes it: [Releasing to npm](#releasing-to-npm). |
| [`storage.sh`](storage.sh) | Persistent storage (`ISERE_WITH_STORAGE`): `include/storage.h` on files and on simulated flash, cards and drives that lose power ([`tests/storage`](../tests/storage)), and littlefs's own tests with the FRDM-K64F's flash geometry. On Linux or macOS; needs Python's `toml` package (`python3-toml`) or Python 3.15+, and `git submodule update --init 3rdparty/littlefs`. |
| [`types.sh`](types.sh) | Checks the type declarations in `types/` with TypeScript: `tests/types`, and the example apps with their `jsconfig.json`. Needs only Node. |
| [`fuzz.sh`](fuzz.sh) | libFuzzer with ASan/UBSan on the HTTP, WebSocket and Postgres protocol parsers. |
| [`freertos_measure.sh`](freertos_measure.sh) | The FreeRTOS tick and preemption measurements in `PORTING.md (FreeRTOS configuration)`. |

## Releasing to npm

CI publishes the npm package, `@jeeyo/isere`, when a version tag is pushed, after all its other jobs have passed on that commit. Set the new version in `package.json`, merge that to `main`, then:

```sh
git tag v0.1.0 && git push origin v0.1.0     # v<version in package.json>, on main
```

A release candidate, such as `0.2.0-rc.1`, is published the same way, under npm's `next` tag: `npm install @jeeyo/isere@next`.

A published version can't be replaced, only followed by another. There is no token: npm accepts releases from this workflow (the package's settings on npmjs.com, **Trusted Publisher**: GitHub Actions, `jeeyo/isere`, `ci.yml`).

## `tools/hil.sh`

`--board pico2` does the same for a Raspberry Pi Pico 2 through its debug probe. Set up its network first ([USB Ethernet guide](../portable/pico2/USB_ETHERNET.md)) and pass its DHCP lease as `BOARD_HOST`. With more than one probe connected, `HIL_PROBE` picks one by its serial number.

One iteration on the FRDM-K64F:
1. builds the firmware with a unique build ID, the test routes and a 1 s handler deadline (`ISERE_HANDLER_TIMEOUT_MS`, 2 s on the Pico 2, matching what the Linux test servers get)
2. halts the chip through the Kinetis MDM-AP and flashes it over SWD with OpenOCD (`target/kx.cfg`), through the board's OpenSDA CMSIS-DAP interface
3. records the board's UART output through OpenSDA's virtual COM port, on the same USB cable
4. reads the board's DHCP address from the `isere: ip A.B.C.D` line it prints (or takes `BOARD_HOST`)
5. waits until `/__version` reports the build ID from step 1
6. runs the test suite against the board
7. benchmarks with `wrk`, then checks the board still answers

The FRDM-K64F runs JerryScript: QuickJS needs more than its 256 KB of SRAM.

### FRDM-K64F setup

```
Mac ──USB── FRDM-K64F "SDA" port (power, SWD, UART at 115200)
LAN ──Ethernet── FRDM-K64F RJ45 (DHCP; the board also needs a route to an NTP server)
```

```zsh
brew install cmake node wrk open-ocd
```

The ARM toolchain is found on `PATH`, in `ARM_TOOLCHAIN_PATH`, or unpacked from Arm's release into the repository's ignored `.toolchain/` folder. Submodules: `3rdparty/FreeRTOS`, `3rdparty/jerryscript`, `3rdparty/lwip` (2.2.1) and `3rdparty/mbedtls`; with `ISERE_WITH_RAFT`, also `3rdparty/dqlite` and `3rdparty/littlefs`. NXP's SDK files the port needs are vendored in `portable/frdm-k64f/sdk/`.

On macOS, a serial port's settings reset when its last handle closes, so `hil.sh` configures the port and reads it on one handle. A board whose OpenSDA still runs the 2014 mbed interface firmware can drop off USB after a failed transfer; a replug brings it back. (DAPLink's `k20dx_frdmk64f_0x5000` builds don't start under that firmware's 2014 mbed bootloader, v0201: it takes the file, then nothing enumerates. Keep the mbed interface firmware on such a board.)

### Examples

```zsh
tools/hil.sh                                  # FRDM-K64F, JerryScript, full iteration
tools/hil.sh --no-bench                       # build, flash and tests only
BOARD_HOST=192.0.2.46 tools/hil.sh --skip-flash  # re-test the firmware already on the board
```
