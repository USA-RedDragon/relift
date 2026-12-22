#!/bin/sh
set -eu
cd "$(dirname "$0")"
if [ "$#" -eq 0 ]; then
    set -- t kern libc jt jt2 jt3 fp irq vb vb2 card card2 card4 card5 bu cardctl cd gpu spu spu1 spu2 spu3 spu4 spurel spurel1 spurel2 spurel3 spurel4 sio sio1 mdec
fi
for n do
g=""
[ "$n" != t ] && g="-G0"
src=$n.c
case $n in spu[0-9]) src=spu.c; g="$g -DCASE=${n#spu}" ;; spurel[0-9]) src=spurel.c; g="$g -DCASE=${n#spurel}" ;; esac
clang --target=mipsel-none-elf -march=mips1 -mno-abicalls -fno-pic $g -O1 -ffreestanding -nostdlib -msoft-float -c $src -o $n.o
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
