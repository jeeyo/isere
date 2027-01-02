# Linux

Working with isère's Linux build: a Linux process on FreeRTOS's POSIX port, used for development, the test suite, fuzzing, valgrind and CI. Every app should pass here, on both engines, before it goes to a board. How every isère app works is in the root [`AGENTS.md`](../../AGENTS.md); how the port is built is in [`PORTING.md`](../../PORTING.md).

| | |
|---|---|
| Runs on | **Linux only** (x86-64 or aarch64). On a Mac, use Docker. |
| JS engines | QuickJS (the default) and JerryScript, both tested in CI |
| Network | the host's sockets; listens on `:8080` (`ISERE_PORT` for the tests) |
| Limits | like a large board: 12 connections, a 16 MB heap budget, 8 KB / 16 KB head and body budgets; each is an environment variable |
| Tick | 100 Hz (JS timers wait in `poll()`, so the tick only costs idle CPU; `PORTING.md` has the measurement) |

## What you need

`cmake`, `make`, a C compiler and Node 22+; for the full loop also `valgrind`, `gdb` to debug, `clang` (the fuzzer) and `wrk`. [`tools/linux.Dockerfile`](../../tools/linux.Dockerfile) has all of them, and CI uses the same list. Submodules: `3rdparty/FreeRTOS 3rdparty/quickjs 3rdparty/jerryscript 3rdparty/mbedtls`.

The repository's dev container is that image, with the submodules checked out, port 8080 forwarded and an OpenTelemetry Collector for [a Pico 2's UART output](../pico2/UART.md#capture-and-forward-to-opentelemetry). In VS Code: **Dev Containers: Reopen in Container**. Without it:

```sh
npx @devcontainers/cli up --workspace-folder .
npx @devcontainers/cli exec --workspace-folder . bash     # doesn't forward the port: curl from inside
```

Open the main checkout, not a git worktree, whose `.git` points outside the container.

Or with Docker alone, on a Mac too (Docker Desktop or colima):

```sh
docker build -t isere-linux -f tools/linux.Dockerfile tools
docker run --rm -it -v "$PWD":/app -w /app -p 8080:8080 isere-linux bash
```

## Build and run

```sh
cmake -B build                             # QuickJS; or -DISERE_JS_ENGINE=jerryscript
cmake --build build -j
./build/isere                              # an app: ./build/<target>; http://127.0.0.1:8080
```

Stop it with Ctrl-C (SIGINT): it shuts down cleanly, freeing everything, which is what the leak tests check.

Settings come from the environment (the full list is in [`tools/README.md`](../../tools/README.md)):

| Variable | Use |
|---|---|
| `ISERE_CONFIG` | JSON merged over `env` from `isere.json` |
| `ISERE_HANDLER_TIMEOUT_MS` | the handler deadline (default 5000) |
| `ISERE_TEST_SCHEDULED=1` | start crons by hand at `/__scheduled` ([Crons](../../AGENTS.md#crons)) |
| `ISERE_HEAP_SIZE`, `ISERE_MAX_CONNECTIONS` | budget memory and connections like a board, e.g. `ISERE_HEAP_SIZE=217000 ISERE_MAX_CONNECTIONS=4` for an FRDM-K64F-sized run |
| `ISERE_STORAGE_DIR` | the directory for persistent storage, in builds with `nodes` in `isere.json` |
| `ISERE_NODE` | which of `nodes` this one is, where its address doesn't tell (NAT, a container): `192.0.2.11` or, with several at one address, `192.0.2.11:7171` ([Crons on several devices](../../AGENTS.md#crons-on-several-devices)) |
| `ISERE_HTTP_PORT` | another port than 8080 |
| `ISERE_CA_FILE` | the CA bundle for HTTPS `fetch`, over the one the app embeds (`CA_FILE`) and the system's |
| `ISERE_NDJSON=0`, `ISERE_METRICS=0` | quiet the per-request log, or turn metrics off |

## Debugging

- **Logs** go to stderr: one NDJSON line per request, plus `console.log` output.
- **GDB:** `gdb --args ./build/isere`. FreeRTOS tasks are pthreads here, so `info threads` and `thread apply all bt` show every task. Build with `-DCMAKE_BUILD_TYPE=Debug` for readable stepping.
- **valgrind:** `valgrind --leak-check=full ./build/isere`, then exercise the app and stop it with Ctrl-C. `tests/e2e/leak.test.mjs` does this automatically.
- **Sanitizers:** `tools/fuzz.sh` builds the HTTP, WebSocket and Postgres protocol parsers with libFuzzer, ASan and UBSan.
- **Memory like a board:** run with `ISERE_HEAP_SIZE` and JerryScript, then read `js.heap_used` and `device.heap_min_free` at `/__metrics`. It approximates a board's C heap, not its fragmentation, so confirm on hardware.

## Testing

```sh
tools/linux.sh                                # QuickJS: build, 30 s fuzz, the e2e suite with valgrind, wrk
tools/linux.sh --engine jerryscript
tools/linux.sh --no-valgrind --no-bench --fuzz 0       # the quickest iteration
ISERE_BUILD_DIR=build-linux-quickjs node --test --test-concurrency=1 'tests/e2e/*.test.mjs'
```

Each test file starts its own server on `:8080` and stops it with SIGINT; a non-zero exit fails the file. Results go to `hil-results/<build id>/`. An app tests the same way: start its build, then run its tests with `ISERE_URL=http://127.0.0.1:8080`.

## Known quirks

- **It doesn't build on macOS:** the POSIX port and the build assume Linux; use the container.
- **Valgrind on x86-64** can hang in `vTaskEndScheduler`, which is why isère never ends the scheduler and calls `platform_exit()` instead.
- **Faster than any board:** a handler that is fine here can be too slow or too large on an FRDM-K64F (a 96 KB JS heap, a 120 MHz CPU). Run it on the board before relying on it.
