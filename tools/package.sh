#!/usr/bin/env bash
#
# Builds isère's npm package, which is how an app gets isère: build-package/jeeyo-isere-<version>.tgz,
# with the version in package.json. CI publishes it when a version tag is pushed.
#
# The package is staged in build-package/isere: isère's tracked files that an app builds with,
# and from each library in 3rdparty/ only the parts compiled, at the commits isère pins, with
# patches/ applied. (Packing the repository itself would drop files: npm follows the libraries'
# own .gitignore files.) Not in it: what only ISERE_WITH_OTEL needs.
#
# Needs git, node and npm, and the submodules listed below.
set -euo pipefail

cd "$(dirname "$0")/.."
OUT=build-package
STAGE=$OUT/isere
rm -rf "$OUT"
mkdir -p "$STAGE"

git ls-files -z --error-unmatch -- \
  AGENTS.md README.md PORTING.md LICENSE THIRD_PARTY_NOTICES.md licenses \
  cmake include lib portable src types \
  3rdparty/dqlite/LICENSE 3rdparty/dqlite/AUTHORS 3rdparty/dqlite/README.isere.md \
  3rdparty/dqlite/include 3rdparty/dqlite/src \
  tools/README.md tools/bundle_app.cmake tools/cron.cmake tools/linux.Dockerfile \
  tests/postgres/lib.mjs .github/actions/build-app \
  examples/hello-world examples/jwks examples/postgres \
  | while IFS= read -r -d '' f; do
      [ -L "$f" ] && continue         # the examples' own link to isère
      mkdir -p "$STAGE/$(dirname "$f")"
      cp "$f" "$STAGE/$f"
    done

mkdir -p "$STAGE/3rdparty"
cat > "$STAGE/3rdparty/README.md" <<'EOF'
# Third-party libraries in this package

The parts of each that isère builds, under its own licence (the file in its folder). Where isère changed one, the change is the `.patch` file in its folder, already applied.

| Library | Commit | Changes |
|---|---|---|
EOF

# library <name> <path>...: those paths at the commit isère pins
library() {
  local name=$1 commit url changes=none
  shift
  url=$(git config --blob HEAD:.gitmodules "submodule.3rdparty/$name.url")
  commit=$(git ls-files -s "3rdparty/$name" | cut -d' ' -f2)
  mkdir -p "$STAGE/3rdparty/$name"
  git -C "3rdparty/$name" archive "$commit" -- "$@" | tar -x -C "$STAGE/3rdparty/$name"
  local patch
  for patch in patches/"$name"/*.patch; do
    [ -e "$patch" ] || continue
    patch -s -p1 -d "$STAGE/3rdparty/$name" < "$patch"
    cp "$patch" "$STAGE/3rdparty/$name/"
    changes="\`$name/$(basename "$patch")\`"
  done
  echo "| [$name](${url%.git}) | \`$commit\` | $changes |" >> "$STAGE/3rdparty/README.md"
}
library FreeRTOS LICENSE.md include croutine.c event_groups.c list.c queue.c stream_buffer.c tasks.c timers.c \
  portable/MemMang portable/GCC/ARM_CM4F portable/ThirdParty/GCC/Posix
library quickjs LICENSE ':(glob)*.h' quickjs.c dtoa.c libregexp.c libunicode.c
library jerryscript LICENSE jerry-core jerry-ext
library mbedtls LICENSE include library 3rdparty
# (unmodified, as its licence asks to say of changes: src/raft/compat has what isère adds)
echo '| [dqlite](https://github.com/canonical/dqlite) | `15a911c0c43cff9cf6c915d292243e08c3eeef95` | none |' >> "$STAGE/3rdparty/README.md"
library littlefs LICENSE.md lfs.c lfs.h lfs_util.c lfs_util.h
# (lwIP's file list configures its Doxygen template even though no documentation is built)
library lwip COPYING src contrib/ports/freertos doc/doxygen/lwip.Doxyfile.cmake.in

# npm leaves out what these name
find "$STAGE" \( -name .gitignore -o -name .npmignore -o -name '*.orig' \) -type f -delete

node -e '
  const manifest = JSON.parse(require("fs").readFileSync("package.json", "utf8"))
  delete manifest.private            // there so that the repository itself is not published
  require("fs").writeFileSync(process.argv[1], JSON.stringify(manifest, null, 2) + "\n")
' "$STAGE/package.json"

tarball=$(cd "$OUT" && npm pack --silent ./isere)

# npm has rules of its own about what it packs: nothing staged may be missing
( cd "$STAGE" && find . -type f | LC_ALL=C sort ) > "$OUT/staged.txt"
tar -tzf "$OUT/$tarball" | sed 's#^package#.#' | LC_ALL=C sort > "$OUT/packed.txt"
diff "$OUT/staged.txt" "$OUT/packed.txt" \
  || { echo "npm left out the files above" >&2; exit 1; }
echo "$OUT/$tarball ($(wc -c < "$OUT/$tarball" | tr -d ' ') bytes, $(tar -tzf "$OUT/$tarball" | wc -l | tr -d ' ') files)"
