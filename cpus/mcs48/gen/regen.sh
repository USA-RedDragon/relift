#!/bin/sh
set -eu
if [ $# -ne 1 ]; then
    echo "usage: cpus/mcs48/gen/regen.sh SAIL_LIB" >&2
    exit 2
fi
out=cpus/mcs48/src/lift/generated.rs
target=${CARGO_TARGET_DIR:-target}
cp cpus/mcs48/gen/placeholder.rs "$out"
cargo build --locked -q -p relift-cpu-mcs48-gen
"$target/debug/relift-cpu-mcs48-gen" gen "$1" cpus/mcs48/sail/mcs48.sail > "$out.new"
mv "$out.new" "$out"
cargo fmt -p relift-cpu-mcs48
