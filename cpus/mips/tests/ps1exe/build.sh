#!/bin/sh
set -eu
cd "$(dirname "$0")"
clang --target=mipsel-none-elf -march=mips1 -mno-abicalls -fno-pic -O1 -ffreestanding -nostdlib -msoft-float -c t.c -o t.o
ld.lld -T l.ld t.o -o t.elf
llvm-objcopy -O binary t.elf t.bin
python3 -I - <<'PY'
import struct, subprocess
text = open("t.bin", "rb").read()
text += b"\0" * (-len(text) % 2048)
entry = int(subprocess.check_output(["llvm-readelf", "-h", "t.elf"]).decode().split("Entry point address:")[1].split()[0], 16)
h = b"PS-X EXE" + b"\0" * 8
h += struct.pack("<IIIIIIIII", entry, 0, 0x80010000, len(text), 0, 0, 0, 0, 0x801FFF00)
h += struct.pack("<II", 0, 0)
h = h.ljust(2048, b"\0")
open("t.exe", "wb").write(h + text)
PY
rm -f t.o t.elf t.bin
