#!/usr/bin/env bash
#
# Checks the type declarations in types/: tests/types against them, and the example apps with
# the jsconfig.json they have. Needs Node; npx fetches TypeScript (TSC=<tsc> uses another).
set -eu

cd "$(dirname "$0")/.."
TSC="${TSC:-npx --yes --package typescript@7.1.2 tsc}"

status=0
for project in tests/types/tsconfig.json examples/*/jsconfig.json; do
  echo "== $project"
  # the declarations themselves too, which an editor skips
  $TSC -p "$project" --skipLibCheck false || status=1
done
exit $status
