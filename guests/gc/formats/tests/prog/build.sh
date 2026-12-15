#!/bin/sh
# Builds the GameCube test programs with devkitPPC: the freestanding ones
# (no libogc): uart.dol (text through the debug UART), ps.dol (paired
# singles, quantized loads and stores, scalar floating point) and sup.dol
# (the supervisor instructions), midrun.dol and pe.dol (draw sync); and
# hello.dol, linked with libogc (its
# start-up, exception vectors and threads; SYS_STDIO_Report) and
# pingpong.dol (two threads taking turns through semaphores). Run from
# anywhere; writes beside this script.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
dkp=${DEVKITPRO:-/opt/devkitpro}
cc=$dkp/devkitPPC/bin/powerpc-eabi-gcc
elf2dol=$dkp/tools/bin/elf2dol
cd "$here"
"$dkp/devkitPPC/bin/powerpc-eabi-as" -mgekko module.s -o module.o
"$dkp/devkitPPC/bin/powerpc-eabi-objcopy" -O binary -j .text module.o module.rel
rm module.o
for p in uart ps sup midrun pe rel; do
	"$cc" -mcpu=750 -meabi -mhard-float -Wa,-mgekko -O2 -ffreestanding \
		-nostdlib -nostartfiles -fno-builtin -T uart.ld -Wl,--gc-sections \
		-o "$p.elf" start.S "$p.c"
	"$elf2dol" "$p.elf" "$p.dol"
	rm "$p.elf"
done
ogc=$dkp/libogc
for p in hello pingpong; do
	"$cc" -DGEKKO -mogc -mcpu=750 -meabi -mhard-float -O2 -I"$ogc/include" \
		-o "$p.elf" "$p.c" -L"$ogc/lib/cube" -logc -lm
	"$elf2dol" "$p.elf" "$p.dol"
	rm "$p.elf"
done
