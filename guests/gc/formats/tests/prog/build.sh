#!/bin/sh
# Builds the freestanding GameCube test programs with devkitPPC (no
# libogc): uart.dol (text through the debug UART) and ps.dol (paired
# singles, quantized loads and stores, scalar floating point). Run from
# anywhere; writes beside this script.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
dkp=${DEVKITPRO:-/opt/devkitpro}
cc=$dkp/devkitPPC/bin/powerpc-eabi-gcc
elf2dol=$dkp/tools/bin/elf2dol
cd "$here"
for p in uart ps sup; do
	"$cc" -mcpu=750 -meabi -mhard-float -Wa,-mgekko -O2 -ffreestanding \
		-nostdlib -nostartfiles -fno-builtin -T uart.ld -Wl,--gc-sections \
		-o "$p.elf" start.S "$p.c"
	"$elf2dol" "$p.elf" "$p.dol"
	rm "$p.elf"
done
