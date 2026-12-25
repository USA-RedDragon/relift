#!/bin/sh
set -eu
if [ $# -ne 2 ]; then
    echo "usage: cpus/m68k/gen/regen.sh SAIL_LIB MODEL_DIR" >&2
    exit 2
fi
out=cpus/m68k/src/lift/generated
out070=cpus/m68k/src/lift/generated070
out008=cpus/m68k/src/lift/generated008
target=${CARGO_TARGET_DIR:-target}
rm -rf "$out" "$out070" "$out008"
mkdir -p "$out" "$out070" "$out008"
cp cpus/m68k/gen/placeholder.rs "$out/mod.rs"
cp cpus/m68k/gen/placeholder.rs "$out070/mod.rs"
cp cpus/m68k/gen/placeholder.rs "$out008/mod.rs"
cargo build --locked -q --release -p relift-cpu-m68k-gen
"$target/release/relift-cpu-m68k-gen" tables "$1" "$2" cpus/m68k/sail/m68000.sail "$out"
"$target/release/relift-cpu-m68k-gen" tables "$1" "$2" cpus/m68k/sail/m68000.sail,cpus/m68k/sail/m68070.sail "$out070"
"$target/release/relift-cpu-m68k-gen" tables "$1" "$2" cpus/m68k/sail/m68000.sail,cpus/m68k/sail/m68008.sail "$out008"
cargo fmt -p relift-cpu-m68k
