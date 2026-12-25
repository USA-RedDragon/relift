#!/bin/sh
set -eu
if [ $# -ne 1 ]; then
    echo "usage: cpus/m6809/gen/regen.sh SAIL_LIB" >&2
    exit 2
fi
out=cpus/m6809/src/lift/generated.rs
target=${CARGO_TARGET_DIR:-target}
cp cpus/m6809/gen/placeholder.rs "$out"
cargo build --locked -q -p relift-cpu-m6809-gen
"$target/debug/relift-cpu-m6809-gen" gen "$1" cpus/m6809/sail/m6809.sail > "$out.new"
mv "$out.new" "$out"
cargo fmt -p relift-cpu-m6809
