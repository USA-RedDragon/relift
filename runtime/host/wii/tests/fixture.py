"""Use the end-to-end ROM verbatim or add animated Mode 4 stripes."""

import pathlib as p
import re
import sys

s = (
    (p.Path(__file__).resolve().parents[4] / "relift/tests/e2e_sms.rs")
    .read_text()
    .split("const CODE:")[1]
    .split("fn rom()")[0]
)
blocks = [
    (int(a, 16), bytes(int(x, 16) for x in re.findall("0x..", b)))
    for a, b in re.findall(r"(0x....),\s*&\[(.*?)\]", s, re.S)
]
assert [a for a, b in blocks] == [0, 56]
rom = bytearray(32768)
rom[0x7FF0:0x7FF8] = b"TMR SEGA"
rom[-1] = 0x4C
name = sys.argv[1]
if name == "color":
    # Add Mode 4 tile stripes + animate palette entry 1 from interrupt counter.
    def out(a, v):
        return bytes([0x3E, v, 0xD3, a])

    def cmd(lo, hi):
        return out(0xBF, lo) + out(0xBF, hi)

    init = (
        cmd(4, 128)
        + cmd(14, 130)
        + cmd(0, 64)
        + b"".join(out(0xBE, x) for x in [0xF0, 0xCC, 0, 0, 0x0F, 0xCC, 0, 0] * 4)
        + cmd(0, 192)
        + b"".join(out(0xBE, x) for x in [0, 3, 12, 48])
    )
    blocks = [
        (0, bytes([0xC3, 0, 1])),
        (256, blocks[0][1][:6] + init + blocks[0][1][6:]),
        (
            56,
            blocks[1][1][:10]
            + cmd(1, 192)
            + bytes([0x3A, 0, 0xC0, 0xD3, 0xBE])
            + blocks[1][1][10:],
        ),
    ]
for a, b in blocks:
    rom[a : a + len(b)] = b
p.Path(name + ".sms").write_bytes(rom)
with open(name + ".tsv", "w") as f:
    print("cpu\tpc\tregion\toffset\tfirst_frame\tcount\tbytes", file=f)
    for a, b in blocks:
        end = a + len(b)
        while a < end:
            print(f"z80\t{a:06x}\trom\t{a:x}\t0\t1\t{rom[a : a + 4].hex()}", file=f)
            a += {
                0xED: 2,
                0x31: 3,
                0x3E: 2,
                0xD3: 2,
                0x18: 2,
                0xDB: 2,
                0x3A: 3,
                0x32: 3,
                0xC3: 3,
            }.get(rom[a], 1)
        assert a == end
