#!/usr/bin/env bash
#
# Tests dqlite's Raft core (ISERE_WITH_RAFT, 3rdparty/dqlite) with its own tests, on its
# simulated cluster, and isère's store for its state (src/raft/store.c) on storage that loses
# power: the worst that include/storage.h allows, and littlefs on simulated flash and cards.
# Also exercises cluster formation and replacement after storage loss with a simulated transport.
# The storage itself is tested by tools/storage.sh.
# Runs on Linux and macOS; needs cmake, make, a C compiler and 3rdparty/littlefs.
#
# Usage: tools/raft.sh            those
#        tools/raft.sh cluster    three isère processes that are killed, paused and cut off from
#                                 each other (tests/raft/cluster.test.mjs); Linux, with Node.js
#                                 and the submodules of the Linux build
#        tools/raft.sh crons      the same with nodes that share crons (tests/cron/nodes)
#
# Environment overrides:
#   RAFT_BUILD_DIR  where to build (default <repo>/build-raft)
#   JOBS            suites to run at once (default: the number of CPUs)
#   JS_ENGINE       engine of the cluster's nodes (default quickjs)
#   RAFT_CHAOS_SECONDS, RAFT_CHAOS_SEED  see tests/raft/cluster.test.mjs
#   CRON_CHAOS_SECONDS  see tests/cron/nodes/nodes.test.mjs
#
# Exit codes: 0 passed, 1 tests failed, 2 build failed.

set -u

REPO="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${RAFT_BUILD_DIR:-$REPO/build-raft}"
JOBS="${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}"
WHAT="${1:-all}"
case "$WHAT" in
  all|cluster|crons) ;;
  -h|--help) sed -n '3,22p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
  *) echo "unknown suite: $WHAT (none, cluster or crons)" >&2; exit 2 ;;
esac

LOGS="$BUILD/logs"
rm -rf "$LOGS"
mkdir -p "$LOGS"
: > "$LOGS/plan"

if [ "$WHAT" != all ]; then
  if [ "$WHAT" = cluster ]; then
    SOURCE="$REPO"
    TESTS="$REPO/tests/raft/cluster.test.mjs"
    OPTIONS="-DISERE_WITH_RAFT=ON -DISERE_RAFT_TEST=ON"
  else
    SOURCE="$REPO/tests/cron/nodes"
    TESTS="$REPO/tests/cron/nodes/nodes.test.mjs"
    OPTIONS="-DISERE_NODES_KEY=for-these-tests-only"
  fi
  # With the sanitizers: a node that touches memory it shouldn't ends, and the test fails. Not
  # QuickJS, whose frames they make too large for the stack it is given.
  SANITIZE="-fsanitize=address,undefined"
  # shellcheck disable=SC2086
  { cmake -S "$SOURCE" -B "$BUILD/$WHAT" $OPTIONS \
      -DISERE_JS_ENGINE="${JS_ENGINE:-quickjs}" -DISERE_BUILD_ID=raft-test \
      -DCMAKE_C_FLAGS="$SANITIZE -fno-sanitize-recover=undefined -g -O1" \
      -DCMAKE_EXE_LINKER_FLAGS="$SANITIZE" -DISERE_QUICKJS_OPTIONS=-fno-sanitize=all \
    && cmake --build "$BUILD/$WHAT" -j"$JOBS"; } \
    > "$LOGS/build-$WHAT.log" 2>&1 || { tail -30 "$LOGS/build-$WHAT.log"; echo "$WHAT: build failed"; exit 2; }
  # this check moves local variables off the stack, whose depth the engines measure by them
  export ASAN_OPTIONS="detect_stack_use_after_return=0"
  ISERE_BUILD_DIR="$BUILD/$WHAT" node --test --test-reporter=spec "$TESTS" \
    2>&1 | tee "$LOGS/$WHAT.log" | grep -v '"t":'
  [ "${PIPESTATUS[0]}" -eq 0 ] || { echo "FAILED"; exit 1; }
  echo "PASSED"
  exit 0
fi

{ cmake -S "$REPO/tests/raft" -B "$BUILD/raft" && cmake --build "$BUILD/raft" -j"$JOBS"; } \
  > "$LOGS/build-raft.log" 2>&1 || { tail -30 "$LOGS/build-raft.log"; echo "raft: build failed"; exit 2; }
for t in unit integration fuzzy; do
  echo "raft-$t $BUILD/raft/raft-$t" >> "$LOGS/plan"
done
echo "raft-store $BUILD/raft/raft-store" >> "$LOGS/plan"
echo "raft-cron-capacity $BUILD/raft/raft-store-device-512 flash 8 4096 16 cron-capacity" >> "$LOGS/plan"
echo "raft-join $BUILD/raft/raft-join 1 1000" >> "$LOGS/plan"
echo "raft-join-any-loss $BUILD/raft/raft-join 1 1000 any" >> "$LOGS/plan"
# cache size, kind, write size, sector size, sectors: the FRDM-K64F, serial NOR flash, an SD card
for device in "256 flash 8 4096 16" "256 flash 256 4096 64" "512 block 512 4096 64"; do
  for seed in 1 2; do
    echo "raft-store-${device// /-}-seed$seed $BUILD/raft/raft-store-device-$device $seed 20000" >> "$LOGS/plan"
  done
done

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
