#!/bin/sh
set -eu
if [ $# -ne 1 ]; then
    echo "usage: cpus/avm2/gen/regen.sh SAIL_LIB" >&2
    exit 2
fi
out=cpus/avm2/src/lift/generated.rs
target=${CARGO_TARGET_DIR:-target}
cp cpus/avm2/gen/placeholder.rs "$out"
cargo build --locked -q -p relift-cpu-avm2-gen
"$target/debug/relift-cpu-avm2-gen" gen "$1" cpus/avm2/sail/avm2.sail > "$out.new"
mv "$out.new" "$out"
cargo fmt -p relift-cpu-avm2
