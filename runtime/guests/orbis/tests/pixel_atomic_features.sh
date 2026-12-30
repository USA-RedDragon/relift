#!/usr/bin/env bash
set -euo pipefail
binary=${1:?provide the path to orbis_tests}
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
"${CC:-cc}" -std=c11 -fPIC -shared -Wall -Wextra -Werror -I"$here/../../../gpuapi/vk/gen" \
    "$here/tool/pixel_atomic_loader.c" -ldl -o "$work/loader.so"
export RELIFT_VULKAN_LIBRARY="$work/loader.so" RELIFT_VK_REQUIRE=1
unset RELIFT_TEST_PIXEL_ATOMIC_MASK
"$binary" orbis_gfx10_pixel_atomic 2>&1 | tee "$work/control"
grep -Fq 'pixel atomic: exact R32_UINT op=1 outputs=2' "$work/control"
grep -Fq 'CPU overwrite then exact redraw' "$work/control"
grep -Fq 'CPU overwrite then release without republication' "$work/control"
for mask in fragment format stage set; do
    RELIFT_TEST_PIXEL_ATOMIC_MASK=$mask "$binary" orbis_gfx10_pixel_atomic 2>&1 | tee "$work/$mask"
    grep -Fq "pixel atomic injected $mask" "$work/$mask"
    grep -Fq 'pixel atomic: unchanged page and fence:' "$work/$mask"
done
