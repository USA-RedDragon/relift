#!/bin/sh
set -eu
if [ $# -ne 1 ]; then
    echo "usage: cpus/f8/gen/regen.sh SAIL_LIB" >&2
    exit 2
fi
out=cpus/f8/src/lift/generated.rs
target=${CARGO_TARGET_DIR:-target}
cp cpus/f8/gen/placeholder.rs "$out"
cargo build --locked -q -p relift-cpu-f8-gen
"$target/debug/relift-cpu-f8-gen" gen "$1" cpus/f8/sail/f8.sail > "$out.new"
mv "$out.new" "$out"
cargo fmt -p relift-cpu-f8
