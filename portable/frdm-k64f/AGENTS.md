# FRDM-K64F

Working with isère on the NXP FRDM-K64F: building, flashing, reading its log, debugging. How every isère app works is in the root [`AGENTS.md`](../../AGENTS.md); how this port is built is in [`PORTING.md`](../../PORTING.md).

| | |
|---|---|
| MCU | Kinetis K64F: Cortex-M4F at 120 MHz, 1 MB flash, 256 KB SRAM (64 KB SRAM_L + 192 KB SRAM_U) |
| JS engine | **JerryScript only**, the default here: QuickJS runs out of memory parsing the prelude |
| Memory | 96 KB JerryScript arena (`JERRY_GLOBAL_HEAP_SIZE`), about 85 KB of C heap left; FreeRTOS heap_5 over SRAM_L and the rest of SRAM_U |
| Network | on-board Ethernet (KSZ8081 PHY, 10/100), lwIP 2.2.1, DHCP then SNTP from `pool.ntp.org` |
| Connections | 4 (`ISERE_TCP_MAX_CONNECTIONS`) |
| Debug and log | the **OpenSDA** USB port ("SDA"): CMSIS-DAP for SWD, and a virtual COM port for the UART at 115200 baud |
| Validated | the e2e suite passes on hardware through `tools/hil.sh` (`BENCHMARK.md` has the numbers) |

## What you need

```
computer ──USB── the "SDA" port (power, SWD, UART)       ← not the K64F's own USB port
LAN ──Ethernet── the RJ45 (DHCP, and a route to an NTP server)
```

- `cmake`, `node` (22+), `openocd` (stock builds have `target/kx.cfg`; on macOS `brew install cmake node open-ocd`).
- `arm-none-eabi-gcc`: on `PATH`, in `ARM_TOOLCHAIN_PATH`, or Arm's release unpacked into the repository's ignored `.toolchain/`.
- Submodules: `3rdparty/FreeRTOS 3rdparty/jerryscript 3rdparty/lwip 3rdparty/mbedtls` (an app: in the npm package). NXP's SDK files the port needs are vendored in `sdk/`.

## Build

```sh
cmake -B build-k64f -DISERE_BOARD=frdm-k64f
cmake --build build-k64f -j
```

- isère's own firmware is `build-k64f/isere.elf`; an app's is `build-k64f/<target>.elf` (the first argument of `isere_add_app`). Each build also writes `<target>.bin` (raw image) and `<target>.map`.
- The link prints memory use per region (`--print-memory-usage`): `m_text` is flash (1 MB), `m_data_2` is SRAM_U. Flash is the limit to watch as an app grows: isère with JerryScript takes about 600 KB.
- The board is fixed per build directory (the toolchain is cached); use a new directory for another board.
- `-DISERE_BOARD_ENV="NAME=value;..."` compiles settings in, applied with `setenv()` at boot: a board has no environment variables (`tools/hil.sh` sets the 1 s test deadline this way).
- Configure with `-DISERE_NTP_SERVER=<hostname-or-ip>` to use a reachable local NTP server on networks that block public NTP. The default is `pool.ntp.org`.

## Flash and run

```sh
openocd -f interface/cmsis-dap.cfg -c "transport select swd" -f target/kx.cfg \
  -c init -c "kinetis mdm halt" -c "program build-k64f/<target>.elf verify" -c "reset run" -c shutdown
```

- `kinetis mdm halt` stops the chip through the Kinetis MDM-AP first, so this works even when the running firmware is crashed or reset-looping. Expect `** Verified OK **`.
- Reset without flashing: the same command with only `-c init -c "reset run" -c shutdown`.
- Copying the `.bin` to the OpenSDA mass-storage drive also flashes, but gives no verify step and no recovery from a stuck chip; prefer OpenOCD.

## The log (UART)

