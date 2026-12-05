#!/bin/sh
set -eu
if [ $# -ne 2 ]; then
    echo "usage: cpus/x86/gen/regen.sh SAIL_LIB SAIL_X86_MODEL" >&2
    exit 2
fi
target=${CARGO_TARGET_DIR:-target}
# Placeholders first, so relift-cpu-x86 (which the generator links) builds
# while the generator runs.
for set in generated generated64; do
    cp cpus/x86/gen/placeholder.rs "cpus/x86/src/lift/$set/mod.rs"
done
for enc in encoding encoding64; do
    cp cpus/x86/gen/placeholder-encoding.rs "cpus/x86/rt/src/lift/$enc.rs"
done
for lib in cpus/x86/templates/*/src/lib.rs; do
    echo "//! Placeholder written by cpus/x86/gen/regen.sh while it regenerates." > "$lib"
done
cargo build --locked -q --release -p relift-cpu-x86-gen
gen="$target/release/relift-cpu-x86-gen"
"$gen" gen-all "$1" "$2" . cpus/x86/gen/missing.txt
"$gen" gen-all64 "$1" "$2" . cpus/x86/gen/missing64.txt
pkgs="-p relift-cpu-x86 -p relift-cpu-x86-rt"
for d in cpus/x86/templates/*; do
    pkgs="$pkgs -p relift-cpu-x86-t$(basename "$d")"
done
# shellcheck disable=SC2086 # one word per package flag
cargo fmt $pkgs
# Cut the long templates into parts (rustc needs far less memory for many
# short functions than for a few long ones), on the formatted text, then
# format the parts.
"$gen" split cpus/x86/templates/*/src/lib.rs
# shellcheck disable=SC2086
cargo fmt $pkgs
# Runs of builder statements become tables the template runtime runs.
"$gen" tables cpus/x86/templates/*/src/lib.rs
# shellcheck disable=SC2086
cargo fmt $pkgs
