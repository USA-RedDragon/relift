#!/usr/bin/env bash
# Exercise the real generator from an export with no Git metadata or tables.
set -euo pipefail
oracle=$(realpath -e -- "${1:?provide the calibration tree}")
here=tools/ppc-recip-proof
scratch=$(realpath -e -- "${PPC_PROOF_SCRATCH:-${TMPDIR:-$PWD}}")
work=$(mktemp -d "$scratch/vmx-test.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
mkdir -p "$work/$here" "$work/cpus/ppc/src" "$work/runtime/cpus/ppc"
cp "$here"/{generate.sh,generate.c,generate.py,check.py,*.sha256} "$work/$here/"
export PPC_PROOF_SCRATCH="$work" GIT_DIR="$work/no-git" LC_ALL=C
cp "$here/vmx.sha256" "$work/expected.sha256"
cd "$work"
bash "$here/generate.sh" "$oracle"
sha256sum -c expected.sha256

# Reject even a mismatch in the second table before replacing either file.
rs=cpus/ppc/src/generated_vmx.rs
h=runtime/cpus/ppc/generated_vmx.h
printf 'keep rust\n' > "$rs"
printf 'keep c\n' > "$h"
{ read -r first; printf '%s\n%064d  %s\n' "$first" 0 "$h"; } < expected.sha256 > "$here/vmx.sha256"
sha256sum "$rs" "$h" "$here/vmx.sha256" > before.sha256
if bash "$here/generate.sh" "$oracle" > rejection.log 2>&1; then
    echo 'accepted a VMX table mismatch' >&2
    exit 1
fi
grep -Fq "  $h" rejection.log
sha256sum -c before.sha256

# A truncated manifest must not silently leave the second output unchecked.
printf '%s\n' "$first" > "$here/vmx.sha256"
if bash "$here/generate.sh" "$oracle" > rejection.log 2>&1; then
    echo 'accepted an incomplete VMX manifest' >&2
    exit 1
fi
cp expected.sha256 "$here/vmx.sha256"

# A mismatch must stop before the compiler runs, even for a valid C tree.
{
    read -r _ file
    printf '%064d  %s\n' 0 "$file"
    cat
} < "$here/oracle.sha256" > bad.sha256
cp bad.sha256 "$here/oracle.sha256"
if CC=false bash "$here/generate.sh" "$oracle" > rejection.log 2>&1; then
    echo 'accepted an unpinned calibration input' >&2
    exit 1
fi
grep -Fq '  runtime/cpus/ppc/fpcore.c' rejection.log
