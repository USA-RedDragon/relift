#!/bin/sh
# Builds cpuexact.bin from cpuexact.c with the pinned zig's clang (the bytes
# are the compiler's, so the compiler is pinned: ZIG_VERSION in
# scripts/ci/lib.sh). Usage: cpuexact.sh [DEST]
set -eu
here=$(cd "$(dirname "$0")" && pwd)
dest=${1:-$here}
out=$(mktemp -d "${TMPDIR:-$HOME/.cache}/cpuexact.XXXXXX")
zig cc -target aarch64-freestanding-none -mcpu=generic+crc+crypto -O2 -ffreestanding -fno-builtin -fno-pic \
    -fno-jump-tables -fno-asynchronous-unwind-tables -fno-unwind-tables -nostdlib \
    -Wl,-T,"$here/cpuexact.ld" -o "$out/cpuexact.elf" "$here/cpuexact.c"
zig objcopy -O binary "$out/cpuexact.elf" "$dest/cpuexact.bin"
rm -rf "$out"
