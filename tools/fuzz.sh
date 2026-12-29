#!/usr/bin/env bash
#
# Fuzzes the in-place HTTP parser, the WebSocket frame parser and the Postgres protocol with libFuzzer
# and AddressSanitizer, each for the given time.
# Usage: tools/fuzz.sh [seconds]   (default 60 each; needs clang)
set -eu
REPO="$(cd "$(dirname "$0")/.." && pwd)"
SECONDS_TO_RUN="${1:-60}"
OUT="${FUZZ_OUT:-$REPO/build-fuzz}"

# target, source under src/, seed corpus under tests/fuzz/
fuzz() {
  local name="$1" src="$2" seeds="$3"
  mkdir -p "$OUT/corpus_$name"
  clang -g -O1 -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=undefined \
    -I"$REPO/include" "$REPO/src/$src" "$REPO/tests/fuzz/fuzz_$name.c" \
    -o "$OUT/fuzz_$name" -lm
  echo "== fuzz_$name"
  "$OUT/fuzz_$name" -max_total_time="$SECONDS_TO_RUN" -max_len=4096 \
    -artifact_prefix="$OUT/${name}_" "$OUT/corpus_$name" "$REPO/tests/fuzz/$seeds"
}

fuzz http_parser http_parser.c corpus
fuzz ws_frame ws.c corpus_ws
fuzz pg pg.c corpus_pg
