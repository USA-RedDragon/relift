#!/bin/sh
# Builds the floating-point probe for the SPU (fp_probe.elf) with PS3DEV's
# spu-gcc. The PPU side that runs it on a console and prints its records
# is the next step; there is no expected output yet: the console gives it.
#
#   PS3DEV=/opt/ps3dev cpus/spu/tests/probe/build.sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
: "${PS3DEV:?set PS3DEV to the PS3 toolchain (e.g. /opt/ps3dev)}"
out=${OUT:-$here}
"$PS3DEV/spu/bin/spu-gcc" -O2 -g0 -ffreestanding -nostdlib -fno-builtin \
    -Wall -Wextra -Wl,-Ttext=0 -Wl,-e,_start \
    -o "$out/fp_probe.elf" "$here/start.s" "$here/fp_probe.c"
# The linker records the output path in .note.spu_name; drop it so the
# ELF does not depend on where it was built.
"$PS3DEV/spu/bin/spu-objcopy" -R .note.spu_name "$out/fp_probe.elf"
