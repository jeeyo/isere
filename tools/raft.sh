#!/usr/bin/env bash
#
# Tests the libraries ISERE_WITH_RAFT builds in, with their own test suites:
# dqlite's Raft core (3rdparty/dqlite) on its simulated cluster, and littlefs
# (3rdparty/littlefs) losing power at every write, with the FRDM-K64F's flash geometry.
# Runs on Linux and macOS; needs cmake, make, a C compiler, and Python with the
# toml package (python3-toml) or Python 3.15+.
#
# Then isère's own storage for Raft (src/raft/store.c) on a disk that loses power.
#
# Usage: tools/raft.sh [raft|littlefs]     (default: both)
#        tools/raft.sh cluster             three isère processes that are killed, paused and
#                                          cut off from each other (tests/raft/cluster.test.mjs);
#                                          Linux, with Node.js and the submodules of the Linux build
#
# Environment overrides:
#   RAFT_BUILD_DIR  where to build (default <repo>/build-raft)
#   JOBS               suites to run at once (default: the number of CPUs)
#   JS_RUNTIME         engine of the cluster's nodes (default quickjs)
#   RAFT_CHAOS_SECONDS, RAFT_CHAOS_SEED  see tests/raft/cluster.test.mjs
#
# Exit codes: 0 passed, 1 tests failed, 2 build failed.

set -u

REPO="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${RAFT_BUILD_DIR:-$REPO/build-raft}"
JOBS="${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}"
WHAT="${1:-all}"
case "$WHAT" in
  all|raft|littlefs|cluster) ;;
  -h|--help) sed -n '3,24p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
  *) echo "unknown suite: $WHAT (raft, littlefs or cluster)" >&2; exit 2 ;;
esac

# the K64F's program flash: 8-byte writes, 4 KB sectors. 1 MB of it, not the little a board
# will have, because littlefs's own tests need the room
GEOMETRY='{8,8,4096,256}'

LOGS="$BUILD/logs"
rm -rf "$LOGS"
mkdir -p "$LOGS"
: > "$LOGS/plan"

if [ "$WHAT" = cluster ]; then
  # with the sanitizers: a node that touches memory it shouldn't ends, and the test fails
  SANITIZE="-fsanitize=address,undefined"
  { cmake -S "$REPO" -B "$BUILD/cluster" -DISERE_WITH_RAFT=ON -DISERE_RAFT_TEST=ON \
      -DJS_RUNTIME="${JS_RUNTIME:-quickjs}" -DISERE_BUILD_ID=raft-test \
      -DCMAKE_C_FLAGS="$SANITIZE -fno-sanitize-recover=undefined -g -O1" \
      -DCMAKE_EXE_LINKER_FLAGS="$SANITIZE" \
    && cmake --build "$BUILD/cluster" -j"$JOBS"; } \
    > "$LOGS/build-cluster.log" 2>&1 || { tail -30 "$LOGS/build-cluster.log"; echo "cluster: build failed"; exit 2; }
  # this check moves local variables off the stack, whose depth JerryScript measures by them
  if [ "${JS_RUNTIME:-quickjs}" = jerryscript ]; then
    export ASAN_OPTIONS="detect_stack_use_after_return=0"
  fi
  ISERE_BUILD_DIR="$BUILD/cluster" node --test --test-reporter=spec "$REPO/tests/raft/cluster.test.mjs" \
    2>&1 | tee "$LOGS/cluster.log" | grep -v '"t":'
  [ "${PIPESTATUS[0]}" -eq 0 ] || { echo "FAILED"; exit 1; }
  echo "PASSED"
  exit 0
fi

if [ "$WHAT" != littlefs ]; then
  { cmake -S "$REPO/tests/raft" -B "$BUILD/raft" && cmake --build "$BUILD/raft" -j"$JOBS"; } \
    > "$LOGS/build-raft.log" 2>&1 || { tail -30 "$LOGS/build-raft.log"; echo "raft: build failed"; exit 2; }
  for t in unit integration fuzzy; do
    echo "raft-$t $BUILD/raft/raft-$t" >> "$LOGS/plan"
  done
  echo "raft-store $BUILD/raft/raft-store" >> "$LOGS/plan"
fi

if [ "$WHAT" != raft ]; then
  mkdir -p "$BUILD/littlefs"
  if ! python3 -c 'import toml' 2>/dev/null; then
    if ! python3 -c 'import sys; sys.exit(sys.version_info < (3, 15))'; then
      echo "littlefs: its test scripts need Python's toml package (python3-toml), or Python 3.15+"
      exit 2
    fi
    export PYTHONPATH="$REPO/tests/raft/python"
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
