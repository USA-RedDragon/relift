#!/bin/sh
set -eu
if [ $# -ne 1 ]; then
    echo "usage: cpus/cp1610/gen/regen.sh SAIL_LIB" >&2
    exit 2
fi
out=cpus/cp1610/src/lift/generated.rs
target=${CARGO_TARGET_DIR:-target}
cp cpus/cp1610/gen/placeholder.rs "$out"
cargo build --locked -q -p relift-cpu-cp1610-gen
"$target/debug/relift-cpu-cp1610-gen" gen "$1" cpus/cp1610/sail/cp1610.sail > "$out.new"
mv "$out.new" "$out"
cargo fmt -p relift-cpu-cp1610
