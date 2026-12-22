#!/bin/sh
set -eu
cd "$(dirname "$0")/../../.."
d=$(mktemp -d "${TMPDIR:-/tmp}/wasm-stop.XXXXXX")
trap 'rm -rf "$d"' EXIT
set --
while IFS= read -r source; do
    case $source in core/*) set -- "$@" "$source" ;; esac
done < cpus/wasm/native-sources.txt
${CC:-cc} -std=gnu11 -Wall -Wextra -Werror -Iguests/wasm -Icore/include "$@" guests/wasm/tests/stop.c -lm -lpthread -ldl -o "$d/stop"
status=0
RELIFT_REPORT_DIR="$d" "$d/stop" || status=$?
test "$status" = 70
set -- "$d"/relift-stop-*.txt
test "$#" = 1
grep -Fx 'kind: wasm' "$1"
grep -Fx 'summary: WebAssembly debug string length overflow' "$1"
