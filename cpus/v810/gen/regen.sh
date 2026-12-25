#!/bin/sh
set -eu
if [ $# -ne 1 ]; then
    echo "usage: cpus/v810/gen/regen.sh SAIL_LIB" >&2
    exit 2
fi
target=${CARGO_TARGET_DIR:-target}
lift=cpus/v810/src/lift/generated.rs
cp cpus/v810/gen/placeholder.rs "$lift"
cargo build --locked -q -p relift-cpu-v810-gen
gen="$target/debug/relift-cpu-v810-gen"
"$gen" decode "$1" > cpus/v810/src/decode/generated.rs.new
mv cpus/v810/src/decode/generated.rs.new cpus/v810/src/decode/generated.rs
"$gen" lift "$1" > "$lift.new"
mv "$lift.new" "$lift"
cargo fmt -p relift-cpu-v810
