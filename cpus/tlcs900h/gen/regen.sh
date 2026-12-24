#!/bin/sh
set -eu
if [ $# -ne 1 ]; then
    echo "usage: cpus/tlcs900h/gen/regen.sh SAIL_LIB" >&2
    exit 2
fi
out=cpus/tlcs900h/src/lift/generated.rs
target=${CARGO_TARGET_DIR:-target}
cp cpus/tlcs900h/gen/placeholder.rs "$out"
cargo build --locked -q -p relift-cpu-tlcs900h-gen
"$target/debug/relift-cpu-tlcs900h-gen" gen "$1" cpus/tlcs900h/sail/tlcs900h.sail > "$out.new"
mv "$out.new" "$out"
cargo fmt -p relift-cpu-tlcs900h
