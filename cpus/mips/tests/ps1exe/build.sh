#!/bin/sh
set -eu
cd "$(dirname "$0")"
for n in t cd gpu; do
g=""
[ "$n" != t ] && g="-G0"
clang --target=mipsel-none-elf -march=mips1 -mno-abicalls -fno-pic $g -O1 -ffreestanding -nostdlib -msoft-float -c $n.c -o $n.o
ld.lld -T l.ld $n.o -o $n.elf
llvm-objcopy -O binary $n.elf $n.bin
python3 -I - "$n" <<'PY'
import struct, subprocess, sys
n = sys.argv[1]
text = open(n + ".bin", "rb").read()
text += b"\0" * (-len(text) % 2048)
entry = int(subprocess.check_output(["llvm-readelf", "-h", n + ".elf"]).decode().split("Entry point address:")[1].split()[0], 16)
h = b"PS-X EXE" + b"\0" * 8
h += struct.pack("<IIIIIIIII", entry, 0, 0x80010000, len(text), 0, 0, 0, 0, 0x801FFF00)
h += struct.pack("<II", 0, 0)
h = h.ljust(2048, b"\0")
open(n + ".exe", "wb").write(h + text)
PY
rm -f $n.o $n.elf $n.bin
done
