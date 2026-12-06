#!/bin/sh
# Rebuilds hello.rpx from hello.c with devkitPPC and wut (both free; /opt/devkitpro).
set -e
export DEVKITPRO=${DEVKITPRO:-/opt/devkitpro}
cc=$DEVKITPRO/devkitPPC/bin/powerpc-eabi-gcc
out=${1:-hello.rpx}
dir=$(cd "$(dirname "$0")" && pwd)
t=$(mktemp -d)
$cc -mcpu=750 -meabi -mhard-float -O2 -I$DEVKITPRO/wut/include -D__WIIU__ -D__WUT__ -c "$dir/hello.c" -o "$t/main.o"
$cc -specs=$DEVKITPRO/wut/share/wut.specs "$t/main.o" -L$DEVKITPRO/wut/lib -lwut -o "$t/hello.elf"
$DEVKITPRO/tools/bin/elf2rpl "$t/hello.elf" "$out"
rm -rf "$t"
