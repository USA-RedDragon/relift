#!/bin/sh
# sh disc.sh OUT [DOL] builds a short, unencrypted GameCube image.
set -eu
src=$(cd "$(dirname "$0")" && pwd)
dkp=${DEVKITPRO:-/opt/devkitpro}
ppc=$dkp/devkitPPC/bin/powerpc-eabi
mkdir -p "${1:?output directory}"
if [ $# -gt 1 ]; then
    cp "$2" "$1/main.dol"
else
    "$ppc-gcc" -DGEKKO -mogc -mcpu=750 -meabi -mhard-float -O2 -Wall -Werror \
        -I"$dkp/libogc/include" -o "$1/main.elf" "$src/disc.c" -L"$dkp/libogc/lib/cube" -logc -lm
    "$dkp/tools/bin/elf2dol" "$1/main.elf" "$1/main.dol"
fi
cd "$1"
"$ppc-gcc" -mcpu=750 -nostdlib -ffreestanding -msdata=none -Os -Wall -Werror \
    -Wl,-Ttext=0x81200000,-e,entry -o loader.elf "$src/apploader.c"
"$ppc-objcopy" -O binary -j .text -j .rodata loader.elf loader.bin
"$ppc-objcopy" -O binary -j .text loader.elf text.bin
"$ppc-nm" loader.elf > loader.sym
python3 "$src/disc.py"
