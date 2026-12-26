#!/bin/sh
set -eu
if [ $# -ne 2 ]; then
    echo "usage: cpus/riscv/gen/regen.sh SAIL_LIB MODEL_SRC" >&2
    exit 2
fi
target=${CARGO_TARGET_DIR:-target}
classes="int mul ldst branch system csr privileged"
for p in rv64 rv32; do
    for c in $classes; do
        cp cpus/riscv/gen/placeholder.rs "cpus/riscv/src/lift/generated/$p/$c.rs"
    done
done
cargo build --locked -q -p relift-cpu-riscv-gen
gen="$target/debug/relift-cpu-riscv-gen"
"$gen" decode "$1" "$2" > cpus/riscv/src/decode/generated.rs.new
mv cpus/riscv/src/decode/generated.rs.new cpus/riscv/src/decode/generated.rs
for p in rv64 rv32; do
    out=cpus/riscv/src/lift/generated/$p
    mkdir -p "$out"
    for c in $classes; do
        "$gen" lift "$1" "$2" "$p" "$c" > "$out/$c.rs.new"
        mv "$out/$c.rs.new" "$out/$c.rs"
    done
done
cargo fmt -p relift-cpu-riscv
