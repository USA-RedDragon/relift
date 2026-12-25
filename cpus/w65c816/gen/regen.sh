#!/bin/sh
set -eu
if [ $# -ne 1 ]; then
    echo "usage: cpus/w65c816/gen/regen.sh SAIL_LIB" >&2
    exit 2
fi
out=cpus/w65c816/src/lift/generated.rs
target=${CARGO_TARGET_DIR:-target}
cp cpus/w65c816/gen/placeholder.rs "$out"
cargo build --locked -q -p relift-cpu-w65c816-gen
"$target/debug/relift-cpu-w65c816-gen" gen "$1" cpus/w65c816/sail/w65c816.sail > "$out.new"
mv "$out.new" "$out"
cargo fmt -p relift-cpu-w65c816
