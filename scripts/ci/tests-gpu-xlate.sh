#!/usr/bin/env bash
# The on-device shader translator (gpus/xlate): builds the static
# library, links the C runner tests/c/rlx_run.c against it through rlx.h only,
# and checks that the tables and modules it makes for the SM86 KAT programs on
# every captured device are byte for byte what relift-gpu-table makes in Rust.
. "$(dirname "$0")/lib.sh"

crate=gpus/xlate
work=${CI_WORK:-$PWD/target/ci-work}/gpu-xlate
target=${CARGO_TARGET_DIR:-$PWD/target}/gpu-xlate
rm -rf "$work"
mkdir -p "$work"

cargo build --manifest-path $crate/Cargo.toml --release --locked --target-dir "$target"
cargo run --manifest-path $crate/Cargo.toml --release --locked --target-dir "$target" -q --example kat -- "$work/kat"
${CC:-clang} -O2 -std=c11 -Wall -Wextra -Werror -I$crate/include $crate/tests/c/rlx_run.c \
  "$target/release/librelift_gpu_xlate.a" -lpthread -ldl -lm -o "$work/rlx_run"

checked=0
for dev in "$work"/kat/*/; do
  dev=${dev%/}
  [ -d "$dev/rust" ] || continue
  "$work/rlx_run" tables "$work/kat/programs" "$dev/device.json" "$dev/c" 3
  cmp -s "$dev/rust/table.rlspv" "$dev/c/table.rlspv" || { echo "table.rlspv differs for $dev"; exit 1; }
  for f in table.rlspv table.rlspi table.stamp table.device failed.txt; do
    cmp "$dev/rust/$f" "$dev/c/$f"
  done
  for spv in "$dev"/one/*.spv; do
    key=$(basename "$spv" .spv)
    "$work/rlx_run" one "$dev/device.json" "$work/kat/programs/programs/$key.bin" "$dev/c-$key.spv" >/dev/null
    cmp "$spv" "$dev/c-$key.spv"
    checked=$((checked + 1))
  done
  "$work/rlx_run" stop "$work/kat/programs" "$dev/device.json" "$dev/stopped"
  [ ! -e "$dev/stopped/table.rlspv" ] || { echo "a stopped run wrote a table for $dev"; exit 1; }
done
[ "$checked" -gt 0 ] || { echo "no module was compared"; exit 1; }

# The runtime with the library linked: the first start makes the tables a
# device lacks, byte for byte the Rust ones, and keeps them until the device
# description or the translator changes (test_nvn_xlate.c).
export TMPDIR="$work"
dev=$(ls -d "$work"/kat/*/ | head -1)
dev=${dev%/}
ln -sfn "$work/kat/programs/programs" "$dev/programs"
make -C runtime -j "$(getconf _NPROCESSORS_ONLN)" CC=clang BUILD="$work/runtime" XLATE_LIB="$target/release/librelift_gpu_xlate.a" \
  "$work/runtime/switch_tests"
RELIFT_XLATE_KAT="$dev" RELIFT_XLATE_KAT_RUST="$dev/rust" "$work/runtime/switch_tests" nvn_
# Again with no Vulkan loader (the hosted runner has none; this host may), and once per program as the one the
# run-time translation test picks (its listing order is the machine's).
env -u RELIFT_VK_REQUIRE RELIFT_VULKAN_LIBRARY=/nonexistent/libvulkan RELIFT_XLATE_KAT="$dev" RELIFT_XLATE_KAT_RUST="$dev/rust" \
  "$work/runtime/switch_tests" nvn_
for spv in "$dev"/one/*.spv; do
  key=$(basename "$spv" .spv)
  [ -e "$work/kat/programs/programs/$key.bin" ] || continue
  RELIFT_XLATE_KAT_KEY="$key" RELIFT_XLATE_KAT="$dev" RELIFT_XLATE_KAT_RUST="$dev/rust" \
    "$work/runtime/switch_tests" nvn_a_program_missing_from_the_table_is_translated_at_run_time_and_kept
done

echo "gpu-xlate: $checked modules and every device's tables match the Rust translator"
