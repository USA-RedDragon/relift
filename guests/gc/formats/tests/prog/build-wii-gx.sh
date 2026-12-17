#!/bin/sh
# The Wii GX homebrew whose vertex colours are in MEM2 (gxmem2.c), linked the
# ordinary libogc way (devkitPPC's rvl specs).
set -eu
out=${1:?output directory}
dkp=${DEVKITPRO:-/opt/devkitpro}
src=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$out"
"$dkp/devkitPPC/bin/powerpc-eabi-gcc" -DGEKKO -DHW_RVL -mrvl -mcpu=750 -meabi -mhard-float -O2 \
    -I"$dkp/libogc/include" -o "$out/gxmem2.elf" "$src/gxmem2.c" \
    -L"$dkp/libogc/lib/wii" -logc -lm
"$dkp/tools/bin/elf2dol" "$out/gxmem2.elf" "$out/gxmem2.dol"
