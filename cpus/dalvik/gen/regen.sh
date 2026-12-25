#!/bin/sh
set -eu
if [ $# -ne 1 ]; then
    echo "usage: cpus/dalvik/gen/regen.sh SAIL_LIB" >&2
    exit 2
fi
out=cpus/dalvik/src/lift/generated.rs
target=${CARGO_TARGET_DIR:-target}
cp cpus/dalvik/gen/placeholder.rs "$out"
cargo build --locked -q -p relift-cpu-dalvik-gen
"$target/debug/relift-cpu-dalvik-gen" gen "$1" cpus/dalvik/sail/dalvik.sail > "$out.new"
mv "$out.new" "$out"
cargo fmt -p relift-cpu-dalvik
