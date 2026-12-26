"""Corner gaps of a box and a triangle on MAME's Vectrex analog model and on relift's beam.

Usage: python3 -I corners.py BIN_DIR [--dump DIR]

The same VIA write stream goes to both steppers. A line is: /BLANK set by PCR (CB2), Y into the
sample-and-hold through the PB mux, X on the DAC, /RAMP on through PB7, /RAMP off after n clocks,
/BLANK asserted again `tail` clocks after /RAMP is released. Stream "early" asserts /BLANK 2 clocks
after /RAMP off (what the lane's PNG demo did); stream "late" keeps /BLANK released until 14 clocks
after /RAMP off, past the 12.75 clock analog delay, as the executive's Draw_VL sequencing does
(it waits out the ramp delay before SR=0 blanks).

A joint's gap is the distance between the end of one lit line and the start of the next, in relift
beam units (MAME's units times 17/550, axes swapped by its ROT270 screen) and as a fraction of the
screen width.
"""

import math
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import compare as C

SCALE = 17.0 / 550.0
WIDTH = 2 * 303826.0

BOX_SQ, BOX_SY = 150000, 110000
BOX = [(BOX_SQ, -BOX_SY), (BOX_SQ, BOX_SY), (-BOX_SQ, BOX_SY), (-BOX_SQ, -BOX_SY)]
TRI = [(0, 60000), (60000, -90000), (0, -50000), (-60000, -90000), (0, 60000)]


def build(tail):
    e = C.Ex()
    e.init()
    state = {"x": 0, "y": 0}

    def wr(reg, val):
        e.w(reg, val, 1)

    def pcr(blank):
        wr(C.PCR, 0xCE if blank else 0xEE)

    def intensity(z):
        wr(C.ORB, 0x84)
        wr(C.ORA, z)
        wr(C.ORB, 0x81)

    def go(x, y, lit):
        dx, dy = x - state["x"], y - state["y"]
        big = max(abs(dx), abs(dy))
        n = max(4, math.ceil(big / (17.0 * 120.0)))
        vx = int(round(dx / (17.0 * n)))
        vy = int(round(dy / (17.0 * n)))
        pcr(not lit)
        wr(C.ORB, 0x80)
        wr(C.ORA, vy & 255)
        wr(C.ORB, 0x81)
        wr(C.ORA, vx & 255)
        wr(C.ORB, 0x01)
        e.wait(n - 1)
        wr(C.ORB, 0x81)
        e.wait(tail - 1)
        pcr(True)
        wr(C.ORB, 0x80)
        wr(C.ORA, 0)
        wr(C.ORB, 0x81)
        e.wait(60)
        state["x"] += 17 * n * vx
        state["y"] += 17 * n * vy

    wr(C.ACR, 0x18)
    pcr(True)
    wr(C.PCR, 0xCC)
    e.wait(60)
    wr(C.PCR, 0xCE)
    e.wait(4)
    intensity(95)
    go(-BOX_SQ, -BOX_SY, False)
    for p in BOX:
        go(p[0], p[1], True)
    intensity(127)
    go(0, 0, False)
    go(0, 0, False)
    for p in TRI:
        go(p[0], p[1], True)
    return e


def lit_lines(segs, key):
    out = []
    for s in segs:
        if not C.is_moving(s):
            continue
        if out and abs(out[-1]["e"] - s["s"]) < 1e-6 and C.merge_ok(out[-1], s):
            out[-1]["x1"], out[-1]["y1"], out[-1]["e"] = s["x1"], s["y1"], s["e"]
        else:
            out.append(dict(s))
    return out


def to_ours(s):
    return dict(
        x0=SCALE * s["y0"], y0=SCALE * s["x0"], x1=SCALE * s["y1"], y1=SCALE * s["x1"], s=s["s"], e=s["e"]
    )


def gaps(lines):
    names = ["box1-2", "box2-3", "box3-4", "box4-close", "box-tri", "tri1-2", "tri2-3", "tri3-4", "tri4-5", "tri5-close"]
    out = []
    for i in range(len(lines) - 1):
        a, b = lines[i], lines[i + 1]
        out.append(math.hypot(a["x1"] - b["x0"], a["y1"] - b["y0"]))
    return out


def closures(lines):
    box = lines[0:4]
    tri = lines[4:9]
    return [
        math.hypot(box[3]["x1"] - box[0]["x0"], box[3]["y1"] - box[0]["y0"]),
        math.hypot(tri[4]["x1"] - tri[0]["x1"], tri[4]["y1"] - tri[0]["y1"]),
    ]


def measure(bindir, tail, dump=None):
    e = build(tail)
    text, _ = C.stream_text(e)
    if dump:
        with open(os.path.join(dump, "stream-%d.txt" % tail), "w") as f:
            f.write(text)
    _, pts = C.parse_mame(C.run(bindir + "/vectrex-beam-step", text))
    mame = [to_ours(s) for s in lit_lines(C.mame_segments(pts), "m")]
    ours = lit_lines(C.ours_segments(C.run(bindir + "/vectrex-ours-step", text)), "o")
    return mame, ours


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    dump = sys.argv[sys.argv.index("--dump") + 1] if "--dump" in sys.argv else None
    labels = [
        "box(sq,-sy)", "box(sq,sy)", "box(-sq,sy)", "box(-sq,-sy) close",
        "tri(0,60000)", "tri(60000,-90000)", "tri(0,-50000)", "tri(-60000,-90000)", "tri(0,60000) close",
    ]
    for name, tail in (("early", 2), ("late", 14)):
        mame, ours = measure(sys.argv[1], tail, dump)
        print("stream %s (/BLANK asserted %d clocks after /RAMP off): lit lines MAME %d, relift %d" % (name, tail, len(mame), len(ours)))
        if len(mame) != 9 or len(ours) != 9:
            print("  unexpected line count")
            continue
        gm, go_ = gaps(mame), gaps(ours)
        cm, co = closures(mame), closures(ours)
        print("  joint | MAME gap (units, frac of width) | relift gap (units, frac of width)")
        order = [(0, "box (sq,-sy)"), (1, "box (sq,sy)"), (2, "box (-sq,sy)"), (4, "tri (0,60000)"), (5, "tri (60000,-90000)"), (6, "tri (0,-50000)"), (7, "tri (-60000,-90000)")]
        for i, lab in order:
            print("  %-22s | %9.0f  %.5f | %9.0f  %.5f" % (lab, gm[i], gm[i] / WIDTH, go_[i], go_[i] / WIDTH))
        print("  %-22s | %9.0f  %.5f | %9.0f  %.5f" % ("box close (-sq,-sy)", cm[0], cm[0] / WIDTH, co[0], co[0] / WIDTH))
        print("  %-22s | %9.0f  %.5f | %9.0f  %.5f" % ("tri close (end vs first)", cm[1], cm[1] / WIDTH, co[1], co[1] / WIDTH))
        lm = [math.hypot(s["x1"] - s["x0"], s["y1"] - s["y0"]) for s in mame]
        lo = [math.hypot(s["x1"] - s["x0"], s["y1"] - s["y0"]) for s in ours]
        print("  lit line lengths MAME:   " + " ".join("%.0f" % v for v in lm))
        print("  lit line lengths relift: " + " ".join("%.0f" % v for v in lo))
    return 0


if __name__ == "__main__":
    sys.exit(main())
