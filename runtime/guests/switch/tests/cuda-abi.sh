#!/usr/bin/env bash
set -euo pipefail
runner=$(realpath -- "$1")
root=$(cd -- "$(dirname -- "$0")/../../../.." && pwd)
work=$(mktemp -d "${TMPDIR:?Set TMPDIR to a private scratch directory}/nvn-cuda-XXXXXX")
trap 'rm -rf -- "$work"' EXIT
export RELIFT_VIDEO=headless RELIFT_VK_REQUIRE=1
check=nvn_cuda_uses_sampled_and_storage_handles_from_the_launch_parameters
(cd "$root/runtime"; RELIFT_CUDA_KAT_DEVICE_OUT="$work/device.json" "$runner" "$check")
(cd "$root"; cargo run --locked --offline -j2 -p relift-gpu-table --example cuda_copy_texel -- "$work/pack" "$work/device.json")
(cd "$root/runtime"; RELIFT_CUDA_KAT_FIXTURE="$work/pack" "$runner" "$check")
python3 -I "$root/runtime/guests/switch/tests/check_cuda_capture.py" "$work/pack"
