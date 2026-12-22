#!/bin/sh
set -eu
out=${1:?usage: wasi-iovs.sh ABSOLUTE_OUTPUT_DIRECTORY}
case "$out" in /*) ;; *) exit 2 ;; esac
mkdir -p "$out"
root=$(CDPATH= cd -- "$(dirname -- "$0")/../../../.." && pwd)
cd "$root"
${CC:-clang} -O2 -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -Iruntime/cpus/wasm/include -Iruntime/core/include -Iruntime/third_party/uvwasi/include \
    runtime/cpus/wasm/tests/test_wasi_iovs.c runtime/third_party/uvwasi/src/wasi_serdes.c \
    -o "$out/wasi-iovs"
"$out/wasi-iovs"
