#!/usr/bin/env bash
#
# Tests dqlite's Raft core (ISERE_WITH_RAFT, 3rdparty/dqlite) with its own tests, on its
# simulated cluster. What keeps its state is tested by tools/storage.sh.
# Runs on Linux and macOS; needs cmake, make and a C compiler.
#
# Usage: tools/raft.sh
#
# Environment overrides:
#   RAFT_BUILD_DIR  where to build (default <repo>/build-raft)
#   JOBS            suites to run at once (default: the number of CPUs)
#
# Exit codes: 0 passed, 1 tests failed, 2 build failed.

set -u

REPO="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${RAFT_BUILD_DIR:-$REPO/build-raft}"
JOBS="${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}"
case "${1:-}" in
  "") ;;
  -h|--help) sed -n '3,13p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
  *) echo "unknown option: $1" >&2; exit 2 ;;
esac

LOGS="$BUILD/logs"
rm -rf "$LOGS"
mkdir -p "$LOGS"
: > "$LOGS/plan"

{ cmake -S "$REPO/tests/raft" -B "$BUILD/raft" && cmake --build "$BUILD/raft" -j"$JOBS"; } \
  > "$LOGS/build-raft.log" 2>&1 || { tail -30 "$LOGS/build-raft.log"; echo "raft: build failed"; exit 2; }
for t in unit integration fuzzy; do
  echo "raft-$t $BUILD/raft/raft-$t" >> "$LOGS/plan"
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