The UART is OpenSDA's virtual COM port, `/dev/cu.usbmodem*` on macOS, `/dev/ttyACM*` on Linux. On macOS a port's settings reset when its last handle closes, so configure and read on one handle:

```sh
(stty -f /dev/cu.usbmodem* 115200 raw -echo; exec cat) < /dev/cu.usbmodem*      # macOS
```

A healthy boot, in order:

```
isere: FRDM-K64F, 120 MHz, build <build id>, heap <bytes> bytes
isere: PHY id 0x0022, MAC 02:xx:xx:xx:xx:xx      MAC derived from the chip's unique ID: stable per board
isere: link up, 100 full duplex                  (or: link down, when the cable or switch port is the problem)
isere: ip A.B.C.D                                DHCP answered
isere: clock set by SNTP                         (or: no SNTP answer, the clock is time since boot, and crons wait; after 10 s)
[httpd] <name> <version> listening on port 8080 (jerryscript)
```

After that, each request logs one NDJSON line. If it stops at `link up` and never prints `isere: ip`, DHCP isn't being answered: check the switch port, VLANs and any MAC filtering on the router before suspecting the firmware.

## Debugging

**Faults print and stop.** A hard fault (and MemManage, BusFault, UsageFault, unexpected interrupts) prints `isere: hard fault` with `pc`, `lr`, `psr`, `r0`, `r1`, `r12`, `cfsr`, `hfsr`, `mmfar`, `bfar` and the task name, then stops (`src/syscalls.c`). The watchdog resets the board within 15 seconds, unless a debugger has halted it. To keep a stopped board as it is, set a breakpoint on `board_fault`, or build with `-DISERE_BOARD_ENV=ISERE_WATCHDOG_MS=0`. A stack overflow prints `isere: stack overflow in task <name>` (`configCHECK_FOR_STACK_OVERFLOW 2`). Map `pc` and `lr` to source with:

```sh
arm-none-eabi-addr2line -f -e build-k64f/<target>.elf 0x<pc> 0x<lr>
```

**A board that reboots by itself, with no fault printed,** may have been reset by the watchdog, or have a power problem: ask the chip why it reset. The Reset Control Module keeps the cause; read it over SWD without halting:

```sh
openocd -f interface/cmsis-dap.cfg -c "transport select swd" -f target/kx.cfg \
  -c init -c "mdb 0x4007F000 2" -c shutdown       # RCM_SRS0, RCM_SRS1
```

| Byte | Bit | Cause |
|---|---|---|
| SRS0 | `0x80` POR | power-on: the supply went away |
| SRS0 | `0x40` PIN | the reset pin: the reset button, or OpenSDA resetting the target (also what `reset run` does) |
| SRS0 | `0x20` WDOG | isère's watchdog: the firmware hung, crashed or couldn't start a JS engine. `device.watchdog_reset` in `/__metrics` is `true`, and the boot log says so |
| SRS0 | `0x04` LOC, `0x08` LOL | clock lost |
| SRS0 | `0x02` LVD | low-voltage detect: the supply sagged |
| SRS1 | `0x04` SW, `0x02` LOCKUP, `0x08` MDM_AP | software reset, core lockup, debugger reset |

POR with LVD (`0x82`), or repeated PIN resets you didn't cause, mean **power**: the board and its Ethernet PHY draw more once the link is up, and a weak USB port, hub or cable browns it out. Use another cable, plug straight into the computer or a powered hub, or power it from 5 V.

**Step through code** with GDB over OpenOCD:

```sh
openocd -f interface/cmsis-dap.cfg -c "transport select swd" -f target/kx.cfg     # serves GDB on :3333
arm-none-eabi-gdb build-k64f/<target>.elf -ex "target extended-remote :3333" -ex "monitor reset halt"
```

FreeRTOS tasks show as one thread; `info frame` and `bt` work in the current task. Build `-DCMAKE_BUILD_TYPE=Debug` for readable stepping (it is larger and slower than the default `RelWithDebInfo`).

