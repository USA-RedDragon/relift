#!/bin/sh
set -eu
if [ $# -ne 2 ]; then
    echo "usage: cpus/x86/gen/regen.sh SAIL_LIB SAIL_X86_MODEL" >&2
    exit 2
fi
out=cpus/x86/src/lift/generated
target=${CARGO_TARGET_DIR:-target}
classes="base m0f m0f38 m0f3a"
cp cpus/x86/gen/placeholder.rs "$out/mod.rs"
for class in $classes; do
    : > "$out/$class.rs"
done
cargo build --locked -q -p relift-cpu-x86-gen
gen="$target/debug/relift-cpu-x86-gen"
"$gen" gen "$1" "$2" mod > "$out/mod.rs.new"
for class in $classes; do
    "$gen" gen "$1" "$2" "$class" > "$out/$class.rs.new"
done
"$gen" missing "$1" "$2" > cpus/x86/gen/missing.txt
mv "$out/mod.rs.new" "$out/mod.rs"
for class in $classes; do
    mv "$out/$class.rs.new" "$out/$class.rs"
done
cargo fmt -p relift-cpu-x86
