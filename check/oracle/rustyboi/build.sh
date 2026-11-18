#!/bin/sh
# Builds the rustyboi oracle (librelift_gb_oracle.a) with cargo; cargo
# fetches rustyboi-core at the commit Cargo.toml pins. Usage:
# build.sh [cache dir]. The cache dir (default ~/.cache/relift/gb-oracle)
# gets target/ and lib/librelift_gb_oracle.a. CARGO_TARGET_DIR overrides
# the target dir.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
cache=${1:-$HOME/.cache/relift/gb-oracle}
target=${CARGO_TARGET_DIR:-$cache/target}
mkdir -p "$cache/lib"
cargo build --release --locked --manifest-path "$here/Cargo.toml" --target-dir "$target"
cp "$target/release/librelift_gb_oracle.a" "$cache/lib/librelift_gb_oracle.a"
echo "$cache/lib/librelift_gb_oracle.a"
