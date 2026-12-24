#!/bin/sh
set -eu
if [ $# -ne 1 ]; then
    echo "usage: cpus/sh/gen/regen.sh SAIL_LIB" >&2
    exit 2
fi
target=${CARGO_TARGET_DIR:-target}
lift=cpus/sh/src/lift/generated.rs
cp cpus/sh/gen/placeholder.rs "$lift"
cargo build --locked -q -p relift-cpu-sh-gen
gen="$target/debug/relift-cpu-sh-gen"
"$gen" decode "$1" > cpus/sh/src/decode/generated.rs.new
mv cpus/sh/src/decode/generated.rs.new cpus/sh/src/decode/generated.rs
"$gen" lift "$1" > "$lift.new"
mv "$lift.new" "$lift"
cargo fmt -p relift-cpu-sh
