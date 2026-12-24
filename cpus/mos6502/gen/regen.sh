#!/bin/sh
set -eu
if [ $# -ne 1 ]; then
    echo "usage: cpus/mos6502/gen/regen.sh SAIL_LIB" >&2
    exit 2
fi
out=cpus/mos6502/src/lift/generated.rs
target=${CARGO_TARGET_DIR:-target}
cp cpus/mos6502/gen/placeholder.rs "$out"
cargo build --locked -q -p relift-cpu-mos6502-gen
"$target/debug/relift-cpu-mos6502-gen" gen "$1" cpus/mos6502/sail/mos6502.sail > "$out.new"
mv "$out.new" "$out"
cargo fmt -p relift-cpu-mos6502
