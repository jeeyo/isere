#!/usr/bin/env bash
#
# Tests persistent storage (ISERE_WITH_STORAGE): include/storage.h on files and on simulated
# flash, cards and drives that lose power (tests/storage), and littlefs's own tests, losing
# power at every write, with the FRDM-K64F's flash geometry.
# Runs on Linux and macOS; needs cmake, make, a C compiler, 3rdparty/littlefs, and Python with
# the toml package (python3-toml) or Python 3.15+.
#
# Usage: tools/storage.sh [isere|littlefs]     (default: both)
#
# Environment overrides:
#   STORAGE_BUILD_DIR  where to build (default <repo>/build-storage)
#   JOBS               suites to run at once (default: the number of CPUs)
#
# Exit codes: 0 passed, 1 tests failed, 2 build failed.

set -u

REPO="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${STORAGE_BUILD_DIR:-$REPO/build-storage}"
JOBS="${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}"
WHAT="${1:-all}"
case "$WHAT" in
  all|isere|littlefs) ;;
  -h|--help) sed -n '3,16p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
  *) echo "unknown suite: $WHAT (isere or littlefs)" >&2; exit 2 ;;
esac

# the K64F's program flash: 8-byte writes, 4 KB sectors. 1 MB of it, not the little a board
# sets aside, because littlefs's own tests need the room
GEOMETRY='{8,8,4096,256}'

LOGS="$BUILD/logs"
rm -rf "$LOGS"
mkdir -p "$LOGS"
: > "$LOGS/plan"

if [ "$WHAT" != littlefs ]; then
  { cmake -S "$REPO/tests/storage" -B "$BUILD/isere" && cmake --build "$BUILD/isere" -j"$JOBS"; } \
    > "$LOGS/build-isere.log" 2>&1 || { tail -30 "$LOGS/build-isere.log"; echo "tests/storage: build failed"; exit 2; }
  rm -rf "$BUILD/files"
  echo "storage-files $BUILD/isere/storage-files $BUILD/files 1 2000" >> "$LOGS/plan"
  # cache size, kind, write size, sector size, sectors: the FRDM-K64F, serial NOR flash, the
  # fewest sectors, others, large sectors, the Pico 2 with shared crons; an SD card or USB drive, the fewest sectors, a drive
  # with 4 KB blocks
  for device in "256 flash 8 4096 16" "256 flash 256 4096 15" "256 flash 8 4096 5" "256 flash 8 2048 32" "256 flash 32 131072 5" "512 flash 256 4096 16" \
                "512 block 512 4096 16" "512 block 512 4096 5" "4096 block 4096 16384 8"; do
    for seed in 1 2 3; do
      echo "storage-device-${device// /-}-seed$seed $BUILD/isere/storage-device-$device $seed 8000" >> "$LOGS/plan"
    done
  done
fi

if [ "$WHAT" != isere ]; then
  mkdir -p "$BUILD/littlefs"
  if ! python3 -c 'import toml' 2>/dev/null; then
    if ! python3 -c 'import sys; sys.exit(sys.version_info < (3, 15))'; then
      echo "littlefs: its test scripts need Python's toml package (python3-toml), or Python 3.15+"
      exit 2
    fi
    export PYTHONPATH="$REPO/tests/storage/python"
  fi
  PYTHONDONTWRITEBYTECODE=1 \
    make -C "$REPO/3rdparty/littlefs" BUILDDIR="$BUILD/littlefs" -j"$JOBS" test-runner \
    > "$LOGS/build-littlefs.log" 2>&1 || { tail -30 "$LOGS/build-littlefs.log"; echo "littlefs: build failed"; exit 2; }
  for f in "$REPO"/3rdparty/littlefs/tests/test_*.toml; do
    t="$(basename "$f" .toml)"
    echo "littlefs-${t#test_} $BUILD/littlefs/runners/test_runner $t -G$GEOMETRY --powerloss=none,linear" >> "$LOGS/plan"
  done
fi

# one suite per line of the plan: its name, then its command (no argument has spaces)
run_suite() {
  local logs="$1" name="$2" start rc
  shift 2
  start=$(date +%s)
  "$@" > "$logs/$name.log" 2>&1
  rc=$?
  if [ $rc -eq 0 ]; then
    echo "ok    $name ($(( $(date +%s) - start )) s)"
  else
    echo "FAIL  $name (exit $rc), see $logs/$name.log"
    tail -5 "$logs/$name.log" | sed 's/^/        /'
    return 1
  fi
}
export -f run_suite

if xargs -P "$JOBS" -L 1 bash -c 'run_suite "$@"' _ "$LOGS" < "$LOGS/plan"; then
  echo "PASSED: $(wc -l < "$LOGS/plan" | tr -d ' ') suites"
else
  echo "FAILED"
  exit 1
fi
