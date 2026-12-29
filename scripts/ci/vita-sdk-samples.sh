#!/usr/bin/env bash
. "$(dirname "$0")/lib.sh"

sdk_release=sdk-snapshot-20260825.611.1
sdk_file=vitasdk-x86_64-linux-gnu-2026-08-25_12-51-16.tar.bz2
sdk_sha256=ff0e1aa1d968222a98836fcb90ed2cd3e6f5b53074e94d69f8057c718b607a06
samples_commit=fe8fbef570f3280586c0c20157146e3faefb2181
samples_sha256=73a9f9decf064fe352b5d8e4d38e4238505315318b7587b7244bd7d31bb215e7

work=$CI_WORK/vita-sdk-$sdk_sha256
if [ ! -x "$work/sdk/bin/arm-vita-eabi-gcc" ]; then
  fetch "https://github.com/vitasdk/autobuilds/releases/download/$sdk_release/$sdk_file" "$sdk_sha256" \
    "$CI_WORK/$sdk_file" 600
  rm -rf "$work/sdk"
  mkdir -p "$work/sdk"
  tar -xjf "$CI_WORK/$sdk_file" -C "$work/sdk" --strip-components=1 --no-same-owner
fi
samples=$CI_WORK/vita-samples-$samples_commit
if [ ! -d "$samples/hello_world" ]; then
  fetch "https://codeload.github.com/vitasdk/samples/tar.gz/$samples_commit" "$samples_sha256" \
    "$CI_WORK/vita-samples-$samples_commit.tar.gz"
  rm -rf "$samples"
  mkdir -p "$samples"
  tar -xzf "$CI_WORK/vita-samples-$samples_commit.tar.gz" -C "$samples" --strip-components=1 --no-same-owner
fi
export RELIFT_VITASDK=$work/sdk RELIFT_VITASDK_SAMPLES=$samples
if [ -n "${RELIFT_HARNESS_DIR:-}" ]; then
  exec python3 -I scripts/ci/linux_harness.py vita
fi
cargo test -p relift --locked --test e2e_vita _sample_
