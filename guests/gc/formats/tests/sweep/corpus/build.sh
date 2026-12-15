#!/bin/sh
# Build outside the source tree: sh build.sh /path/to/output
set -eu
src=$(cd "$(dirname "$0")" && pwd)
dkp=${DEVKITPRO:-/opt/devkitpro}
mkdir -p "${1:?output directory}"
cd "$1"
i=0
for name in rtt token peek bbox zfreeze aa indirect fog ztex nbt3 texmtx dlist altquad; do
    i=$((i + 1))
    "$dkp/devkitPPC/bin/powerpc-eabi-gcc" -DGEKKO -mogc -mcpu=750 -meabi -mhard-float -O2 -Wall -Werror \
        -DCASE_ID=$i -I"$dkp/libogc/include" -o "$name.elf" "$src/probe.c" -L"$dkp/libogc/lib/cube" -logc -lm
    "$dkp/tools/bin/elf2dol" "$name.elf" "$name.dol"
done
