#!/usr/bin/env bash
# Rebuild from the pinned C ABI. Run at the repository root.
set -euo pipefail
gate=52de4385937471f7bfda173297f7859d60fd40d7
here=tools/ppc-recip-proof
export RELIFT_AUDIO=null
work=$(mktemp -d "${PPC_PROOF_SCRATCH:-$PWD/../proof-stream}/vmx.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
export TMPDIR="$work"
git archive "$gate" runtime/cpus/ppc/fpcore.c runtime/cpus/ppc/include/relift/ppc/abi.h \
    runtime/core/include/relift/abi_core.h | tar -x -C "$work"
"${CC:-clang}" -std=c11 -O3 -ffp-contract=off -fno-fast-math -I"$work/runtime/core/include" \
    -I"$work/runtime/cpus/ppc/include" "$work/runtime/cpus/ppc/fpcore.c" "$here/generate.c" -lm -o "$work/gen"
"$work/gen" "$work/generated_vmx.rs" "$work/generated_vmx.h"
rs=cpus/ppc/src/generated_vmx.rs
h=runtime/cpus/ppc/generated_vmx.h
cp "$work/generated_vmx.rs" "$rs"
cp "$work/generated_vmx.h" "$h"
sha256sum "$rs" "$h" > "$here/vmx.sha256"
