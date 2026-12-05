"""Packs the console's SPU FP probe output (spu_fp_probe.txt, one hex line
per record) into the test fixture cpus/spu/tests/console/fp_probe.bin.zst:
every record, in order, as big-endian binary, zstd-compressed.

Record: tag (u8, the probe's T_ numbers), extra (u8: the rounding mode, or
the scale for cfl), word count (u16), then the words (u32).

usage: python3 -I pack_console.py spu_fp_probe.txt out.bin   (then zstd -19)
The input's sha256 is printed so the fixture names its source."""
import hashlib
import struct
import sys

TAGS = {"frest": 1, "frsqest": 2, "fi-frest": 3, "fi-frsqest": 4, "dfa": 5,
        "dfm": 6, "dfma": 7, "frds": 8, "fesd": 9, "cfl": 10}

raw = open(sys.argv[1], "rb").read()
out = bytearray()
n = 0
for line in raw.decode().splitlines():
    p = line.split()
    w = [int(x, 16) for x in p[2:]]
    out += struct.pack(">BBH", TAGS[p[0]], int(p[1]), len(w))
    out += struct.pack(">%dI" % len(w), *w)
    n += 1
open(sys.argv[2], "wb").write(out)
print("records", n, "bytes", len(out), "source sha256", hashlib.sha256(raw).hexdigest())
