"""Packs a console's SPU FP probe output (one text line per record) into a
test fixture: every record, in order, as big-endian binary, then
zstd-compressed by hand.

Probe 1 (`tests/probe`, spu_fp_probe.txt -> fp_probe.bin.zst): lines
`tag extra words...`, tags by the probe's T_ numbers below.

Probe 2 (`tests/probe2`, spu_fp_probe2.txt -> fp_probe2.bin.zst, with
--probe2): lines `tag set extra words...`. The set is not stored: every
tag belongs to one set (a marker's extra is its set's first tag, set + 1;
a done record's extra is its set), and the round trip below checks that.

Record: tag (u8), extra (u8: the rounding mode, the scale for probe 1's
cfl, I8 for probe 2's conversions, the set for markers and done
records), word count (u16), then the words (u32).

usage: python3 -I pack.py [--probe2] probe.txt out.bin   (then zstd -19)
The input's sha256 is printed so the fixture names its source."""
import hashlib
import struct
import sys

TAGS = {"frest": 1, "frsqest": 2, "fi-frest": 3, "fi-frsqest": 4, "dfa": 5,
        "dfm": 6, "dfma": 7, "frds": 8, "fesd": 9, "cfl": 10}
TAGS2 = {"dfceq": 1, "dfcmeq": 2, "dfcgt": 3, "dfcmgt": 4, "dftsv": 5,
         "fi-low": 6, "cflts": 7, "cfltu": 8, "csflt": 9, "cuflt": 10,
         "done": 254, "mark": 255}


def set_of(tag, extra):
    """Probe 2: the set a record belongs to: tags 1 to 6 are sets 0 to 5,
    the four conversions set 6; a marker's extra is its set's first tag."""
    if tag == 255:
        tag = extra
    elif tag == 254:
        return extra
    return min(tag, 7) - 1


args = sys.argv[1:]
two = args[0] == "--probe2"
if two:
    args = args[1:]
raw = open(args[0], "rb").read()
out = bytearray()
back = []
n = 0
for line in raw.decode().splitlines():
    p = line.split()
    if two:
        tag, extra, w = TAGS2[p[0]], int(p[2]), [int(x, 16) for x in p[3:]]
        assert set_of(tag, extra) == int(p[1]), line
        back.append(" ".join([p[0], str(set_of(tag, extra)), str(extra)]
                             + ["%08x" % x for x in w]))
    else:
        tag, extra, w = TAGS[p[0]], int(p[1]), [int(x, 16) for x in p[2:]]
    out += struct.pack(">BBH", tag, extra, len(w))
    out += struct.pack(">%dI" % len(w), *w)
    n += 1
if two:
    assert "\n".join(back) + "\n" == raw.decode(), "round trip"
open(args[1], "wb").write(out)
print("records", n, "bytes", len(out), "source sha256", hashlib.sha256(raw).hexdigest())
