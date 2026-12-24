#!/bin/sh
set -eu
if [ $# -ne 2 ]; then
    echo "usage: cpus/m68k/gen/regen.sh SAIL_LIB MODEL_DIR" >&2
    exit 2
fi
out=cpus/m68k/src/lift/generated
target=${CARGO_TARGET_DIR:-target}
rm -rf "$out"
mkdir -p "$out"
cp cpus/m68k/gen/placeholder.rs "$out/mod.rs"
cargo build --locked -q --release -p relift-cpu-m68k-gen
"$target/release/relift-cpu-m68k-gen" tables "$1" "$2" cpus/m68k/sail/m68000.sail "$out"
cargo fmt -p relift-cpu-m68k
