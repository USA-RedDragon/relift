#!/usr/bin/env bash
# The Game Boy devices crate's tests, in the release profile.
. "$(dirname "$0")/lib.sh"
# Tests at release speed without the release profile's fat LTO: it checks
# nothing a test does, and its link of a test binary with the x86 lifter
# takes minutes. cargo build --release elsewhere keeps it.
export CARGO_PROFILE_RELEASE_LTO=false

cargo test --manifest-path guests/gb/devices/Cargo.toml --release --locked
