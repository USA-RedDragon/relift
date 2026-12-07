#!/bin/sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
dest=${1:-$here}
out=$(mktemp -d "${TMPDIR:-$HOME/.cache}/cpuexact.XXXXXX")
clang --target=aarch64-none-elf -march=armv8-a+crc+crypto -O2 -ffreestanding -fno-builtin -fno-pic -fno-jump-tables \
    -fno-asynchronous-unwind-tables -fno-unwind-tables -nostdlib \
    -fuse-ld=lld -Wl,-T,"$here/cpuexact.ld" -Wl,--no-relax -o "$out/cpuexact.elf" "$here/cpuexact.c"
llvm-objcopy -O binary --only-section=.text --only-section=.rodata "$out/cpuexact.elf" "$dest/cpuexact.bin"
clang --version | sed -n 's/.*clang version \([0-9]*\)\..*/\1/p' | head -1 > "$dest/cpuexact.clang"
rm -rf "$out"
