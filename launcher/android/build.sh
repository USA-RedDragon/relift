#!/usr/bin/env bash
# Use the NDK compiler for both Rust's final link and C dependencies.
set -euo pipefail
bin=${ANDROID_NDK_HOME:?}/toolchains/llvm/prebuilt/linux-x86_64/bin
export CC_aarch64_linux_android=$bin/aarch64-linux-android28-clang
export AR_aarch64_linux_android=$bin/llvm-ar
export CARGO_TARGET_AARCH64_LINUX_ANDROID_LINKER=$CC_aarch64_linux_android
sep=$'\x1f'
flags=${CARGO_ENCODED_RUSTFLAGS-}
if [[ ! -v CARGO_ENCODED_RUSTFLAGS && -n ${RUSTFLAGS-} ]]; then
  IFS=' ' read -r -d '' -a plain < <(printf '%s\0' "$RUSTFLAGS")
  for arg in "${plain[@]}"; do
    flags+="${flags:+$flags$sep}$arg"
  done
fi
export CARGO_ENCODED_RUSTFLAGS="${flags:+$flags$sep}-Ctarget-cpu=generic${sep}-Clink-arg=-mcpu=generic${sep}-Clink-arg=-Wl,-z,max-page-size=16384"
export CFLAGS_aarch64_linux_android="${CFLAGS_aarch64_linux_android:+$CFLAGS_aarch64_linux_android }-mcpu=generic"
export CXXFLAGS_aarch64_linux_android="${CXXFLAGS_aarch64_linux_android:+$CXXFLAGS_aarch64_linux_android }-mcpu=generic"
exec cargo rustc --locked --lib --crate-type cdylib --target aarch64-linux-android "$@"
