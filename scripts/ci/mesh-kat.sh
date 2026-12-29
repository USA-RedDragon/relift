#!/usr/bin/env bash
# Draw the recorded task and mesh known answers on the pinned lavapipe with
# the native and compute back ends; the two images must agree word for word.
# Then run the recorded compute known answers there for every host preset, and the recorded transform
# feedback known answers through both capture paths: each must give the NVIDIA capture word for word.
. "$(dirname "$0")/lib.sh"

icd=$(lavapipe_icd)
spirv_val=$(spirv_val_dir)
export KAT_VK_INCLUDE=$(vulkan_include_dir)
cargo build --locked --release -p relift-gpu-sm86 --example mesh --example xlate
target=${CARGO_TARGET_DIR:-$ROOT/target}
PATH="$spirv_val:$PATH" VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" CARGO_TARGET_DIR="$target" \
  KAT_DEV=llvmpipe KAT_HOST=lavapipe \
  python3 -I gpus/sm86/kat/mesh/kat.py "$CI_WORK/mesh-kat" --replay gpus/sm86/tests/kat/mesh.txt
PATH="$spirv_val:$PATH" VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" CARGO_TARGET_DIR="$target" \
  KAT_DEVS=llvmpipe \
  python3 -I gpus/sm86/kat/compute/kat.py "$CI_WORK/compute-kat" --replay gpus/sm86/tests/kat/compute.txt
PATH="$spirv_val:$PATH" VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" CARGO_TARGET_DIR="$target" \
  RELIFT_SPIRV_VAL_REQUIRE=1 RELIFT_BRX_KRUN="$CI_WORK/compute-kat/krun" \
  cargo test --locked -p relift-gpu-sm86 --test kat maxwell_carved_brx_stores_the_selected_case -- --nocapture
PATH="$spirv_val:$PATH" VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" CARGO_TARGET_DIR="$target" \
  RELIFT_SPIRV_VAL_REQUIRE=1 RELIFT_BRX_KRUN="$CI_WORK/compute-kat/krun" RELIFT_BRX_DEVICE=llvmpipe \
  cargo test --locked -p relift-gpu-sm86 --test bank_bounds -- --nocapture
for mem in "" 1; do
  PATH="$spirv_val:$PATH" VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" CARGO_TARGET_DIR="$target" \
    KAT_DEV=llvmpipe KAT_HOST=lavapipe KAT_XFB_MEMORY="$mem" \
    python3 -I gpus/sm86/kat/xfb/kat.py "$CI_WORK/xfb-kat" --replay gpus/sm86/tests/kat/xfb.txt
done
# Geometry programs run as compute shaders (a host without geometry shaders): every output topology against the
# translated geometry shader on the same device, word for word.
PATH="$spirv_val:$PATH" VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" CARGO_TARGET_DIR="$target" \
  KAT_DEV=llvmpipe KAT_HOST=lavapipe KAT_REF_DEV=llvmpipe KAT_VK_INCLUDE="$KAT_VK_INCLUDE" \
  python3 -I gpus/sm86/kat/gscomp/kat.py "$CI_WORK/gscomp-kat" --replay gpus/sm86/tests/kat/gscomp.txt
# The probed denormal corrections, translated and run on the same lavapipe: every one must give the
# flushing results SM86 gives.
PATH="$spirv_val:$PATH" VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" CARGO_TARGET_DIR="$target" \
  KAT_DEVS=llvmpipe \
  python3 -I gpus/sm86/kat/flush/fix.py "$CI_WORK/flush-fix" run
