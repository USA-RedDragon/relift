import array
import gzip
import math
import random
import struct
import sys
from pathlib import Path

with gzip.open(sys.argv[1], 'rb') as f:
    values = array.array('I')
    values.frombytes(f.read())
assert len(values) == 30 * (1 << 22)

def encode(x):
    return struct.unpack('<I', struct.pack('<f', x))[0]

def value(raw):
    x = raw & 0x7fffffff
    if x >= 0x7f800000:
        return 0xffc00000 if x == 0x7f800000 else raw
    f = struct.unpack('<f', struct.pack('<I', x))[0]
    phase = f - math.floor(f * 2) * 0.5
    i = encode(phase) - 0x37800000
    out = 0x3f800000
    if i >= 0:
        start = i & ~((1 << 22) - 1)
        out = sum(values[start:i + 1]) & 0xffffffff
    return out ^ ((math.floor(f * 2) & 1) << 31) if out else 0

cases = [0, 0x80000000, 1, 0x80000001, 0x007fffff, 0x807fffff, 0x00800000,
         0x377fffff, 0x37800000, 0x37800001, 0x3bffffff, 0x3c000000,
         0x3dffffff, 0x3e000000, 0x3e000001, 0x3e7ffffe, 0x3e7fffff,
         0x3e800000, 0x3e800001, 0x3e800002, 0x3e800003, 0xbe800000,
         0x3effffff, 0x3f000000, 0x3f000001, 0x3f400000, 0xbf400000,
         0x3f7fffff, 0x3f800000, 0x3fa00000, 0xbfa00000, 0x43802000,
         0x43804000, 0x4a7fffff, 0x4a800000, 0x4a800001, 0x4affffff,
         0x4b000000, 0x7f7fffff, 0xff7fffff, 0x7f800000, 0xff800000,
         0x7f800001, 0xff800123, 0x7fc00000, 0xffc3579b,
         0x7fffffff, 0xffffffff]
rng = random.Random(0x7075)
cases.extend(rng.randrange(0x37800000, 0x3f000000) for _ in range(16))
assert len(cases) == 64
text = ''.join(f'    {{0x{x:08x}u, 0x{value(x):08x}u}},\n' for x in cases)
Path(sys.argv[2]).write_text(text)
