#!/bin/sh
# Builds uart.dol (and uart.elf) with devkitPPC: a freestanding GameCube
# program at 0x80003100, no libogc. Run from anywhere; writes beside this
# script.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
dkp=${DEVKITPRO:-/opt/devkitpro}
cc=$dkp/devkitPPC/bin/powerpc-eabi-gcc
elf2dol=$dkp/tools/bin/elf2dol
cd "$here"
"$cc" -mcpu=750 -meabi -mhard-float -O2 -ffreestanding -nostdlib -nostartfiles \
	-fno-builtin -T uart.ld -Wl,--gc-sections \
	-o uart.elf start.S uart.c
"$elf2dol" uart.elf uart.dol
