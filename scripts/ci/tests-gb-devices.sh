#!/usr/bin/env bash
# The Game Boy devices crate's tests and the Linux run-time code engine's
# (cpus/rtcode, with its x86 frontend), in the release profile.
. "$(dirname "$0")/lib.sh"

linux_rtcode=$(cargo tree --manifest-path cpus/rtcode/Cargo.toml --locked --target x86_64-unknown-linux-gnu --edges normal --prefix none)
if grep -Eq '^(relift-rtjit|cranelift-codegen) ' <<< "$linux_rtcode"; then
  echo 'The Linux runtime archive must not depend on the Windows JIT' >&2
  exit 1
fi

cargo test --manifest-path guests/gb/devices/Cargo.toml --release --locked --features interpreter
cargo test --manifest-path cpus/rtcode/Cargo.toml --release --locked --no-default-features --features x86
