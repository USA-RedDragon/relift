#!/bin/sh
# Rebuilds the fixture RPXs from their C sources with devkitPPC and wut (both free; /opt/devkitpro):
# build.sh [name] [out]  (name: log, default log)
set -e
export DEVKITPRO=${DEVKITPRO:-/opt/devkitpro}
cc=$DEVKITPRO/devkitPPC/bin/powerpc-eabi-gcc
name=${1:-log}
dir=$(cd "$(dirname "$0")" && pwd)
out=${2:-$dir/$name.rpx}
t=$(mktemp -d)
$cc -mcpu=750 -meabi -mhard-float -O2 -I$DEVKITPRO/wut/include -D__WIIU__ -D__WUT__ -c "$dir/$name.c" -o "$t/main.o"
$cc -specs=$DEVKITPRO/wut/share/wut.specs "$t/main.o" -L$DEVKITPRO/wut/lib -lwut -o "$t/$name.elf"
$DEVKITPRO/tools/bin/elf2rpl "$t/$name.elf" "$out"
rm -rf "$t"
