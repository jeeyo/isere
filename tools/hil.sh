#!/usr/bin/env bash
#
# Hardware-in-the-loop validation for isère on a board.
# Run tools/linux.sh first: it's the same test suite with a much faster loop.
#
#   build firmware -> flash over SWD -> wait for the board's network
#   -> wait for /__version to report this build -> node:test suite -> benchmark
#
# Boards:
#   frdm-k64f (default)  NXP FRDM-K64F through its OpenSDA USB port (SWD and UART in one
#                        cable), Ethernet to the LAN; the address comes from its UART log
#   pico2                Raspberry Pi Pico 2 through a CMSIS-DAP probe, and its own USB port
#                        bridged to the LAN (portable/pico2/USB_ETHERNET.md). Its standard
#                        firmware logs nothing, so set BOARD_HOST to its DHCP lease, which
#                        stays the same from build to build
#
# Usage: tools/hil.sh [options]
#   --board NAME          frdm-k64f (default) or pico2
#   --engine NAME         jerryscript (default), or quickjs on pico2
#   --skip-build          flash the existing build in build-<board>-<engine>/
#   --skip-flash          don't build or flash; test whatever is already running
#   --bench-duration SEC  wrk duration per concurrency level (default 30)
#   --bench-conns "N..."  concurrency levels (default "1 2 4")
#   --no-bench            skip the benchmark
#
# Environment overrides:
#   OPENOCD          openocd to use (default: the one on PATH)
#   HIL_SERIAL       the board's UART device (default: the only /dev/cu.usbmodem*)
#   HIL_PROBE        serial number of the debug probe to flash through. Set it when several
#                    are connected, or OpenOCD takes the first
#   BOARD_HOST       board address (frdm-k64f: read from the UART; pico2: required)
#   ISERE_NTP_SERVER time server to build in, where the board can't reach pool.ntp.org
#   ISERE_TEST_TLS_DIR  existing TLS fixture directory; embeds its ca.pem
#   BOARD_PORT       board HTTP port (default 8080)
#   HIL_RESULTS_DIR  where results go (default <repo>/hil-results)
#
# Exit codes: 0 passed, 1 tests failed, 2 build/flash/boot failed.

set -u

REPO="$(cd "$(dirname "$0")/.." && pwd)"

BOARD=frdm-k64f
ENGINE=
SKIP_BUILD=0
SKIP_FLASH=0
BENCH=1
BENCH_DURATION=30
BENCH_CONNS="1 2 4"

BOARD_HOST="${BOARD_HOST:-}"
BOARD_PORT="${BOARD_PORT:-8080}"

FLASH_TIMEOUT=60
ADDRESS_TIMEOUT=40
READY_TIMEOUT=30

while [ $# -gt 0 ]; do
  case "$1" in
    --board) BOARD="$2"; shift 2 ;;
    --engine|--runtime) ENGINE="$2"; shift 2 ;;
    --skip-build) SKIP_BUILD=1; shift ;;
    --skip-flash) SKIP_FLASH=1; SKIP_BUILD=1; shift ;;
    --bench-duration) BENCH_DURATION="$2"; shift 2 ;;
    --bench-conns) BENCH_CONNS="$2"; shift 2 ;;
    --no-bench) BENCH=0; shift ;;
    -h|--help) sed -n '3,30p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
  esac
done

case "$BOARD" in
  frdm-k64f) ENGINE="${ENGINE:-jerryscript}" ;;
  pico2) ENGINE="${ENGINE:-jerryscript}" ;;
  *) echo "unknown board: $BOARD (frdm-k64f or pico2)" >&2; exit 2 ;;
esac

BASE_URL="http://${BOARD_HOST:-unknown}:${BOARD_PORT}"
RESULTS_ROOT="${HIL_RESULTS_DIR:-${REPO}/hil-results}"
LOG_TAG=hil
BUILD_DIR="${BUILD_DIR:-${REPO}/build-${BOARD}-${ENGINE}}"

# shellcheck source=tools/common.sh
. "$REPO/tools/common.sh"

find_openocd() {
  if [ -n "${OPENOCD:-}" ]; then echo "$OPENOCD"; return 0; fi
  command -v openocd 2>/dev/null
}

find_serial() {
  if [ -n "${HIL_SERIAL:-}" ]; then echo "$HIL_SERIAL"; return 0; fi
  local devs n
  devs=$(ls /dev/cu.usbmodem* /dev/ttyACM* 2>/dev/null)
  n=$(printf '%s\n' "$devs" | grep -c .)
  [ "$n" -eq 1 ] && echo "$devs"
}

do_preflight() {
  local tools="curl awk node"
  [ $SKIP_BUILD -eq 1 ] || tools="$tools cmake make"
  # the board builds also find the toolchain in the repository's .toolchain/ folder
  if [ $SKIP_BUILD -eq 0 ] && ! ls -d "$REPO"/.toolchain/arm-gnu-toolchain-*/bin >/dev/null 2>&1; then
    tools="$tools arm-none-eabi-gcc"
  fi
  # shellcheck disable=SC2086
  require_tools $tools || return 1
  if [ $SKIP_FLASH -eq 0 ]; then
    OPENOCD_BIN="$(find_openocd)"
    [ -n "$OPENOCD_BIN" ] || { log "missing tools: openocd (see tools/README.md)"; return 1; }
  fi
}

