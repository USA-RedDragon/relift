#!/usr/bin/env bash
set -eu
s=${TEAKRA:?}/src
i=$TEAKRA/include
export CARGO_TARGET_DIR=${CARGO_TARGET_DIR:-$PWD/target}
mkdir -p "$CARGO_TARGET_DIR"
out=$(mktemp -d "$CARGO_TARGET_DIR/teak-diff.XXXXXXXX")
trap 'rm -rf "$out"' EXIT
c++ -std=c++20 -I"$s" -I"$i" -I"$i/teakra/impl" cpus/teak/gen/control.cpp "$s"/timer.cpp -o "$out/oracle"
export TEAK_ROOT=$PWD/cpus/teak
cp cpus/teak/gen/bridge.rs "$out/bridge.rs"
cp cpus/teak/gen/emit.rs "$out/main.rs"
cp Cargo.lock "$out/Cargo.lock"
printf '%s\n' '[workspace]' '[package]' 'name = "teak-diff"' 'version = "0.0.0"' 'edition = "2024"' '[[bin]]' 'name = "teak-diff"' 'path = "main.rs"' '[dependencies]' > "$out/Cargo.toml"
for dep in cpus/teak core/emit core/ir core/guest core/cache; do
    name=relift-${dep##*/}
    if [[ $dep == cpus/teak ]]; then name=relift-cpu-teak; fi
    printf '%s = { path = "%s/%s" }\n' "$name" "$PWD" "$dep" >> "$out/Cargo.toml"
done
printf '%s\n' '[[test]]' 'name = "bridge"' 'path = "bridge.rs"' '[dev-dependencies]' 'syn = { version = "=2.0.119", features = ["full", "visit"] }' >> "$out/Cargo.toml"
cargo test --offline --manifest-path "$out/Cargo.toml" --test bridge -- --nocapture
cargo run --offline --manifest-path "$out/Cargo.toml" -- "$out"
"$out/oracle" < "$out/inputs" > "$out/vectors"
clang -include cpus/teak/gen/bus.h -std=c11 -O0 -mcx16 -D_GNU_SOURCE -Iruntime/cpus/teak/include -Iruntime/core/include -Iruntime/cpus/arm64/include -Iruntime/core -Iruntime/cpus/arm64 "$out"/shard*.c "$out/cases.c" cpus/teak/gen/check.c -o "$out/check"
"$out/check" < "$out/vectors"