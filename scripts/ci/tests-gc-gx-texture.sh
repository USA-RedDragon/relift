#!/usr/bin/env bash
# The GameCube GPU's texture path end to end: lesson 8's first frame through the
# front end's generated programs (gpus/flipperc) and the runtime's Vulkan
# renderer (runtime/guests/gc/gxvk.c) on lavapipe, the cube face's pixels checked
# against flat-texture renders (gpus/flipperc/tests/c/gx_texture.c). Exit 77 of
# the test (no Vulkan device) fails the job: CI installs mesa-vulkan-drivers.
. "$(dirname "$0")/lib.sh"

crate=gpus/flipperc
work=${CI_WORK:-$PWD/target/ci-work}/gc-gx-texture
target=${CARGO_TARGET_DIR:-$PWD/target}/gpu-flipperc
rm -rf "$work"
mkdir -p "$work"

cargo build --manifest-path $crate/Cargo.toml --release --locked --target-dir "$target"
make -C runtime -j"$(nproc)" BUILD="$work/rt" "$work/rt/librelift_gc.a" "$work/rt/librelift_core.a"
rt=runtime
${CC:-clang} -O2 -std=c11 -Wall -Wextra -Werror -D_GNU_SOURCE \
  -I$crate/include -I$rt/guests/gc -I$rt/core/include -I$rt/core \
  $crate/tests/c/gx_texture.c \
  "$work/rt/librelift_gc.a" "$work/rt/librelift_core.a" \
  "$target/release/librelift_gpu_flipperc.a" -lpthread -ldl -lm -o "$work/gx_texture"
"$work/gx_texture" gpus/flipper/src/testdata/lesson08-frame1.fifo | tee "$work/run.log"
grep -q '^gx_texture: ok$' "$work/run.log"
echo "gc-gx-texture: the cube face holds the texture's colours"

${CC:-clang} -O2 -std=c11 -Wall -Wextra -Werror -D_GNU_SOURCE \
  -I$crate/include -I$rt/guests/gc -I$rt/core/include -I$rt/core \
  $crate/tests/c/gx_feedback.c \
  "$work/rt/librelift_gc.a" "$work/rt/librelift_core.a" \
  "$target/release/librelift_gpu_flipperc.a" -lpthread -ldl -lm -o "$work/gx_feedback"
"$work/gx_feedback"
RELIFT_GC_PE=ordered "$work/gx_feedback"
