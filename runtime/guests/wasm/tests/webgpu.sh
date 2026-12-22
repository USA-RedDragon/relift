#!/bin/sh
set -eu
cd "$(dirname "$0")/../../.."
: "${WGPU_TARGET_DIR:?set WGPU_TARGET_DIR to a private absolute target directory}"
CARGO_TARGET_DIR="$WGPU_TARGET_DIR" cargo build --locked --manifest-path third_party/wgpu-native/Cargo.toml
W=guests/wasm
set --
while IFS= read -r source; do
    case $source in core/*) set -- "$@" "$source" ;; esac
done < cpus/wasm/native-sources.txt
${CC:-cc} -std=gnu11 -Wall -Wextra -Werror -I"$W" -Icore/include -Ithird_party/wgpu-native/ffi \
    "$W/tests/test_webgpu.c" "$W/webgpu.c" "$W/value.c" "$@" "$WGPU_TARGET_DIR/debug/libwgpu_native.a" \
    -lm -ldl -lpthread -o "$WGPU_TARGET_DIR/test_webgpu"
${WGPU_RUNNER:-env} "$WGPU_TARGET_DIR/test_webgpu"
