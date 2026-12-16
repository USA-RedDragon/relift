#!/bin/sh
# The WPAD probe with libogc's own start-up, run on the IOS HLE.
set -eu
out=${1:?output directory}
dkp=${DEVKITPRO:-/opt/devkitpro}
cc=$dkp/devkitPPC/bin/powerpc-eabi-gcc
src=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$out"
"$cc" -DGEKKO -DHW_RVL -mrvl -mcpu=750 -meabi -mhard-float -O2 -I"$dkp/libogc/include" \
    -o "$out/wpad.elf" "$src/wpad.c" -L"$dkp/libogc/lib/wii" -lwiiuse -lbte -logc -lm
"$dkp/tools/bin/elf2dol" "$out/wpad.elf" "$out/wpad.dol"
