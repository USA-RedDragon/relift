#!/usr/bin/env bash
# The A64 known answers recorded from the Thor (cpus/arm64/tests/kat): every
# case on the IR interpreter and as emitted C compiled with clang. No
# hardware is needed; `relift-check kat record` makes the files.
. "$(dirname "$0")/lib.sh"
# Tests at release speed without the release profile's fat LTO: it checks
# nothing a test does, and its link of a test binary with the x86 lifter
# takes minutes. cargo build --release elsewhere keeps it.
export CARGO_PROFILE_RELEASE_LTO=false

cargo test --release --locked -p relift-cpu-arm64 --test kat
cargo test --release --locked -p relift --test emit_a64_kat
