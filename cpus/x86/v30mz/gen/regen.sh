#!/bin/sh
set -eu
if [ $# -ne 1 ]; then
    echo "usage: cpus/x86/v30mz/gen/regen.sh SAIL_LIB" >&2
    exit 2
fi
sail=cpus/x86/v30mz/sail
out=cpus/x86/v30mz/src/lift/generated/v30mz.rs
target=${CARGO_TARGET_DIR:-target}
cp cpus/x86/v30mz/gen/placeholder.rs "$out"
cargo build --locked -q -p relift-cpu-x86-v30mz-gen
"$target/debug/relift-cpu-x86-v30mz-gen" gen --variant v30mz "$1" "$sail/x86-16.sail" "$sail/v30mz.sail" > "$out.new"
mv "$out.new" "$out"
cargo fmt -p relift-cpu-x86-v30mz
