#!/usr/bin/env bash
# Use the NDK compiler for both Rust's final link and C dependencies.
set -euo pipefail
bin=${ANDROID_NDK_HOME:?}/toolchains/llvm/prebuilt/linux-x86_64/bin
export CC_aarch64_linux_android=$bin/aarch64-linux-android28-clang
export AR_aarch64_linux_android=$bin/llvm-ar
export CARGO_TARGET_AARCH64_LINUX_ANDROID_LINKER=$CC_aarch64_linux_android
export CARGO_TARGET_AARCH64_LINUX_ANDROID_RUSTFLAGS='-C link-arg=-Wl,-z,max-page-size=16384'
cargo rustc --locked --lib --crate-type cdylib --target aarch64-linux-android "$@"
