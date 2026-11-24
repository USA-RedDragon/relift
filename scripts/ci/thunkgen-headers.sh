#!/usr/bin/env bash
# Fetch the pinned headers of a relift-thunkgen library (the url and sha256
# entries of its annotation file) into a directory, checking every hash.
# Usage: thunkgen-headers.sh <annotation.toml> <out-dir>
. "$(dirname "$0")/lib.sh"

cfg=${1:?usage: thunkgen-headers.sh <annotation.toml> <out-dir>}
out=${2:?usage: thunkgen-headers.sh <annotation.toml> <out-dir>}
url=$(sed -n 's/^url = "\(.*\)"$/\1/p' "$cfg")
[ -n "$url" ] || { echo "$cfg names no url" >&2; exit 1; }
pins=$(sed -n 's/^sha256 = { \(.*\) }$/\1/p' "$cfg" | tr ',' '\n')
[ -n "$pins" ] || { echo "$cfg pins no headers" >&2; exit 1; }
echo "$pins" | while IFS= read -r pin; do
  file=$(echo "$pin" | sed -n 's/^ *"\([^"]*\)" = "\([0-9a-f]*\)" *$/\1/p')
  sum=$(echo "$pin" | sed -n 's/^ *"\([^"]*\)" = "\([0-9a-f]*\)" *$/\2/p')
  fetch "$url$file" "$sum" "$out/$file"
done
