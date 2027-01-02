# Porting isère to a new platform

This guide is for contributors bringing isère to a new board or operating system.

isère keeps everything platform-specific in one folder: `portable/<platform>/`. The rest is shared by every platform: the event loop, HTTP server, JS engines, `fetch`, crypto and metrics. Two ports exist and serve as worked examples:

| Port | What it is |
|---|---|
| [`portable/linux/`](portable/linux/) | A Linux process, using the FreeRTOS POSIX port. Used for development, tests and CI. |
| [`portable/frdm-k64f/`](portable/frdm-k64f/) | NXP FRDM-K64F (Cortex-M4F, 256 KB SRAM), using FreeRTOS's `ARM_CM4F` port, lwIP 2.2 over the on-board Ethernet, and NXP's SDK drivers vendored in `sdk/`. Validated on hardware with `tools/hil.sh`. |
| [`portable/pico2/`](portable/pico2/) | Raspberry Pi Pico 2 (RP2350 Cortex-M33, 520 KB SRAM), using upstream FreeRTOS and lwIP over TinyUSB CDC-NCM. Validated on hardware through a wired macOS bridge. |

You build a port with `cmake -DISERE_BOARD=<platform>`. The value is the folder's name.

## What a port contains

```
portable/<platform>/
├── AGENTS.md                 working with the board: build, flash, log, debug, test, quirks (linked from the root AGENTS.md)
├── platform_features.cmake   before project(): toolchain, SDK, engine sizes and flags
├── platform_sources.cmake    the board's sources, appended to isère's core (FreeRTOS port, heap, drivers)
├── platform_extras.cmake     the board's flags and libraries on the core, and isere_platform_target()
├── include/
│   ├── FreeRTOSConfig.h      the kernel configuration (see below)
│   └── isere_config.h        isère's own sizes and limits
└── src/
    ├── platform.c            clocks, heap, stack watermark, board setup
    ├── tcp.c                 non-blocking TCP sockets
    ├── logger.c              log output
    ├── rtc.c                 time of day
    └── block_device.c       driver for what persistent storage is on (or fs.c, where there is a file system)
```

### How the build uses these files

isère is built through its CMake API (`cmake/isere.cmake`), for its own firmware and for app projects alike (see [`examples/hello-world`](examples/hello-world)). The board files plug into it:

1. **`platform_features.cmake`** is included by `cmake/isere_init.cmake` before the project's `project()`, at the top level. It chooses the toolchain and sets the variables below.
2. **`isere_init()`**, after `project()`, calls the optional `isere_platform_init()` hook for SDK initialization, then builds isère's core once as the target `isere_core`. It includes **`platform_sources.cmake`**, which appends the board's sources to `ISERE_CORE_SOURCES`, then **`platform_extras.cmake`**, which adds the board's include directories, definitions and libraries to `isere_core` (PUBLIC, so they reach every app).
3. **`isere_add_app(<target> APP_DIRS ...)`** creates each firmware image from `main.c`, the app's bundle and the core, then calls **`isere_platform_target(<target>)`** if `platform_extras.cmake` defines it: the place for per-image steps such as the linker script, map file, output suffix and image conversion (`portable/frdm-k64f/platform_extras.cmake` has an example).

