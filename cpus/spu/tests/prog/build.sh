#!/bin/sh
# Builds kat.c for the SPU (kat.elf) with PS3DEV's spu-gcc and for the
# host, and records the host build's results as expected.txt.
#
#   PS3DEV=/opt/ps3dev cpus/spu/tests/prog/build.sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
: "${PS3DEV:?set PS3DEV to the PS3 toolchain (e.g. /opt/ps3dev)}"
spu="$PS3DEV/spu/bin/spu-gcc"
out=${OUT:-$here}
"$spu" -O2 -g0 -ffreestanding -nostdlib -fno-builtin -Wall -Wextra \
    -Wl,-Ttext=0 -Wl,--section-start=.out=0x30000 -Wl,-e,_start \
    -o "$out/kat.elf" "$here/start.s" "$here/kat.c" -lgcc
# The linker records the output path in .note.spu_name; drop it so the
# ELF does not depend on where it was built.
"$PS3DEV/spu/bin/spu-objcopy" -R .note.spu_name "$out/kat.elf"
"$PS3DEV/spu/bin/spu-objdump" -d "$out/kat.elf" > "$out/kat.dis"
tmp=$(mktemp -d "${TMPDIR:-$HOME/.cache}/spu-kat.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cc -O2 -Wall -Wextra -Dmain=kat_main -c -o "$tmp/kat.o" "$here/kat.c"
cc -O2 -Wall -Wextra -o "$tmp/host" "$tmp/kat.o" "$here/host-main.c"
"$tmp/host" > "$out/expected.txt"