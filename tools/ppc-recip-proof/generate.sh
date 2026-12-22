#!/usr/bin/env bash
# Rebuild from the pinned C ABI. Run at the repository root.
set -euo pipefail
if [[ $# != 1 || -z $1 ]]; then
    echo "usage: bash $0 CALIBRATION_TREE (see tools/ppc-recip-proof/README.md)" >&2
    exit 2
fi
here=tools/ppc-recip-proof
export RELIFT_AUDIO=null
scratch=$(realpath -e -- "${PPC_PROOF_SCRATCH:-${TMPDIR:-$PWD}}")
work=$(mktemp -d "$scratch/vmx.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
export TMPDIR="$work"
mkdir -p "$work/runtime/cpus/ppc/include/relift/ppc" "$work/runtime/core/include/relift"
inputs=(runtime/cpus/ppc/fpcore.c runtime/cpus/ppc/include/relift/ppc/abi.h
        runtime/core/include/relift/abi_core.h)
for file in "${inputs[@]}"; do
    cp -- "$1/$file" "$work/$file"
done
# Compare complete manifests: sha256sum -c alone accepts missing rows.
(cd "$work" && sha256sum "${inputs[@]}") | diff -u "$here/oracle.sha256" -
mkdir "$work/scratch"
"${CC:-clang}" -std=c11 -O3 -ffp-contract=off -fno-fast-math -fPIC -shared \
    -I"$work/runtime/core/include" -I"$work/runtime/cpus/ppc/include" \
    "$work/runtime/cpus/ppc/fpcore.c" "$here/generate.c" -lm -o "$work/scratch/call.so"
# Keep the sampler and its alternate-input checks isolated from the checkout.
cp "$here"/{generate,check}.py "$work/"
(cd "$work" && python3 -IB generate.py && python3 -IB check.py)
rs=cpus/ppc/src/generated_vmx.rs
h=runtime/cpus/ppc/generated_vmx.h
mkdir -p "$work/${rs%/*}"
mv "$work/vmx_samples.rs" "$work/$rs"
mv "$work/vmx_samples.h" "$work/$h"
(cd "$work" && sha256sum "$rs" "$h") | diff -u "$here/vmx.sha256" -
cp "$work/$rs" "$rs"
cp "$work/$h" "$h"
