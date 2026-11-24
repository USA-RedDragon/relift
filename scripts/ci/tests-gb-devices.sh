#!/usr/bin/env bash
# The Game Boy devices crate's tests and the Linux run-time code engine's
# (guests/linux/rtcode, with its x86 frontend), in the release profile.
. "$(dirname "$0")/lib.sh"

cargo test --manifest-path guests/gb/devices/Cargo.toml --release --locked
cargo test --manifest-path guests/linux/rtcode/Cargo.toml --release --locked --no-default-features --features x86