Rules for board files:
- Refer to files through `ISERE_DIR` (isère's root) or `CMAKE_CURRENT_LIST_DIR`, never `CMAKE_SOURCE_DIR` or `CMAKE_CURRENT_SOURCE_DIR`: in an app project those are the app's directories. Inside `isere_platform_target()`, use `CMAKE_CURRENT_FUNCTION_LIST_DIR`.
- isère's core is an **OBJECT** library, so link-time overrides reach the link: a startup file's vector table, strong interrupt handlers over weak defaults, `syscalls.c` over the C library's stubs.
- isère creates these targets, so a board or app must not reuse the names: `isere_core`, `isere_quickjs`, `isere_jerry_internal`, `isere_mbedtls`, `isere_littlefs`, `jerry-core`, `jerry-ext`, `amalgam`, `otelproto`, `isere_raft`. A board may add its own: the FRDM-K64F's lwIP is `lwipcore`, `lwipallapps` and `lwipmbedtls`.

### `platform_features.cmake`

| Variable | Meaning |
|---|---|
| `ISERE_JS_ENGINES` | The engines the board can run, `quickjs` and `jerryscript`: `ISERE_JS_ENGINE` must be one of them, and is the first unless given. Required. |
| `ISERE_BOARD_SUPPORT_DIR` | Shared directory for `logger.c` and `rtc.c` when several ports use the same files. Defaults to the board’s `src/` directory. |
| `ISERE_BOARD_LACKS` | Optional features ([below](#optional-features)) the board can't have, such as `OTEL`. Asking for one stops the build. |
| `ISERE_JS_STACK_KB` | C stack a JS engine may use, counted from where each stretch of JS work starts. It must be well below the httpd task's stack (see [Stacks](#effective-settings-measure-them)). Deep recursion beyond it raises a `RangeError` instead of overflowing. |
| `JERRY_GLOBAL_HEAP_SIZE` | JerryScript's arena, in KB. isère keeps one engine instance, so this is allocated once. |
| `ISERE_QUICKJS_DEFINITIONS`, `ISERE_QUICKJS_OPTIONS` | Compile definitions and options for QuickJS's sources and its binding on this board (see [What each engine needs from a port](#what-each-engine-needs-from-a-port)). |
| `ISERE_STORAGE_CACHE_SIZE`, `ISERE_STORAGE_KB` | For [persistent storage](#persistent-storage): the largest block the board's device may have (default 256 bytes), and the default size of its area (64 KB). |

### Optional features

[`cmake/features.cmake`](cmake/features.cmake) lists what a build can add to isère, each turned on by `ISERE_WITH_<ID>`: its name, the features it needs (turned on with it), and whose licence notices it adds. Configuring ends with a summary of what the firmware will have and why. Add a new optional part of isère there, so that a user asks for what they want and gets what it needs. `tests/cmake/features.cmake` tests the rules: `cmake -P tests/cmake/features.cmake`.

### `isere_config.h`

| Setting | Linux | FRDM-K64F | Meaning |
|---|---:|---:|---|
| `ISERE_TCP_MAX_CONNECTIONS` | 12 | 4 | Connections from clients. Two more are reserved for connections the server opens to itself (`fetch` to its own endpoints). |
| `ISERE_HTTPD_TASK_STACK_SIZE` | `configMINIMAL_STACK_SIZE` | 5120 words | The task that runs everything isère does. |

Further sizes have defaults in the headers and can be overridden here:
- the per-connection head and body budgets: `ISERE_HTTPD_HEAD_BUDGET` and `ISERE_HTTPD_BODY_BUDGET` in `include/httpd.h`
- the largest `fetch` response: `ISERE_FETCH_MAX_RESPONSE` in `src/fetch.c`
- the handler deadline: `ISERE_HANDLER_TIMEOUT_MS` in `src/engine.c`
- how long the watchdog waits: `ISERE_WATCHDOG_MS` in `src/watchdog.c` (15 s), 0 for a port without one

## Choosing a JavaScript engine

isère runs the same app on either of two engines, chosen when the build is configured:

```sh
cmake -B build -DISERE_BOARD=<platform>                            # with the board's default engine
cmake -B build -DISERE_BOARD=<platform> -DISERE_JS_ENGINE=jerryscript
```

`ISERE_JS_ENGINE` chooses among the engines the port lists in `ISERE_JS_ENGINES`; a build directory holds one. The scripts take it as `--engine` (`tools/linux.sh`, `tools/hil.sh`). Both engines go through the same binding interface (`src/runtimes/<engine>/vm.c`), run the same prelude and pass the same test suite; CI builds and tests both on Linux, for every pull request.

Whichever engine, isère keeps one instance of it for the whole process: the prelude and the app are compiled once at boot and every request is a call into them, so the memory below is needed once, not per connection.

### Which engine fits a board

| | QuickJS (quickjs-ng) | JerryScript |
|---|---|---|
| Memory | Allocates from isère's heap as it goes, with no fixed ceiling. Peak heap for a hello at one connection on 64-bit Linux: 367 KB. | A fixed arena per instance (`JERRY_GLOBAL_HEAP_SIZE`), allocated once as **one contiguous block**, plus small allocations outside it. |
| Speed (64-bit Linux, keep-alive, `BENCHMARK.md`) | 1.1× JerryScript's throughput for a hello at one connection, 2.0× at four; 1.75–2.2× for an RS256 verification. | Slower, but bounded: the arena caps what a handler can use. |
| C stack (64-bit Linux, after boot) | 21.1 KB | 5.9 KB |
| FRDM-K64F (256 KB SRAM, 217 KB heap) | Does not fit: ran out of memory parsing the prelude, before serving a request. | Fits with a 96 KB arena: all tests pass, about 85 KB of heap stays free. |

Start a new board with **JerryScript** if it has under about 512 KB of RAM, and confirm QuickJS from measurements if you want its speed. Then size the engine:

- **JerryScript's arena** must hold the prelude (about 20 KB) and every route's module (each stays resident in a warm instance), plus what one request needs at its peak: a 16 KB request body with its decoded text and an echoed JSON copy needed about 48 KB. On the FRDM-K64F, 48 KB ran out on many headers, 80 KB ran out once the test routes' modules were resident, and 96 KB passes. Read `js.heap_used` and the per-route `resident` figures at `/__metrics` after running the suite.
- **Leave the rest for the C heap.** The arena competes with connection buffers, `/__metrics` and a TLS handshake (40–60 KB). On the FRDM-K64F, a 96 KB arena with nothing else trimmed left too little; it fit after measured trims elsewhere (smaller network buffers, an httpd stack sized from its high-water mark).
- **The arena needs one contiguous block.** With `heap_5` over several RAM banks, it must fit in a single region: the K64F's 64 KB SRAM_L can never hold it.
- **`ISERE_JS_STACK_KB`** is the engine's C stack budget for both engines (JerryScript's `JERRY_STACK_LIMIT` is set from it). On the FRDM-K64F, unbounded recursion stopped at a 16 KB budget peaked at 17.5 KB of httpd stack, and at 15.1 KB with a 14 KB budget; size the httpd task from `device.httpd_stack_used` after the recursion test.

### What each engine needs from a port

**QuickJS** assumes a POSIX host. On a newlib board, set these through `ISERE_QUICKJS_DEFINITIONS` and `ISERE_QUICKJS_OPTIONS` in `platform_features.cmake` (see `portable/pico2/`):
- compile its sources with `EMSCRIPTEN` (no pthreads or C11 atomics, which newlib lacks; this also turns off computed-goto dispatch) and `_POSIX_MONOTONIC_CLOCK=200112L`, and force-include a small compat header (`include/quickjs_compat.h`) for the `PRId64`-style macros some toolchains hide;
- provide `clock_gettime()`, which newlib declares only with `_POSIX_TIMERS`: the Pico 2 port implements it in `src/quickjs_clock.c` using the board timer for monotonic time and its SNTP clock for wall time;
- with GCC 14 on arm-none-eabi, add `-Wno-incompatible-pointer-types` for its sources: `int32_t` is `long` there, and quickjs-ng mixes `int *` and `int32_t *`, which GCC 14 makes an error;
- link `libm`.

**JerryScript** needs less:
- `JERRY_GLOBAL_HEAP_SIZE` in `platform_features.cmake`, as a cache string in KB, for example `set(JERRY_GLOBAL_HEAP_SIZE "(96)" CACHE STRING "")`;
- the port's include directories on the `jerry-core` target, if its headers need board definitions;
- nothing for CMake 4: JerryScript's own `CMakeLists.txt` declares a minimum older than CMake 4 accepts, and isère sets `CMAKE_POLICY_VERSION_MINIMUM=3.5` for it automatically.

isère allocates JerryScript's context and arena itself before `jerry_init()` (`src/runtimes/jerryscript/vm.c`), so an arena that doesn't fit makes the engine fail to start with an error instead of crashing.

### Checking the choice on hardware

`/__version` reports the app (`"name"`, `"version"`, from `isere.json`) and the running engine (`"engine"`), and the boot log prints them: `[httpd] isere-jwks 0.1.0 listening on port 8080 (jerryscript)`. An engine that can't start logs `unable to start the JS engine` and httpd does not listen. Then run the suite and the benchmark through `tools/hil.sh --engine <engine>` and compare `heap_min_free`, `js.heap_used` and `httpd_stack_used` at `/__metrics` against the sizes above.

## Modules to implement

Every isère module runs on **one task**, the httpd task, around one event loop. Your platform code never has to be reentrant with respect to isère, but it must never block for long: a blocking call stalls every connection.

### `platform.c`: [`portable/include/platform.h`](portable/include/platform.h)

| Function | Contract |
|---|---|
| `platform_init()` | Board setup before anything else, such as clocks, UART and LEDs. |
| `platform_exit(code)` | Ends the program after a clean shutdown (Linux: `exit`). Firmware that never exits returns, and the httpd task deletes itself. |
| `platform_now_us()`, `platform_now_ns()` | A monotonic clock. Timers, deadlines and latency metrics use it. |
| `platform_time_ms()` | Wall-clock time since the Unix epoch. JWT expiry checks and crons depend on it. |
| `platform_time_is_set()` | Whether that clock has been set, for a board that starts without the time. No cron starts before it has. |
| `platform_task_cpu_ns()` | CPU time of the calling task, if the platform has it. By default, per-request CPU time uses `platform_now_ns()`: a stretch of request work never blocks, so the time it holds the task is its CPU time. On Linux, `ISERE_CPU_CLOCK=thread` switches to this function. |
| `platform_busy_cpu_ns()` | CPU time of everything except idle, for the device CPU-utilisation metric. On FreeRTOS: total time minus the idle tasks' run-time counters. |
| `platform_malloc()`, `platform_free()` | The heap underneath isère's accounting allocator. Use the C library's `malloc` if it's thread-safe, otherwise `pvPortMalloc`. Avoid heap_3's critical sections where they are expensive: on the POSIX port they cost two syscalls per call, which halved QuickJS's throughput. |
| `platform_heap_size()` | The heap budget isère accounts against. "Free heap" and out-of-memory behaviour derive from it. |
| `platform_stack_watch()`, `platform_stack_used()` | The httpd task's stack high-water mark, reported at `/__metrics`. On FreeRTOS hardware it comes from `uxTaskGetStackHighWaterMark`. |
| `platform_watchdog_start(timeout_ms)`, `platform_watchdog_feed()` | The hardware watchdog: resets the board when it isn't fed for that long. Let it stand still while a debugger halts the processor. So fault handlers must wait in a plain loop, not at a breakpoint: flashing can leave the chip in debug mode, and a breakpoint then halts it, watchdog included. Leave both empty on a port without one. |
| `platform_watchdog_caused_reset()` | Whether the watchdog is why the board started, for `/__metrics` and the boot log. |

`src/watchdog.c` decides when to feed it: on each turn of the event loop, while JavaScript runs (which has its own deadline), and before each flash erase. It stops feeding while no JS engine can be started. Platform code that can hold up the httpd task for more than a few seconds without being stuck has to call `isere_watchdog_feed()` while it waits, as the DNS lookup in `portable/common/lwip/tcp.c` does.

### `tcp.c`: [`include/tcp.h`](include/tcp.h)

Sockets are non-blocking. A call that would block returns `ISERE_TCP_AGAIN`, and the event loop waits for readiness with `isere_tcp_poll()`.

The network stack is the port's own: its `platform_sources.cmake` and `platform_extras.cmake` add it, as the FRDM-K64F's do with lwIP (`3rdparty/lwip`). `tcp.h` includes `<poll.h>` for `poll()`'s types; where the system has none, the port has one in its `include/`.

| Function | Contract |
|---|---|
| `isere_tcp_socket_new()` | Returns a non-blocking socket. |
| `isere_tcp_accept(fd, ip, &port)` | Returns a non-blocking socket, or `ISERE_TCP_AGAIN`. The peer's address and port are how httpd recognises connections the server opened to itself. |
| `isere_tcp_connect()` | Returns 0, `ISERE_TCP_AGAIN` while connecting (completion is reported through `POLLOUT` and `isere_tcp_socket_last_error()`), or -1. |
| `isere_tcp_recv()`, `isere_tcp_write()` | Byte counts, `ISERE_TCP_AGAIN`, 0 on close (recv), or -1. They must not raise `SIGPIPE`. |
| `isere_tcp_local_port()` | The local port of a socket, for outbound connections. |
| `isere_tcp_is_local()` | Whether the device has that IPv4 address: how one of several finds itself in `nodes` (`isere.json`). |
| `isere_tcp_resolve()` | Host name to dotted IPv4. It may block briefly; `fetch` calls it once per request. |
| `isere_tcp_poll()` | `poll()` semantics, in milliseconds. The event loop computes the timeout from its timers, so the platform's timeout resolution is the timers' resolution. |
| `isere_tcp_is_initialized()` | Whether the network is up. httpd waits for it before listening. |

### `logger.c`, `rtc.c`

- **logger**: `error`, `warning`, `info` and `debug` with a tag and a format. Serialise output if other tasks also print.
- **rtc**: get and set the date and time.

The app has no file system: it, its static files and its assets are embedded in flash at build time.

### Persistent storage

`ISERE_WITH_STORAGE` (on when `isere.json` has `nodes`) gives isère's own code a few small named files that survive losing power: [`include/storage.h`](include/storage.h). Devices that share crons keep in it what they agreed on (`src/raft/store.c`); apps can't reach it.

```
include/storage.h                         what isère calls
 ├─ portable/<platform>/src/fs.c          a platform with a file system (Linux)
 └─ src/littlefs.c                        a board: isère brings the file system
     └─ portable/<board>/src/block_device.c   the board's driver
```

A port has one of the two files, and the build uses the one it finds:

- **`block_device.c`**, for a board with only something to keep data on: its chip's flash, a flash chip, an SD card, a USB drive. It implements the five functions of [`include/block_device.h`](include/block_device.h).
- **`fs.c`**, for a platform with a file system that can be trusted when the power goes: it implements `include/storage.h` itself. A file is then replaced whole or not at all, what was synced stays, and storage in use never becomes empty. FAT alone doesn't give that; use `block_device.c` for such a card.

| Function | Contract |
|---|---|
| `isere_block_device_init()` | Gets the device ready and fills in its sizes: `write_size`, `sector_size`, and whether it is `foreign`, a card or drive (below). It may wait for the device, a few seconds at most. Called at each open, so again after a failure. |
| `isere_block_device_read()` | Whole write units, into a buffer of any alignment. |
| `isere_block_device_write()` | Whole write units, at most `ISERE_STORAGE_CACHE_SIZE` bytes, from aligned RAM. On flash, to a range erased since it was last written. |
| `isere_block_device_erase()` | Makes one sector of flash writable. Never called on a card or drive, where isère overwrites a sector to blank it. |
| `isere_block_device_sync()` | Returns once everything before it survives losing power. |

They return `ISERE_BLOCK_DEVICE_OK`, `..._BAD_SECTOR` (of a write or erase: isère uses another sector) or `..._FAILED` (the device is gone or doesn't answer; isère leaves it alone until the storage is opened again). They are called from the httpd task: other tasks run while they wait, but no request is served, so none may wait without a limit.

How that maps to different devices:

| | Chip's flash (FRDM-K64F) | Flash chip (SPI NOR; Pico 2) | SD card | USB drive |
|---|---|---|---|---|
| `write_size` | 8 | 256, its page: a smaller one makes writes cross pages, which wrap | 512 | 512 or 4096, as it says |
| `ISERE_STORAGE_CACHE_SIZE` | 256 (default) | 256 (default) | 512 | its `write_size`, at least 512 |
| `sector_size` | 4 KB | 4 KB | a group of blocks, such as 4 KB | a group of at least 4 blocks |
| `erase` | erases | erases, and waits until it isn't busy | never called: return `FAILED` | the same |
| `sync` | nothing to do | nothing to do, if `write` waits until it isn't busy | the same | empties the drive's cache (SCSI `SYNCHRONIZE CACHE`) |
| `foreign` | 0 | 0 | 1 | 1 |
| Gone | can't be | `FAILED`, if it doesn't answer in time | `FAILED` | `FAILED` |

The first two exist. The Pico 2's firmware runs from the flash chip it stores on, so nothing else runs while the chip is busy, and its driver reads back what it wrote, since the chip doesn't report a worn sector. The other columns are how the interface is meant to be used, tested on simulated devices.

- **The area** has `ISERE_STORAGE_SIZE` bytes (`ISERE_STORAGE_KB`, 64 unless the board's `platform_features.cmake` sets another default with `set(ISERE_STORAGE_KB ... CACHE STRING "")`). It must be a whole number of sectors, at least 5, so 128 KB sectors need 640 KB. A file larger than `ISERE_STORAGE_CACHE_SIZE`, or than an eighth of a sector, takes whole sectors of its own, and replacing one needs room for both.
- **Where it goes:** in the flash the firmware is in, at the end, and the port must keep the firmware out of it, as the FRDM-K64F does in its linker script; flashing new firmware should leave it alone. On a card or drive, in a partition of its own, found by its type and never at a fixed place: the free space of someone's file system looks blank too.
- **Don't change its size or place once it is in use.** Opening it with another size fails with `ISERE_STORAGE_LAYOUT` and changes nothing, if it still starts or ends in the same place. If both moved, isère can't tell, and a device that isn't `foreign` is set up anew.
- **`ISERE_STORAGE_CACHE_SIZE`**, set in `platform_features.cmake`, is the largest `write_size` the board may meet. Three buffers of this size are always in RAM.
- **The board's drivers and libraries** (SPI, a USB host stack) go into its `platform_sources.cmake` and `platform_extras.cmake`, under `if(ISERE_WITH_STORAGE)`.
- **Flash with error correction (ECC)** may find an error in what was being written when the power went. Return such data as it is, with `OK`, and handle the fault or interrupt the chip raises for it: a read that fails would keep the storage from ever opening again. isère doesn't use what an interrupted write left.
- **What a file holds isn't checked** when it is read, only littlefs's own structures are: a file that must not be wrong needs a checksum of its own.
- **`foreign` is 1 for cards and drives**, which may lose part of the last writes, in any order, when the power goes. Such an area is only set up if it is blank (all `0x00` or `0xff`); otherwise opening it fails with `ISERE_STORAGE_FOREIGN` and changes nothing. So a partition with someone's files is safe, and one for isère has to be blanked first.
- **A replaced card or drive is empty storage.** isère can't tell it from a new board: whatever relies on the storage to remember has to notice that itself.
- **Storage in use is never formatted**, even if it is damaged. Only an area without isère's mark, which goes into its last sector once it is set up, becomes empty storage.
- **Writing flash can stop the whole board**, when the code runs from the same flash: no task and no interrupt runs meanwhile, so ticks are lost. On the FRDM-K64F, erasing a sector takes 13 ms, at most 113 ms (data sheet). Whatever isère does then has to run from RAM.
- littlefs is BSD-3-Clause: firmware built with it must carry its notice (`3rdparty/littlefs/LICENSE.md`).

[`tools/storage.sh`](tools/storage.sh) tests everything but `block_device.c`, on simulated flash, cards and drives: add a new board's geometry to it.

### Pitfalls the FRDM-K64F port found

The first port to run on hardware found these. Each is now fixed in shared code or easy to get right in a new port:

- **`main()`'s locals don't survive the scheduler.** On Cortex-M, `vTaskStartScheduler()` resets the main stack pointer and interrupts reuse `main()`'s frame. Anything a task keeps a pointer to must be static (`src/main.c` does this now).
- **`poll()` flags differ between socket layers.** `POLLOUT` is `0x4` on Linux but `0x2` in lwIP, where `0x4` is `POLLERR`. isère's `UV_POLLIN`/`UV_POLLOUT` now come from the socket layer's own headers; a hard-coded value makes every wait for writability hang.
- **`fetch` to `127.0.0.1` needs a loopback interface.** In lwIP that is `LWIP_HAVE_LOOPIF` and `LWIP_NETIF_LOOPBACK`; the reference verifier fetches its JWKS from `127.0.0.1`.
- **newlib-nano's `printf` has no `%zu` or 64-bit integers**, which `/__metrics` uses. Link full newlib (drop `--specs=nano.specs`), and give every task that prints a few KB more stack for it.
- **Size the heap for its largest block, not its total.** On a small heap, a 16 KB request buffer growing to 20 KB needs both at once. httpd now sizes buffers exactly and backs off when memory is fragmented, and answers 503 rather than a truncated 200 or a false 413 when it still can't.
- **A board can't be given environment variables.** Settings the tests expect (such as the 1 s handler deadline in `tests/e2e/lib/target.mjs`) are build options (`ISERE_HANDLER_TIMEOUT_MS`), which set the defaults in the code. On Linux the environment goes over them.
- **Set the wall clock.** JWT expiry needs real time; the K64F port starts SNTP after DHCP and waits up to 10 s for it before serving.

### Randomness and TLS

- **Randomness:** mbedTLS needs an entropy source (`include/isere_mbedtls_config.h`). On Linux it reads `/dev/urandom`. On a board, define `MBEDTLS_ENTROPY_HARDWARE_ALT` and implement `mbedtls_hardware_poll()`, for example from the K64F's random number generator (`portable/frdm-k64f/src/platform.c`).
- **HTTPS:** `fetch` needs CA certificates. Linux reads a file (`ISERE_CA_FILE`); a board needs them embedded.

## FreeRTOS configuration

`FreeRTOSConfig.h` holds only settings that differ from FreeRTOS's defaults (`3rdparty/FreeRTOS/include/FreeRTOS.h`), each with a comment saying why. Keep it that way in a new port: a setting that equals the default, or that nothing uses, doesn't belong in the file.

### What isère needs from the kernel

Very little.
- **Tasks:** the httpd task, created with `xTaskCreate`. It waits for the network with `vTaskDelay`. At shutdown it frees everything, then calls `platform_exit()`; it doesn't unwind the scheduler, because `vTaskEndScheduler` in the POSIX port can hang under valgrind on x86-64.
- **A mutex** in the logger.
- **The heap**, if `platform_malloc` uses `pvPortMalloc`.

JS timers run on the event loop. Both microcontroller ports run lwIP's `tcpip` thread with its FreeRTOS `sys_arch`. The FRDM-K64F has an Ethernet receive task and the Pico 2 has a USB networking task.

### Essential settings

Without these, isère doesn't build or doesn't work.

| Setting | Value | Why |
|---|---|---|
| `configUSE_PREEMPTION` | 1 | Required by FreeRTOS. With preemption off, Linux lost 5% throughput, and a request waiting on a 1 ms JS timer took 2.8 ms instead of 1.8 ms. On a board, other tasks (Ethernet, lwIP) must run while JS is busy. |
| `configUSE_IDLE_HOOK`, `configUSE_TICK_HOOK` | 0 | Required by FreeRTOS. isère has no hooks. |
| `configMAX_PRIORITIES` | ≥ 4 | The httpd task runs at `tskIDLE_PRIORITY + 2`. Your network stack may need more: on the FRDM-K64F lwIP's `tcpip` thread runs at `+4` and the Ethernet task at `+5`, so it uses 7. |
| `configMINIMAL_STACK_SIZE` | per port | Required. It sizes the idle tasks. |
| `configTICK_TYPE_WIDTH_IN_BITS` | `TICK_TYPE_WIDTH_32_BITS` | FreeRTOS **defaults to 16-bit ticks**, which wrap after 65 s at 1 kHz. |
| `configUSE_MUTEXES` | 1 | The logger's mutex. |
| `INCLUDE_vTaskDelay`, `INCLUDE_vTaskDelete` | 1 | The httpd task uses both. |
| `configASSERT(x)` | `assert(x)` | Kernel misuse fails loudly. It costs nothing measurable. |
| `configGENERATE_RUN_TIME_STATS`, `INCLUDE_xTaskGetIdleTaskHandle` | 1 | Only if `platform_busy_cpu_ns()` uses the idle tasks' run-time counters, as on the FRDM-K64F. Use a 64-bit `configRUN_TIME_COUNTER_TYPE` with a microsecond counter, so it doesn't wrap after 71 minutes. |

Your RTOS port and libraries add their own essentials. On the FRDM-K64F:
- **the port:** `configCPU_CLOCK_HZ`, `configPRIO_BITS`, `configKERNEL_INTERRUPT_PRIORITY`, `configMAX_SYSCALL_INTERRUPT_PRIORITY`, and the CMSIS names of its three interrupt handlers
- **lwIP's `sys_arch`:** recursive mutexes, counting semaphores, `INCLUDE_vTaskSuspend`

Find yours by grepping the port and the libraries for `config` and `INCLUDE_`.

### Effective settings: measure them

These change performance or memory. Choose each value from a measurement taken on the target, not from another port.

**Tick rate.** On Linux the tick is a signal that interrupts the httpd task. JS timers wait in `poll()`, which takes milliseconds, so the tick costs only idle CPU there:

| Linux, QuickJS, `wrk -c4` on `/` | Idle CPU | Throughput, p99 | Request waiting on a 1 ms JS timer |
|---|---:|---|---:|
| 1000 Hz | 4.1% | 94.1k req/s, 81 µs | 1.78 ms |
| **100 Hz** (chosen) | **1.5%** | 94.4k req/s, 79 µs | 1.83 ms |
| 10000 Hz | 12.0% | 90.8k req/s, 84 µs | 1.71 ms |

If your network stack counts timeouts in ticks, as lwIP does on the FRDM-K64F and Pico 2, the tick rate becomes the resolution of every JS timer and poll timeout. Keep 1000 Hz there. [`tools/freertos_measure.sh`](tools/freertos_measure.sh) produces this table for the Linux build.

**Stacks.** The httpd task's stack must hold the JS stack budget (`ISERE_JS_STACK_KB`) plus what isère itself uses: about 7 KB on 64-bit Linux, more while mbedTLS performs a handshake. Measure it from `device.httpd_stack_used` at `/__metrics` after exercising the suite; on FreeRTOS hardware that needs `INCLUDE_uxTaskGetStackHighWaterMark`. On 64-bit Linux:

| After | QuickJS | JerryScript |
|---|---:|---:|
| boot (prelude and every module compiled) | 21.1 KB | 5.9 KB |
| RS256 verification with the JWKS fetched over HTTPS | 36.4 KB | 9.7 KB |
| unbounded recursion, stopped at the 64 KB JS budget | 71.1 KB | 66.4 KB |

A 32-bit board needs less, but likely not half as much. The FRDM-K64F has a 20 KB httpd stack with a 14 KB budget. While sizing stacks, `configCHECK_FOR_STACK_OVERFLOW 2` (with a `vApplicationStackOverflowHook`) catches overflows on hardware.

### How the existing ports differ

| Difference | Reason |
|---|---|
| Tick rate | Linux uses 100 Hz and its `poll()` takes milliseconds. Both boards use 1000 Hz because lwIP counts its timeouts in ticks. |
| `configMAX_PRIORITIES` | Linux uses 4, FRDM-K64F uses 7, and Pico 2 uses 6. Both boards run the lwIP thread at `+4`. The K64F Ethernet task runs at `+5`, and the Pico 2 USB task runs at `+3`. |
| Clock and interrupt priority settings | Each microcontroller port sets these for its Cortex-M core. |
| Recursive mutexes, counting semaphores, `vTaskSuspend`, scheduler state | Used by lwIP on both boards. |
| Run-time stats | Linux reads the process CPU clock instead. |
| `configMINIMAL_STACK_SIZE`, `configSTACK_DEPTH_TYPE` | In the POSIX port the pthread stack is what counts. `platform_init()` sets it to `ISERE_HTTPD_TASK_STACK_SIZE` for every task. |

## Validating a port

The black-box suite in `tests/e2e/` runs against any running server:

```sh
ISERE_URL=http://<board-ip>:8080 node --test --test-concurrency=1 'tests/e2e/*.test.mjs'
node tools/bench.mjs --url http://<board-ip>:8080
```

- Build with `-DISERE_APP_DIRS="<repo>/examples/jwks/app;<repo>/tests/e2e/app"`, so the test endpoints are there.
- Tests that need the Linux build skip themselves; these use environment variables, valgrind or the server's output.
- [`tools/hil.sh`](tools/hil.sh) wraps build, flash, boot check, the suite and the benchmark for the FRDM-K64F (`--board frdm-k64f`, the default). Add a case to it for a new board.
- After a run, `/__metrics` shows `device.heap_min_free` and `device.httpd_stack_used`. They are the evidence that the heap and stack sizes fit.
