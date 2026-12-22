#!/bin/sh
set -eu
cd "$(dirname "$0")/../../../.."
work=$(mktemp -d "${TMPDIR:-/tmp}/relift-browser-frames.XXXXXX")
trap 'rm -r -- "$work"' EXIT HUP INT TERM
for guest in gba n64; do
    define=$(printf '%s' "$guest" | tr '[:lower:]' '[:upper:]')
    "${CC:-clang}" -D_GNU_SOURCE -Wall -Wextra -Werror -Wno-unknown-attributes \
        -ffunction-sections -fdata-sections -Wl,--gc-sections -I runtime/core -I runtime/core/include \
        -I runtime/cpus/arm32 -I runtime/cpus/arm32/include -I runtime/cpus/mips -I runtime/cpus/mips/include \
        -I runtime/cpus/rsp -I runtime/cpus/rsp/include -I "runtime/guests/$guest" \
        -I "runtime/guests/$guest/run" -I "runtime/guests/$guest/run/include" "-DTEST_$define" \
        runtime/host/wasm/tests/test_console_frames.c runtime/core/audio.c -o "$work/$guest"
    "$work/$guest"
    printf '%s: passed\n' "$guest"
done
