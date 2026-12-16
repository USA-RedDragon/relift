#!/bin/sh
# Minimal PowerPC entry rather than an IOS-dependent system startup.
set -eu
out=${1:?output directory}
dkp=${DEVKITPRO:-/opt/devkitpro}
cc=$dkp/devkitPPC/bin/powerpc-eabi-gcc
src=$(dirname "$0")
mkdir -p "$out"
"$cc" -DGEKKO -DHW_RVL -mcpu=750 -mno-eabi -msdata=none -mhard-float -Wa,-mgekko -O2 \
    -ffreestanding -nostdlib -nostartfiles -fno-builtin -I"$dkp/libogc/include" \
    -Wl,--gc-sections,--defsym=main_=main,-Ttext=0x80004000 -T "$src/uart.ld" \
    -o "$out/wii.elf" "$src/start.S" "$src/wii.c" -L"$dkp/libogc/lib/wii" -logc
"$dkp/tools/bin/elf2dol" "$out/wii.elf" "$out/wii.dol"
