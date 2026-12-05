#!/bin/sh
set -eu
if [ $# -ne 1 ]; then
    echo "usage: cpus/ppc/gen/regen.sh SAIL_LIB" >&2
    exit 2
fi
target=${CARGO_TARGET_DIR:-target}
cp cpus/ppc/gen/placeholder-decode.rs cpus/ppc/src/decode/generated.rs
cp cpus/ppc/gen/placeholder-lift.rs cpus/ppc/src/lift/generated.rs
cargo build --locked -q -p relift-cpu-ppc-gen
for f in decode:cpus/ppc/src/decode/generated.rs lift:cpus/ppc/src/lift/generated.rs; do
    "$target/debug/relift-cpu-ppc-gen" gen "$1" cpus/ppc/sail "${f%%:*}" > "${f#*:}.new"
    mv "${f#*:}.new" "${f#*:}"
done
cargo fmt -p relift-cpu-ppc
