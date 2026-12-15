#!/bin/sh
# sh audio.sh /path/to/output (devkitPPC + libogc)
set -eu
src=$(cd "$(dirname "$0")" && pwd)
dkp=${DEVKITPRO:-/opt/devkitpro}
mkdir -p "${1:?output directory}"
cd "$1"
i=0
for name in aram ai aesnd; do
    i=$((i + 1))
    "$dkp/devkitPPC/bin/powerpc-eabi-gcc" -DGEKKO -mogc -mcpu=750 -meabi -mhard-float -O2 -Wall -Werror \
        -DCASE_ID=$i -I"$dkp/libogc/include" -o "$name.elf" "$src/audio.c" -L"$dkp/libogc/lib/cube" -laesnd -logc -lm
    "$dkp/tools/bin/elf2dol" "$name.elf" "$name.dol"
done
