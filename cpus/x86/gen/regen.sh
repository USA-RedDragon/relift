#!/bin/sh
set -eu
if [ $# -ne 2 ]; then
    echo "usage: cpus/x86/gen/regen.sh SAIL_LIB SAIL_X86_MODEL" >&2
    exit 2
fi
target=${CARGO_TARGET_DIR:-target}
classes="base m0f m0f38 m0f3a"
for set in generated generated64; do
    out=cpus/x86/src/lift/$set
    mkdir -p "$out"
    cp cpus/x86/gen/placeholder.rs "$out/mod.rs"
    for class in $classes; do
        : > "$out/$class.rs"
    done
done
cargo build --locked -q -p relift-cpu-x86-gen
gen="$target/debug/relift-cpu-x86-gen"
for set in generated generated64; do
    out=cpus/x86/src/lift/$set
    sfx=
    [ "$set" = generated64 ] && sfx=64
    "$gen" "gen$sfx" "$1" "$2" mod > "$out/mod.rs.new"
    for class in $classes; do
        "$gen" "gen$sfx" "$1" "$2" "$class" > "$out/$class.rs.new"
    done
    "$gen" "missing$sfx" "$1" "$2" > "cpus/x86/gen/missing$sfx.txt"
done
for set in generated generated64; do
    out=cpus/x86/src/lift/$set
    mv "$out/mod.rs.new" "$out/mod.rs"
    for class in $classes; do
        mv "$out/$class.rs.new" "$out/$class.rs"
    done
done
cargo fmt -p relift-cpu-x86