**From the network:** `/__metrics` gives `device.heap_min_free`, `device.httpd_stack_used` and `js.heap_used`; the JS heap must stay well under 96 KB.

## Testing on the board

```sh
tools/hil.sh                                     # build, flash, boot check, the e2e suite, wrk
tools/hil.sh --no-bench                          # without the benchmark
BOARD_HOST=<ip> tools/hil.sh --skip-flash        # re-test what is already flashed
ISERE_URL=http://<ip>:8080 node --test --test-concurrency=1 'tests/e2e/*.test.mjs'   # the suite alone
```

`hil.sh` reads the board's address from the `isere: ip` line, and won't test until `/__version` reports the build it just flashed. Results go to `hil-results/<build id>/` ([`tools/README.md`](../../tools/README.md)). To check a firmware's outbound access from the board itself (for example a firewall), the e2e app has `GET /__test/fetch?url=<url>`.

### Flash storage and distributed cron

The flash probe uses the same littlefs port as distributed cron and runs without Ethernet:

```sh
cmake -S tests/storage/board -B build-k64f-storage
cmake --build build-k64f-storage -j
```

Flash `build-k64f-storage/isere_storage_hil.elf` and watch the UART. The probe writes and syncs 500 numbered records to `hil-probe` in the storage reservation. Reset or power-cycle while it is printing `storage probe synced` lines. The next boot checks the entire recovered record before printing `storage probe recovered` and starting another batch. The recovered sequence must be at least as large as the last sequence reported synced.

For a mixed cluster, use the board's DHCP address and two Linux Raft listeners reachable from the board. The two Linux processes may share an IP address if they use distinct Raft and HTTP ports and distinct `ISERE_STORAGE_DIR` directories. Build the same cron app with the same `ISERE_NODES_KEY` for both platforms, and use the same `nodes` list. If the Linux binaries are in a container, publish their Raft ports on the laptop's LAN interface.

Start the board and both Linux peers, and check `/__metrics` on all three for one leader and three voting members. Stop a Linux peer and check that the board and the other Linux peer still share a leader and run crons. Restart the board while both Linux peers are up, then check that it rejoins and the cluster keeps advancing. When exercising replacement, erase only the board's test storage reservation and verify that it catches up before `nodes.voting` turns true.

In a run with one FRDM-K64F and two Linux processes, the board led and completed a cron with one Linux peer stopped. Four concurrent clients completed 506 HTTP requests during the test. The board reported a minimum of 91,109 bytes of C heap free and 4,728 bytes of HTTP task stack used. The Linux peers completed the next cron when the board was halted. After its storage was erased, the board caught up, regained its vote, and helped elect a leader with one Linux peer stopped.

## Known quirks

- **OpenSDA firmware.** A board still running the 2014 mbed interface firmware can drop off USB after a failed transfer; replug it. DAPLink `k20dx_frdmk64f_0x5000` builds don't start under that firmware's 2014 bootloader (v0201): keep the mbed interface firmware on such a board.
- **The CPU never sleeps.** There is no idle hook or tickless idle, so FreeRTOS's idle task spins and the board draws about the same power idle as under load.
- **HTTPS `fetch` fails unless the app embeds a CA:** the board has no file system to read one from. Give `isere_add_app` a `CA_FILE` ([CA certificates](../../AGENTS.md#ca-certificates)); plain HTTP always works.
- **Persistent storage reserves the last 64 KB of flash by default** (`ISERE_STORAGE_KB`). While the flash driver writes or erases (13 ms a sector, at most 113 ms), the whole board stands still. `program` leaves the reservation alone. The flash probe recovered intact records on hardware after resets during writes.
- **Cluster builds reserve lwIP sockets for Raft** in addition to the app's four HTTP connections. The reservation is sized from the number of devices in the manifest.
- **Only 4 connections:** more are queued or answered 503, and a slow client holds one.
