#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/../.."
: "${RELIFT_GFX7_DEVICE:?set a Vulkan physical-device name substring}"
work=$(mktemp -d "${TMPDIR:?}/gfx7-wave.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
export RELIFT_GFX7_KRUN="$work/krun"
"${CC:-cc}" -O1 gpus/sm86/kat/compute/krun.c -lvulkan -lm -o "$RELIFT_GFX7_KRUN"
cargo test --locked -p relift-gpu-amdgpu --test lower -- gfx7:: --nocapture --test-threads=1 2>&1 | tee "$work/results"
grep -q '^GFX7 Vulkan readback:' "$work/results" || { echo 'no GFX7 Vulkan readback' >&2; exit 1; }