do_build() {
  local ca_file=""
  local timeout_ms=1000
  if [ -n "${ISERE_TEST_TLS_DIR:-}" ]; then ca_file="$ISERE_TEST_TLS_DIR/ca.pem"; fi
  # some of the suite's outbound TLS handlers take it longer
  [ "$BOARD" != pico2 ] || timeout_ms=2000
  mkdir -p "$BUILD_DIR"
  ( cd "$BUILD_DIR" \
    && cmake "$REPO" -DISERE_BOARD="$BOARD" -DISERE_JS_ENGINE="$ENGINE" -DISERE_BUILD_ID="$BUILD_ID" \
       -DISERE_APP_DIRS="$REPO/examples/jwks/app;$REPO/tests/e2e/app" -DISERE_APP_CA_FILE="$ca_file" \
       -DISERE_BOARD_ENV="ISERE_HANDLER_TIMEOUT_MS=$timeout_ms" -DISERE_NTP_SERVER="${ISERE_NTP_SERVER:-}" -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
    && make -j"$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)" ) > "$RESULTS/build.log" 2>&1
}

start_serial() {
  local dev
  dev="$(find_serial)"
  if [ -z "$dev" ]; then
    log "no unique UART found; set HIL_SERIAL to capture device logs"
    return 0
  fi
  log "capturing $dev to serial.log"
  # configure and read on the same descriptor; macOS resets settings when the port closes
  ( stty 115200 raw -echo 2>/dev/null; exec cat ) < "$dev" > "$RESULTS/serial.log" 2>/dev/null &
  CLEANUP_PIDS="$CLEANUP_PIDS $!"
}

do_flash() {
  local elf="$BUILD_DIR/isere.elf"
  [ -f "$elf" ] || { log "no firmware at $elf"; return 1; }
  set -- -f interface/cmsis-dap.cfg
  [ -z "${HIL_PROBE:-}" ] || set -- "$@" -c "adapter serial $HIL_PROBE"
  case "$BOARD" in
    # a blank or crashed K64F may be reset-looping: halt it through the MDM-AP first
    frdm-k64f) set -- "$@" -c "transport select swd" -f target/kx.cfg -c "adapter speed 4000" \
      -c init -c "kinetis mdm halt" -c "program $elf verify" -c "reset run" -c shutdown ;;
    pico2) set -- "$@" -f target/rp2350.cfg -c "adapter speed 5000" -c "program $elf verify reset exit" ;;
  esac
  run_with_timeout "$FLASH_TIMEOUT" "$OPENOCD_BIN" "$@" \
    > "$RESULTS/openocd.log" 2>&1 && grep -q "Verified OK" "$RESULTS/openocd.log"
}

# the FRDM-K64F prints "isere: ip A.B.C.D" on its UART once DHCP has answered
do_wait_address() {
  local deadline=$(( $(date +%s) + ADDRESS_TIMEOUT )) ip
  while [ "$(date +%s)" -lt "$deadline" ]; do
    ip="$(tr -d '\r' < "$RESULTS/serial.log" 2>/dev/null | sed -n 's/^isere: ip \([0-9.]*\)$/\1/p' | tail -1)"
    if [ -n "$ip" ]; then
      BOARD_HOST="$ip"
      BASE_URL="http://${BOARD_HOST}:${BOARD_PORT}"
      log "board address $BOARD_HOST (DHCP)"
      return 0
    fi
    sleep 1
  done
  log "no \"isere: ip\" line on the UART after ${ADDRESS_TIMEOUT}s"
  return 1
}

log "board $BOARD, build $BUILD_ID, engine $ENGINE, results in $RESULTS"

if [ "$BOARD" = pico2 ] && [ -z "$BOARD_HOST" ]; then
  fail 2 preflight "set BOARD_HOST to the Pico 2's address (its DHCP lease, hostname isere-pico2)"
fi
step preflight do_preflight || fail 2 preflight "required tools are missing"

if [ $SKIP_FLASH -eq 1 ]; then
  [ -n "$BOARD_HOST" ] || fail 2 wait-ready "--skip-flash needs BOARD_HOST for $BOARD"
  # test whatever is running, so take its build ID as the expected one
  BUILD_ID="$(curl -s -m 5 "$BASE_URL/__version" | sed -n 's/.*"build":"\([^"]*\)".*/\1/p')"
  [ -n "$BUILD_ID" ] || fail 2 wait-ready "nothing answered $BASE_URL/__version"
else
  if [ $SKIP_BUILD -eq 0 ]; then
    step build do_build || fail 2 build "firmware build failed, see build.log"
  else
    BUILD_ID="$(sed -n 's/^ISERE_BUILD_ID:STRING=//p' "$BUILD_DIR/CMakeCache.txt" 2>/dev/null)"
    [ -n "$BUILD_ID" ] || fail 2 build "no existing build in $BUILD_DIR"
  fi
  start_serial
  step flash do_flash || fail 2 flash "openocd could not program the board, see openocd.log"
  if [ -z "$BOARD_HOST" ]; then
    step wait-address do_wait_address || fail 2 wait-address "board did not report a DHCP address, see serial.log"
  fi
fi

step wait-ready wait_for_build "$READY_TIMEOUT" || fail 2 wait-ready "board did not serve this build's /__version"

step tests run_tests "ISERE_URL=$BASE_URL" || fail 1 tests "tests failed, see tests.log"

if [ $BENCH -eq 1 ]; then
  step bench run_bench "$BENCH_DURATION" "$BENCH_CONNS" || fail 1 bench "benchmark failed, see bench-*.txt and serial.log"
fi

pass
