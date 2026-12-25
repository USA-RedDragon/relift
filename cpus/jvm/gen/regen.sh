#!/bin/sh
set -eu
if [ $# -ne 1 ]; then
    echo "usage: cpus/jvm/gen/regen.sh SAIL_LIB" >&2
    exit 2
fi
out=cpus/jvm/src/lift/generated.rs
target=${CARGO_TARGET_DIR:-target}
cp cpus/jvm/gen/placeholder.rs "$out"
cargo build --locked -q -p relift-cpu-jvm-gen
"$target/debug/relift-cpu-jvm-gen" gen "$1" cpus/jvm/sail/jvm.sail > "$out.new"
mv "$out.new" "$out"
cargo fmt -p relift-cpu-jvm
