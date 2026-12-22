#!/bin/sh
# Offline Linux guest test. Reuse the CI job's Rust target, CLI and Node headers.
set -eu
root=$PWD
ci=$root/scripts/ci
rt=$root/runtime
relift=${1:?absolute path to relift}
rustc=$(rustup which rustc)
mkdir -p "${2:?private build directory}"
cd "$2"
"$rustc" --edition=2024 --crate-type cdylib --target wasm32-wasip1 \
    -Clink-self-contained=no -Copt-level=s -Ctarget-feature=+atomics,+bulk-memory \
    -Clink-arg=--no-entry -Clink-arg=--import-memory -Clink-arg=--shared-memory \
    -Clink-arg=--max-memory=2097152 "$ci/wasm-worker.rs" -o input.wasm
"$relift" --cache-dir "$PWD/cache" build --target wasm32-wasip1 -j1
# Reuse the lifted C, not the WASI export gates or a JS Wasm engine.
d=build/wasm32-wasip1
: > imp.h
set --
while IFS= read -r source; do
    set -- "$@" "$rt/$source"
done < "$rt/cpus/wasm/native-sources.txt"
clang -O1 -fPIC -shared -Wl,-z,defs -Dm_module=library_module \
    -I. -I"$rt/core/include" -I"$rt/cpus/wasm/include" -I"$rt/cpus/wasm" -I"$d" \
    "$rt/host/wasm-servo/bridge.c" "$@" \
    "$d"/shard*.c "$d/unit.c" "$d/module.c" -lm -lpthread -o liblift.so
headers=$(node -p 'require("node:path").resolve(process.execPath, "../../include/node")')
clang -shared -fPIC -I"$headers" "$ci/wasm-worker.c" -L. -llift -Wl,-rpath,'$ORIGIN' -o host.node
timeout 15 node "$ci/wasm-worker.mjs" "$PWD/host.node"
