#!/bin/sh
# Every CPU layer's abi.h must compile for wasm32 (ILP32): its offset and size
# assertions hold there exactly as on a 64-bit host.
# Usage: wasm-layout.sh WORKDIR   (an empty or new directory for the objects)
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
work=${1:?work directory}
mkdir -p "$work"
fail=0
for abi in "$root"/runtime/cpus/*/include/relift/*/abi.h; do
    cpu=$(basename "$(dirname "$abi")")
    printf '#include <relift/%s/abi.h>\nint relift_layout_%s;\n' "$cpu" "$cpu" > "$work/$cpu.c"
    if ! zig cc -target wasm32-wasi -std=gnu11 -mtail-call -c \
        -I"$root/runtime/core/include" -I"$root/runtime/cpus/$cpu/include" \
        "$work/$cpu.c" -o "$work/$cpu.o" 2> "$work/$cpu.log"; then
        echo "wasm-layout: $cpu does not compile for wasm32:"
        grep error "$work/$cpu.log" | head -5
        fail=1
    fi
done
exit $fail
