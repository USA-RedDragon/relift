#!/bin/sh
set -eu
out=${1:?usage: gba-save-retry.sh OUTPUT.wasm}
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../../../.." && pwd)
cd "$root"
zig cc -target wasm32-wasi -O2 -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -Iruntime/guests/gba -Iruntime/core -Iruntime/core/include -Iruntime/cpus/arm32 -Iruntime \
    runtime/host/wasm/tests/gba-save-retry.c runtime/guests/gba/save.c runtime/core/filesave.c -o "$out"
