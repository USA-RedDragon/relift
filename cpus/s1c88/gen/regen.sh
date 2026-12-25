#!/bin/sh
set -eu
if [ $# -ne 1 ]; then
    echo "usage: cpus/s1c88/gen/regen.sh SAIL_LIB" >&2
    exit 2
fi
out=cpus/s1c88/src/lift/generated.rs
target=${CARGO_TARGET_DIR:-target}
cp cpus/s1c88/gen/placeholder.rs "$out"
cargo build --locked -q -p relift-cpu-s1c88-gen
"$target/debug/relift-cpu-s1c88-gen" gen "$1" cpus/s1c88/sail/s1c88.sail > "$out.new"
mv "$out.new" "$out"
cargo fmt -p relift-cpu-s1c88
