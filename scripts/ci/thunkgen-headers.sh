#!/usr/bin/env bash
# Fetch the pinned headers of a relift-thunkgen library into a directory,
# checking every hash: the files of its `url` and `sha256` entries, or the
# include directory of its `archive`.
# Usage: thunkgen-headers.sh <annotation.toml> <out-dir>
. "$(dirname "$0")/lib.sh"

cfg=${1:?usage: thunkgen-headers.sh <annotation.toml> <out-dir>}
out=${2:?usage: thunkgen-headers.sh <annotation.toml> <out-dir>}
archive=$(sed -n 's/^archive = { \(.*\) }$/\1/p' "$cfg")
if [ -n "$archive" ]; then
  url=$(echo "$archive" | sed -n 's/.*url = "\([^"]*\)".*/\1/p')
  sum=$(echo "$archive" | sed -n 's/.*sha256 = "\([0-9a-f]*\)".*/\1/p')
  inc=$(echo "$archive" | sed -n 's/.*include = "\([^"]*\)".*/\1/p')
  fetch "$url" "$sum" "$CI_WORK/thunkgen-$sum.tar.gz"
  rm -rf "$out.unpack"
  mkdir -p "$out.unpack" "$out"
  tar -xzf "$CI_WORK/thunkgen-$sum.tar.gz" -C "$out.unpack" "$inc"
  cp -R "$out.unpack/$inc/." "$out/"
  rm -rf "$out.unpack"
  # Configure the headers a CMake build would write, with every option off,
  # as a stock build of the library does.
  find "$out" -name '*.h.cmake' | while IFS= read -r t; do
    h=${t%.cmake}
    [ -f "$h" ] || sed 's|^#cmakedefine \([A-Za-z0-9_]*\).*$|/* #undef \1 */|' "$t" > "$h"
  done
  exit 0
fi
url=$(sed -n 's/^url = "\(.*\)"$/\1/p' "$cfg")
[ -n "$url" ] || { echo "$cfg names no url or archive" >&2; exit 1; }
pins=$(sed -n 's/^sha256 = { \(.*\) }$/\1/p' "$cfg" | tr ',' '\n')
[ -n "$pins" ] || { echo "$cfg pins no headers" >&2; exit 1; }
echo "$pins" | while IFS= read -r pin; do
  file=$(echo "$pin" | sed -n 's/^ *"\([^"]*\)" = "\([0-9a-f]*\)" *$/\1/p')
  sum=$(echo "$pin" | sed -n 's/^ *"\([^"]*\)" = "\([0-9a-f]*\)" *$/\2/p')
  fetch "$url$file" "$sum" "$out/$file"
done
