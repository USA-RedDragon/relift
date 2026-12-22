#!/bin/sh
# Run from runtime/ with a built core_tests, on a Vulkan host (lavapipe works).
set -eu
build=${1:-build/host}
dir=$(mktemp -d "$build/vendor-test.XXXXXX")
trap 'rm -rf "$dir" "$build/libdlssgfg.so"' EXIT
${CC:-cc} -std=c11 -fPIC -shared -Icore -Icore/include core/tests/vendor/fake.c -o "$dir/libxess.so"
ln "$dir/libxess.so" "$dir/libfsr4.so"
export RELIFT_XESS_DIR=$dir RELIFT_FSR4_DIR=$dir RELIFT_TEST_VENDOR_LOG=$dir/log
check() {
    : > "$dir/log"
    RELIFT_UPSCALER=$1 "$build/core_tests" vendor_shared_library_contract
    actual=$(cat "$dir/log")
    if [ "$actual" != "$2" ]; then
        echo "$1 calls: expected $2, got $actual" >&2
        exit 1
    fi
}
check fsr4 PQQ
check xess IDFCAVEXR
rm "$dir/libfsr4.so"
check auto IDFCAVEXR
ln "$dir/libxess.so" "$dir/libfsr4.so"
RELIFT_TEST_XESS_REJECT=1 check auto IPDFQQ
export RELIFT_TEST_VENDOR_REJECT=1
check xess IDF
check fsr4 P
unset RELIFT_TEST_VENDOR_REJECT
ln "$dir/libxess.so" "$dir/libfsr4fg.so"
export RELIFT_FSR4FG_DIR=$dir
: > "$dir/log"
"$build/core_tests" framegen_external_library_contract
[ "$(cat "$dir/log")" = 'CSMD' ]
# DLSS Frame Generation is found beside the program only.
ln "$dir/libxess.so" "$build/libdlssgfg.so"
export RELIFT_TEST_FG_REAL=1
: > "$dir/log"
"$build/core_tests" framegen_dlss_library_gets_the_real_inputs
[ "$(cat "$dir/log")" = 'CSMD' ]
unset RELIFT_TEST_FG_REAL
# What DLSS Frame Generation is handed: the fake keeps each frame for the test to check.
export RELIFT_TEST_FG_FRAMES=$dir/frames
for t in backbuffer_uses_rgba_slot_for_bgra_swapchain motion_is_in_output_pixels_without_jitter \
    makes_still_camera_pairs_with_zero_motion scene_only_pair_hands_zero_motion_and_depth \
    resets_only_at_a_start_a_cut_or_a_broken_chain hudless_is_the_upscaled_scene_before_the_ui \
    without_a_frame_before_its_ui_hands_no_hudless refuses_a_pair_with_an_unavailable_required_hud; do
    "$build/core_tests" "framegen_dlss_$t"
done
# A real presenter must send a seed and a midpoint through the DLSS provider.
rm "$dir/libxess.so" "$dir/libfsr4.so" "$dir/libfsr4fg.so"
: > "$dir/log"
: > "$dir/frames"
"$build/core_tests" framegen_presenter_blits_rgba_slots_to_a_bgra_swapchain
[ "$(cat "$dir/log")" = 'GCSMD' ]
