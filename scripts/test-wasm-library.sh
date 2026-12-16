#!/bin/sh
# Run from the checkout with an absolute path to relift and an empty work directory.
set -eu
root=$(pwd)
relift=${1:?path to relift}
mkdir -p "${2:?working directory}"
cd "$2"
zig cc -target wasm32-freestanding -O2 -nostdlib -Wl,--no-entry \
    "$root/scripts/ci/wasm-library/lib.c" -o original.wasm
zig cc -target wasm32-freestanding -O2 -nostdlib -Wl,--no-entry \
    "$root/scripts/ci/wasm-library/consumer.c" -o consumer.wasm
cp original.wasm input.wasm
"$relift" build --target wasm32-wasip1
test -s library.txt
cat library.txt
node "$root/scripts/ci/wasm-library.mjs" original.wasm library.wasm consumer.wasm
