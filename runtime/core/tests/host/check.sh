#!/usr/bin/env bash
# Compare the real cartridge accessors on native and big-endian PPC32.
set -euo pipefail
cd "$(dirname "$0")/../../../.."
out=$(mktemp -d)
trap 'rm -rf -- "$out"' EXIT
bash runtime/core/tests/host-abi.sh cc
bash runtime/core/tests/host-abi.sh zig cc -target powerpc-linux-musleabihf
cc -std=gnu11 -O2 -Werror -U__SIZEOF_INT128__ -Iruntime/core/include runtime/core/tests/host/wide.c -o "$out/wide"
"$out/wide"
for cpu in z80 sm83 arm32; do
    flags=(-std=gnu11 -O2 -Werror -I runtime/core/include -I "runtime/cpus/$cpu/include" -include "relift/$cpu/abi.h" runtime/core/tests/host/memory.c)
    if [[ $cpu != arm32 ]]; then flags+=(-DRL_TEST_WIDE_MEMORY); fi
    cc "${flags[@]}" -o "$out/native"
    "$out/native"
    zig cc -target powerpc-linux-musleabihf -static "${flags[@]}" -o "$out/ppc"
    qemu-ppc "$out/ppc" || { printf '%s guest memory mismatch (exit %s)\n' "$cpu" "$?"; exit 1; }
done
