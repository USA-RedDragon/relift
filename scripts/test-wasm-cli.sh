#!/bin/sh
# relift built for wasm32-wasip1 and run in Wasmtime must lift a ROM to the same C as the native relift.
# Usage (from the checkout): test-wasm-cli.sh NATIVE_RELIFT RELIFT_WASM ROM WORKDIR
set -eu
native=${1:?native relift}
wasm=${2:?relift.wasm}
rom=$(realpath "${3:?ROM}")
name=game.${rom##*.}
mkdir -p "${4:?working directory}"
work=$(realpath "$4")
mkdir -p "$work/native/proj" "$work/wasm/proj" "$work/wasm/cache"
cp "$rom" "$work/native/proj/$name"
cp "$rom" "$work/wasm/proj/$name"
(cd "$work/native/proj" && "$native" --cache-dir "$work/native/cache" import "$name" &&
    "$native" --cache-dir "$work/native/cache" build --target wasm32-wasip1) > "$work/native.log" 2>&1 || true
(cd "$work/wasm/proj" && wasmtime run --dir .::/proj --dir "$work/wasm/cache::/cache" --env PWD=/proj --env HOME=/proj \
    "$wasm" --cache-dir /cache import "$name" &&
    wasmtime run --dir .::/proj --dir "$work/wasm/cache::/cache" --env PWD=/proj --env HOME=/proj \
    "$wasm" --cache-dir /cache build --target wasm32-wasip1) > "$work/wasm.log" 2>&1
grep -q 'C written to' "$work/wasm.log"
c=projects/proj/build/wasm32-wasip1/c
test -s "$work/wasm/cache/$c/rom.bin"
n=$(cd "$work/wasm/cache/$c" && find . -type f | wc -l)
test "$n" -gt 3
diff -r "$work/native/cache/$c" "$work/wasm/cache/$c"
echo "wasm relift: $n files of C identical to the native relift's"
