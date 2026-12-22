#!/usr/bin/env bash
# Filesystem adapter for packagers without a link to the relift crate.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
dest=${1:?usage: stage-runtime-notices.sh LICENSE_DIR}
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
"${RUSTC:-rustc}" --edition 2024 --crate-name relift_cache --crate-type rlib \
  "$root/core/cache/src/lib.rs" -o "$work/librelift_cache.rlib"
"${RUSTC:-rustc}" --edition 2024 --extern "relift_cache=$work/librelift_cache.rlib" \
  "$root/scripts/stage-runtime-notices.rs" -o "$work/stage-runtime-notices"
"$work/stage-runtime-notices" "$dest"
