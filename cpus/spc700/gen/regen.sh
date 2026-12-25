#!/bin/sh
set -eu
if [ $# -ne 1 ]; then
    echo "usage: cpus/spc700/gen/regen.sh SAIL_LIB" >&2
    exit 2
fi
out=cpus/spc700/src/lift/generated.rs
target=${CARGO_TARGET_DIR:-target}
cp cpus/spc700/gen/placeholder.rs "$out"
cargo build --locked -q -p relift-cpu-spc700-gen
"$target/debug/relift-cpu-spc700-gen" gen "$1" cpus/spc700/sail/spc700.sail > "$out.new"
mv "$out.new" "$out"
cargo fmt -p relift-cpu-spc700
