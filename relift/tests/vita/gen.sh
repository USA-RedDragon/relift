#!/bin/sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
bin=${DEVKITARM:-/opt/devkitpro/devkitARM}/bin
for n in threads missing; do
    "$bin/arm-none-eabi-gcc" -S -O2 -mthumb -march=armv7-a -mfloat-abi=soft -ffreestanding -fno-builtin \
        -fno-common -fno-zero-initialized-in-bss -fno-asynchronous-unwind-tables -fno-unwind-tables \
        -fno-ident -fno-verbose-asm -o - "$here/$n.c" |
        sed -E -e '/^[[:space:]]*@/d' -e 's/[[:space:]]+@.*$//' \
            -e 's/^[[:space:]]*\.section[[:space:]]+\.(rodata|text)[^,]*(,.*)?$/\t.text/' \
            -e 's/^[[:space:]]*\.section[[:space:]]+\.(bss|data)[^,]*(,.*)?$/\t.data/' \
            -e 's/^[[:space:]]*\.bss$/\t.data/' \
            -e '/^[[:space:]]*\.(eabi_attribute|file|ident|size)[[:space:]]/d' >"$here/$n.s"
    cat "$here/stubs.s" >>"$here/$n.s"
done
