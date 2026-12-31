#!/usr/bin/env bash
# Prints the shader translator stamp of a relift source tree: the stamp a
# relift built from it writes beside each shader table (table.stamp) and
# hands the programs it links. It is the first 16 hex digits of the SHA-256
# of every translator source, in byte order of path, each as its path, a
# newline and its bytes: everything under gpus/*/src and each
# gpus/*/Cargo.toml, except gpus/xlate (the C ABI over the translator). gpus/table/build.rs computes the same value; a test
# keeps the two equal.
# Usage: shader-stamp.sh [--header] [TREE]   (default: the tree this script is in)
# For a Ninja-only runtime relink, stage --header as runtime/nvn_stamp.h.
set -euo pipefail
. "$(dirname "$0")/ci/sha256.sh"
if [[ ${1:-} == --header ]]; then
  shift
  stamp=$(bash "$0" "$@")
  printf '#define RL_NVN_TABLE_STAMP "%s"\n' "$stamp"
  exit 0
fi
root=${1:-$(dirname "$0")/..}
cd "$root"
find gpus -path gpus/xlate -prune -o -type f \( -path 'gpus/*/src/*' -o -path 'gpus/*/Cargo.toml' \) -print | LC_ALL=C sort | {
  while IFS= read -r f; do
    printf '%s\n' "$f"
    cat "$f"
  done
} | ci_sha256 | cut -c1-16
