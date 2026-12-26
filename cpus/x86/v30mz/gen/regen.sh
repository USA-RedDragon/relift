#!/bin/sh
set -eu
if [ $# -ne 1 ]; then
    echo "usage: cpus/x86/v30mz/gen/regen.sh SAIL_LIB" >&2
    exit 2
fi
sail=cpus/x86/v30mz/sail
out=cpus/x86/v30mz/src/lift/generated/v30mz.rs
target=${CARGO_TARGET_DIR:-target}
v30=cpus/x86/v30mz/src/lift/generated/v30.rs
tmp=$(mktemp -d)
cp "$out" "$tmp/base"
if [ -f "$v30" ]; then cp "$v30" "$tmp/v30"; fi
restore() {
    mv "$tmp/base" "$out"
    if [ -f "$tmp/v30" ]; then mv "$tmp/v30" "$v30"; else rm -f "$v30"; fi
    rm -rf "$tmp"
}
trap restore EXIT
cp cpus/x86/v30mz/gen/placeholder.rs "$v30"
cp cpus/x86/v30mz/gen/placeholder.rs "$out"
printf '\n#[path = "v30.rs"]\npub(super) mod v30;\n' >> "$out"
cargo build --locked -q -p relift-cpu-x86-v30mz-gen
"$target/debug/relift-cpu-x86-v30mz-gen" gen --variant v30mz "$1" "$sail/x86-16.sail" "$sail/v30mz.sail" > "$tmp/base.new"
"$target/debug/relift-cpu-x86-v30mz-gen" gen --variant v30 "$1" "$sail/x86-16.sail" "$sail/v30.sail" > "$tmp/v30.new"
mv "$tmp/base.new" "$out"
mv "$tmp/v30.new" "$v30"
cargo fmt -p relift-cpu-x86-v30mz
trap - EXIT
rm -rf "$tmp"