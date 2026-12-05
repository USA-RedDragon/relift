#!/bin/sh
set -eu
if [ $# -ne 1 ]; then
    echo "usage: cpus/spu/gen/regen.sh SAIL_LIB" >&2
    exit 2
fi
target=${CARGO_TARGET_DIR:-target}
cp cpus/spu/gen/placeholder-lift.rs cpus/spu/src/lift/generated.rs
cargo build --locked -q -p relift-cpu-spu-gen
for f in decode:cpus/spu/src/decode/generated.rs lift:cpus/spu/src/lift/generated.rs; do
    "$target/debug/relift-cpu-spu-gen" gen "$1" cpus/spu/sail "${f%%:*}" > "${f#*:}.new"
    mv "${f#*:}.new" "${f#*:}"
done
cargo fmt -p relift-cpu-spu
