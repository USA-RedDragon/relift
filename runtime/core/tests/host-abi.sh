#!/usr/bin/env bash
# Check the real cartridge ABI on x86-64 and big-endian 32-bit PowerPC.
set -euo pipefail
cd "$(dirname "$0")/../.."
scratch=$(mktemp -d)
trap 'rm -rf -- "$scratch"' EXIT
for cpu in z80 sm83 arm32; do
    "$@" -std=gnu11 -Werror -Icore/include -I"cpus/$cpu/include" -include "relift/$cpu/abi.h" -x c -c -o "$scratch/$cpu.o" - <<'C'
_Static_assert(sizeof(rl_u128) == 16, "wide storage");
_Static_assert(_Alignof(rl_ctx_common) == 8, "core slot alignment");
_Static_assert(sizeof(rl_ctx_common) == 56, "core slot widths");
_Static_assert(sizeof(rl_unit) == (sizeof(void *) == 4 ? 76 : 104), "unit layout");
C
done
