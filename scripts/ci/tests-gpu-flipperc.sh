#!/usr/bin/env bash
# The GameCube/Wii GPU front end's C ABI (gpus/flipperc): its Rust tests, then
# the static library linked into the C runner tests/c/rlfl_run.c through rlfl.h
# only, driven with lesson 8's first frame, and the programs it hands the sink
# checked with spirv-val.
. "$(dirname "$0")/lib.sh"

crate=gpus/flipperc
work=${CI_WORK:-$PWD/target/ci-work}/gpu-flipperc
target=${CARGO_TARGET_DIR:-$PWD/target}/gpu-flipperc
rm -rf "$work"
mkdir -p "$work"

spirv_val=$(spirv_val_dir)
cargo test --manifest-path $crate/Cargo.toml --locked --target-dir "$target" 2>&1 | tee "$work/test.log"
grep -Eq 'test result: ok\. [1-9][0-9]* passed' "$work/test.log" || { echo "no flipperc test ran"; exit 1; }
cargo build --manifest-path $crate/Cargo.toml --release --locked --target-dir "$target"
${CC:-clang} -O2 -std=c11 -Wall -Wextra -Werror -I$crate/include $crate/tests/c/rlfl_run.c \
  "$target/release/librelift_gpu_flipperc.a" -lpthread -ldl -lm -o "$work/rlfl_run"
"$work/rlfl_run" gpus/flipper/src/testdata/lesson08-frame1.fifo "$work"
for p in vert frag; do
  "$spirv_val/spirv-val" --target-env vulkan1.2 "$work/$p.spv"
done

echo "gpu-flipperc: lesson 8's frame through rlfl.h, its programs valid SPIR-V"
