#!/bin/sh
# The Wii homebrew linked the ordinary libogc way (devkitPPC's rvl specs: crt0,
# SYS_Init, IOS reload, LWP threads, VIDEO, WPAD over libbte/libwiiuse).
set -eu
out=${1:?output directory}
dkp=${DEVKITPRO:-/opt/devkitpro}
src=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$out"
"$dkp/devkitPPC/bin/powerpc-eabi-gcc" -DGEKKO -DHW_RVL -mrvl -mcpu=750 -meabi -mhard-float -O2 \
    -I"$dkp/libogc/include" -o "$out/wiiboot.elf" "$src/wiiboot.c" \
    -L"$dkp/libogc/lib/wii" -lwiiuse -lbte -logc -lm
"$dkp/tools/bin/elf2dol" "$out/wiiboot.elf" "$out/wiiboot.dol"
