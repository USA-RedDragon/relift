#!/bin/sh
set -eu
cd "$(dirname "$0")/../../../.."
d=$(mktemp -d)
trap 'rm -rf -- "$d"' EXIT
for xlen in 32 64; do
    "${CC:-clang}" -std=c11 -O2 -D_GNU_SOURCE -DRL_LINUX_RV"$xlen" -Icore/include -Icore -Iguests/linux \
        -ffunction-sections -fdata-sections -Wl,--gc-sections guests/linux/riscv/arch_riscv.c \
        guests/linux/sys_fs.c guests/linux/gorder.c guests/linux/tests/riscv/ranges.c -o "$d/ranges"
    "$d/ranges"
    printf 'RV%s range arguments passed\n' "$xlen"
done
