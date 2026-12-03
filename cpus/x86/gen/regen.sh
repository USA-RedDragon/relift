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
cargo build --locked -q --release -p relift-cpu-x86-gen
gen="$target/release/relift-cpu-x86-gen"
"$gen" gen-all "$1" "$2" cpus/x86/src/lift/generated cpus/x86/gen/missing.txt
"$gen" gen-all64 "$1" "$2" cpus/x86/src/lift/generated64 cpus/x86/gen/missing64.txt
cargo fmt -p relift-cpu-x86
# Cut the long templates into parts (rustc needs far less memory for many
# short functions than for a few long ones), on the formatted text.
for set in generated generated64; do
    for class in $classes; do
        "$gen" split "cpus/x86/src/lift/$set/$class.rs"
    done
done
cargo fmt -p relift-cpu-x86
