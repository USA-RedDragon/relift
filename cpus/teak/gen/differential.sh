#!/usr/bin/env bash
set -eu
cargo test --offline -p relift-coverage --test teak_bridge -- --nocapture
s=${TEAKRA:?}/src
i=$TEAKRA/include
export CARGO_TARGET_DIR=${CARGO_TARGET_DIR:-$PWD/target}
mkdir -p "$CARGO_TARGET_DIR"
out=$(mktemp -d "$CARGO_TARGET_DIR/teak-diff.XXXXXXXX")
trap 'rm -rf "$out"' EXIT
clang -std=c11 -Wall -Werror -Iruntime/cpus/teak/include runtime/cpus/teak/tests/icu.c -o "$out/icu"
"$out/icu"
clang -std=c11 -Wall -Werror -Iruntime/cpus/teak/include runtime/cpus/teak/tests/miu.c -o "$out/miu"
"$out/miu"
clang -std=c11 -Wall -Werror -Iruntime/cpus/teak/include runtime/cpus/teak/tests/timer.c -o "$out/timer"
"$out/timer"
clang -std=c11 -Wall -Werror -Iruntime/cpus/teak/include runtime/cpus/teak/tests/dma.c -o "$out/dma"
"$out/dma"
c++ -std=c++20 -I"$s" -I"$i" -I"$i/teakra/impl" cpus/teak/gen/control.cpp "$s"/timer.cpp -o "$out/oracle"
cp cpus/teak/gen/emit.rs "$out/main.rs"
cp Cargo.lock "$out/Cargo.lock"
printf '%s\n' '[workspace]' '[package]' 'name = "teak-diff"' 'version = "0.0.0"' 'edition = "2024"' '[[bin]]' 'name = "teak-diff"' 'path = "main.rs"' '[dependencies]' > "$out/Cargo.toml"
for dep in cpus/teak core/emit core/ir core/guest core/cache; do
    name=relift-${dep##*/}
    if [[ $dep == cpus/teak ]]; then name=relift-cpu-teak; fi
    printf '%s = { path = "%s/%s" }\n' "$name" "$PWD" "$dep" >> "$out/Cargo.toml"
done
printf 'relift-cpu-teak-frontend = { path = "%s/cpus/teak/frontend" }\n' "$PWD" >> "$out/Cargo.toml"
mkdir "$out/demo"
cargo run --offline --manifest-path "$out/Cargo.toml" -- "$out/demo" demo
clang -std=c11 -O0 -D_GNU_SOURCE -Iruntime/cpus/teak/include -Iruntime/core/include "$out/demo"/shard*.c "$out/demo/table.c" runtime/cpus/teak/tests/dispatch.c -o "$out/run-demo"
"$out/run-demo"
echo 'Teak paged dispatch passed'
cargo run --offline --manifest-path "$out/Cargo.toml" -- "$out"
"$out/oracle" < "$out/inputs" > "$out/vectors"
clang -include cpus/teak/gen/bus.h -std=c11 -O0 -mcx16 -D_GNU_SOURCE -Iruntime/cpus/teak/include -Iruntime/core/include -Iruntime/cpus/arm64/include -Iruntime/core -Iruntime/cpus/arm64 "$out"/shard*.c "$out/cases.c" cpus/teak/gen/check.c -o "$out/check"
"$out/check" < "$out/vectors"
