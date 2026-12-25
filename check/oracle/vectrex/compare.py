"""Compare MAME's Vectrex analog model with relift's beam on synthetic VIA write streams.

Usage: python3 -I compare.py BIN_DIR [--json OUT]

Both steppers take the same stream ("w cycle reg value" / "e cycle") and print
what they drew. MAME's `add_point` knots become lit segments, ours are taken as
they are. Axis mapping: MAME's A_Y is the DAC fed straight to an integrator and
its A_X the sample-and-hold, and the driver is ROT270, so MAME x is our y and
MAME y is our x.

The scenes follow the executive's drawing routines (Draw_VL, Moveto_d,
Intensity_a, Reset0Ref, Dot_d, dashed lines through the shift register) as in
the Vectrex Programmer's Manual vol. I (F. Taft, GCE) and the Vectrex
programming notes at http://oldies.malban.de/firstvectrex/vectrex/VECTREX.TXT:
Y to the DAC with the mux selecting the sample-and-hold, mux off, X to the DAC,
T1 holds the scale and starts the ramp, SR=$FF unblanks, SR=0 blanks after T1
ends. ACR=$98, PCR=$CE (/ZERO high, /BLANK low until SR=$FF shifts a 1 out), DDRA=$FF, DDRB=$9F. Instruction costs are 6809 cycles
(STA direct 4, LDA immediate 2, CLR/INC direct 6) with the VIA write on the
last cycle.
"""

import json
import math
import subprocess
import sys

ORB, ORA, DDRB, DDRA, T1CL, T1CH, SR, ACR, PCR = 0, 1, 2, 3, 4, 5, 10, 11, 12

MAME_PIXEL = 65536.0
VIS_W, VIS_H = 400, 300
SCREEN_W_MAME = VIS_H * MAME_PIXEL
SCREEN_H_MAME = VIS_W * MAME_PIXEL


class Ex:
    def __init__(self):
        self.t = 0
        self.ops = []

    def w(self, reg, val, cost=6):
        self.t += cost
        self.ops.append((self.t - 1, reg, val & 255))

    def a(self, val):
        self.w(ORA, val, 6)

    def b(self, val):
        self.w(ORB, val, 6)

    def wait(self, n):
        self.t += n

    def init(self):
        self.t = 20
        self.w(DDRA, 0xFF)
        self.w(DDRB, 0x9F)
        self.w(ACR, 0x98)
        self.w(PCR, 0xCE)
        self.w(SR, 0)
        self.b(0x81)
        self.reset0ref()

    def reset0ref(self):
        self.w(PCR, 0xCC)
        self.wait(40)
        self.w(PCR, 0xCE)
        self.wait(30)

    def intensity(self, z):
        self.a(z)
        self.b(0x04)
        self.b(0x01)

    def offset(self, o):
        self.a(o)
        self.b(0x02)
        self.b(0x01)

    def velocity(self, y, x):
        self.b(0x00)
        self.a(y)
        self.b(0x01)
        self.a(x)

    def draw(self, y, x, scale, pattern=0xFF, lit=True):
        self.velocity(y, x)
        self.w(T1CL, scale)
        if lit:
            self.w(SR, pattern)
        self.w(T1CH, 0)
        left = scale + 2 - 6
        if lit and pattern != 0xFF:
            while left >= 18:
                self.wait(12)
                self.w(SR, pattern)
                left -= 18
        self.wait(max(left, 0))
        self.wait(10)
        self.w(SR, 0)
        self.a(0)
        self.wait(20)

    def move(self, y, x, scale):
        self.draw(y, x, scale, lit=False)

    def dot(self, scale):
        self.velocity(0, 0)
        self.w(T1CL, scale)
        self.w(SR, 0xFF)
        self.w(T1CH, 0)
        self.wait(scale + 8)
        self.w(SR, 0)
        self.wait(20)

    def end(self, extra=200):
        self.wait(extra)
        return self.t


def scene_lines():
    out = {}
    for scale in (24, 60, 120):
        for name, (y, x) in (("h", (0, 40)), ("v", (40, 0)), ("d", (30, 50))):
            e = Ex()
            e.init()
            e.intensity(0x40)
            e.draw(y, x, scale)
            out["line_%s_s%d" % (name, scale)] = e
    e = Ex()
    e.init()
    e.intensity(0x40)
    e.draw(-50, -30, 60)
    e.draw(20, -70, 90)
    out["line_neg"] = e
    return out


def scene_misc():
    out = {}
    e = Ex()
    e.init()
    e.intensity(0x50)
    e.dot(8)
    out["dot"] = e

    e = Ex()
    e.init()
    e.intensity(0x40)
    e.move(40, 60, 50)
    e.draw(30, -50, 40)
    e.reset0ref()
    e.draw(0, 40, 30)
    out["zero_recentre"] = e

    for o in (10, -20):
        e = Ex()
        e.init()
        e.offset(o)
        e.intensity(0x40)
        e.draw(0, 0, 40)
        e.draw(30, 50, 40)
        e.reset0ref()
        e.draw(0, 40, 40)
        out["offset_%+d" % o] = e

    for name, pat in (("f0", 0xF0), ("cc", 0xCC), ("aa", 0xAA), ("fe", 0xFE)):
        e = Ex()
        e.init()
        e.intensity(0x40)
        e.draw(0, 60, 120, pattern=pat)
        out["dash_%s" % name] = e

    e = Ex()
    e.init()
    for z in (0x01, 0x10, 0x20, 0x40, 0x60, 0x7F, 0x80, 0xFF, 0x00):
        e.intensity(z)
        e.draw(0, 30, 20)
        e.move(0, -30, 20)
        e.move(-10, 0, 8)
    out["brightness"] = e

    e = Ex()
    e.init()
    e.intensity(0x50)
    e.move(-40, -40, 40)
    e.draw(0, 50, 60)
    e.draw(50, 0, 60)
    e.draw(0, -50, 60)
    e.draw(-50, 0, 60)
    out["box"] = e

    e = Ex()
    e.init()
    e.intensity(0x50)
    e.move(-60, -60, 20)
    n = 28
    for i in range(n):
        ang = 2.0 * math.pi * (i + 1) * 5.0 / 29.0
        e.draw(int(round(60 * math.sin(ang))), int(round(60 * math.cos(ang))), 24 + (i * 7) % 40)
    out["vector_list"] = e
    return out


def all_scenes():
    d = {}
    d.update(scene_lines())
    d.update(scene_misc())
    return d


def stream_text(e):
    end = e.end()
    lines = ["w %d %d %d" % op for op in e.ops]
    lines.append("e %d" % end)
    return "\n".join(lines) + "\n", end


def run(binary, text):
    return subprocess.run([binary], input=text, capture_output=True, text=True, check=True).stdout


def parse_mame(out):
    pts = []
    head = None
    for ln in out.splitlines():
        f = ln.split()
        if f[0] == "H":
            head = [int(v) for v in f[1:]]
        elif f[0] == "P":
            pts.append((float(f[1]), int(f[2]), int(f[3]), int(f[4])))
    return head, pts


def mame_segments(pts):
    segs = []
    for j in range(1, len(pts)):
        t0, x0, y0, _ = pts[j - 1]
        t1, x1, y1, inten = pts[j]
        if inten <= 0:
            continue
        s = dict(x0=x0, y0=y0, x1=x1, y1=y1, i=inten, s=t0, e=t1)
        if segs and abs(segs[-1]["e"] - t0) < 1e-6 and segs[-1]["i"] == inten and merge_ok(segs[-1], s):
            segs[-1]["x1"], segs[-1]["y1"], segs[-1]["e"] = x1, y1, t1
        else:
            segs.append(s)
    return segs


def merge_ok(a, b):
    ax, ay = a["x1"] - a["x0"], a["y1"] - a["y0"]
    bx, by = b["x1"] - b["x0"], b["y1"] - b["y0"]
    a_still = ax == 0 and ay == 0
    b_still = bx == 0 and by == 0
    if a_still or b_still:
        return a_still and b_still
    return ax * by - ay * bx == 0 and ax * bx + ay * by > 0


def ours_segments(out):
    segs = []
    q = 1
    for ln in out.splitlines():
        f = ln.split()
        if f[0] == "Q":
            q = int(f[1])
        elif f[0] == "S":
            x0, y0, x1, y1, br, s, e = (int(v) for v in f[1:])
            segs.append(dict(x0=x0, y0=y0, x1=x1, y1=y1, b=br, s=s / q, e=e / q))
    return segs


def is_moving(s):
    return s["x0"] != s["x1"] or s["y0"] != s["y1"]


def mame_to_ours(s, fit):
    a, bx, by = fit
    return dict(
        x0=a * s["y0"] + bx,
        y0=a * s["x0"] + by,
        x1=a * s["y1"] + bx,
        y1=a * s["x1"] + by,
    )


def lstsq_fit(pairs):
    sx = sum(p[0] for p in pairs)
    sy = sum(p[1] for p in pairs)
    n = len(pairs)
    mx, my = sx / n, sy / n
    num = sum((p[0] - mx) * (p[1] - my) for p in pairs)
    den = sum((p[0] - mx) ** 2 for p in pairs)
    a = num / den
    return a, my - a * mx


def pair_scene(m_moving, o_moving):
    if len(m_moving) == len(o_moving):
        return list(zip(m_moving, o_moving)), 0
    pairs = []
    used = set()
    for m in m_moving:
        best = None
        for k, o in enumerate(o_moving):
            if k in used:
                continue
            d = abs(o["s"] - m["s"])
            if best is None or d < best[0]:
                best = (d, k)
        if best is not None and best[0] < 400:
            used.add(best[1])
            pairs.append((m, o_moving[best[1]]))
    return pairs, abs(len(m_moving) - len(o_moving))


def dwell_end(r):
    ms = [s for s in r["m"] if not is_moving(s)]
    os_ = [s for s in r["o"] if not is_moving(s)]
    if not ms or not os_:
        return None
    ds = []
    for m in ms:
        best = min(os_, key=lambda o: abs(o["e"] - m["e"]))
        if abs(best["e"] - m["e"]) < 30:
            ds.append(best["e"] - m["e"])
    return (sum(ds) / len(ds), min(ds), max(ds)) if ds else None


def analyse(bindir):
    mame = bindir + "/vectrex-beam-step"
    ours = bindir + "/vectrex-ours-step"
    res = {}
    for name, e in all_scenes().items():
        text, end = stream_text(e)
        head, pts = parse_mame(run(mame, text))
        ms = mame_segments(pts)
        os_ = ours_segments(run(ours, text))
        res[name] = dict(head=head, m=ms, o=os_, end=end)
    return res


def global_fit(res):
    xs, ys = [], []
    for r in res.values():
        mm = [s for s in r["m"] if is_moving(s)]
        oo = [s for s in r["o"] if is_moving(s)]
        pairs, _ = pair_scene(mm, oo)
        for m, o in pairs:
            for (mx, my, ox, oy) in ((m["y0"], m["x0"], o["x0"], o["y0"]), (m["y1"], m["x1"], o["x1"], o["y1"])):
                xs.append((mx, ox))
                ys.append((my, oy))
    num = den = 0.0
    for grp in (xs, ys):
        mx = sum(p[0] for p in grp) / len(grp)
        my = sum(p[1] for p in grp) / len(grp)
        num += sum((p[0] - mx) * (p[1] - my) for p in grp)
        den += sum((p[0] - mx) ** 2 for p in grp)
    a_joint = num / den
    ax, bx = lstsq_fit(xs)
    ay, by = lstsq_fit(ys)
    return dict(a=a_joint, ax=ax, bx=bx, ay=ay, by=by, n=len(xs))


def report(res, fit):
    a = fit["a"]
    full = (a, fit["bx"], fit["by"])
    rows = []
    br = {}
    for name, r in res.items():
        mm = [s for s in r["m"] if is_moving(s)]
        oo = [s for s in r["o"] if is_moving(s)]
        pairs, miss = pair_scene(mm, oo)
        errs = []
        ds, de = [], []
        for m, o in pairs:
            c = mame_to_ours(m, full)
            for (cx, cy, ox, oy) in ((c["x0"], c["y0"], o["x0"], o["y0"]), (c["x1"], c["y1"], o["x1"], o["y1"])):
                errs.append(math.hypot(cx - ox, cy - oy))
            ds.append(o["s"] - m["s"])
            de.append(o["e"] - m["e"])
            br.setdefault(m["i"], set()).add(o["b"])
        width = SCREEN_W_MAME * a
        rows.append(
            dict(
                scene=name,
                lit_m=len(mm),
                lit_o=len(oo),
                unpaired=miss,
                max_err=max(errs) / width if errs else None,
                mean_err=sum(errs) / len(errs) / width if errs else None,
                max_err_units=max(errs) if errs else None,
                ds_mean=sum(ds) / len(ds) if ds else None,
                ds_range=(min(ds), max(ds)) if ds else None,
                de_mean=sum(de) / len(de) if de else None,
                de_range=(min(de), max(de)) if de else None,
                dwell_m=sum(s["e"] - s["s"] for s in r["m"] if not is_moving(s)),
                dwell_o=sum(s["e"] - s["s"] for s in r["o"] if not is_moving(s)),
                dwell_end=dwell_end(r),
                dash_m=len(mm),
            )
        )
    lit_only_o = {}
    lit_only_m = {}
    for name, r in res.items():
        for s in r["m"]:
            lit_only_m.setdefault(s["i"], 0)
            lit_only_m[s["i"]] += 1
        for s in r["o"]:
            lit_only_o.setdefault(s["b"], 0)
            lit_only_o[s["b"]] += 1
    return rows, br, lit_only_m, lit_only_o


def fmt(v, spec):
    return "-" if v is None else format(v, spec)


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    res = analyse(sys.argv[1])
    fit = global_fit(res)
    rows, br, lm, lo = report(res, fit)
    print("fit over %d endpoint pairs: ours = a * mame + b" % fit["n"])
    print("  scale a (joint)      = %.8f  (1/%.4f)   expected 17/550 = %.8f" % (fit["a"], 1 / fit["a"], 17 / 550))
    print("  scale a (x axis)     = %.8f  offset = %.2f" % (fit["ax"], fit["bx"]))
    print("  scale a (y axis)     = %.8f  offset = %.2f" % (fit["ay"], fit["by"]))
    print(
        "  MAME 1 unit = %.5f of our units; MAME px (65536) = %.3f ours; screen %dx%d px = %.0f x %.0f ours (portrait w x h)"
        % (fit["a"], fit["a"] * MAME_PIXEL, VIS_H, VIS_W, fit["a"] * SCREEN_W_MAME, fit["a"] * SCREEN_H_MAME)
    )
    print()
    print("scene | lit m/o | unpaired | endpoint err max / mean (frac of screen width) | start dt mean [min,max] | end dt mean [min,max] (cycles, ours-MAME) | stationary lit total m/o | stationary end dt")
    for r in rows:
        print(
            "%s | %d/%d | %d | %s / %s | %s [%s,%s] | %s [%s,%s] | %.1f/%.1f | %s"
            % (
                r["scene"],
                r["lit_m"],
                r["lit_o"],
                r["unpaired"],
                fmt(r["max_err"], ".5f"),
                fmt(r["mean_err"], ".5f"),
                fmt(r["ds_mean"], ".2f"),
                fmt(r["ds_range"][0] if r["ds_range"] else None, ".2f"),
                fmt(r["ds_range"][1] if r["ds_range"] else None, ".2f"),
                fmt(r["de_mean"], ".2f"),
                fmt(r["de_range"][0] if r["de_range"] else None, ".2f"),
                fmt(r["de_range"][1] if r["de_range"] else None, ".2f"),
                r["dwell_m"],
                r["dwell_o"],
                "-" if r["dwell_end"] is None else "%.2f [%.2f,%.2f]" % r["dwell_end"],
            )
        )
    allm = [r["max_err"] for r in rows if r["max_err"] is not None]
    print()
    print("worst endpoint error over all scenes: %.5f of screen width" % max(allm))
    print("brightness map (MAME intensity -> ours brightness):")
    for k in sorted(br):
        print("  %d -> %s" % (k, ",".join(str(v) for v in sorted(br[k]))))
    print("lit segment intensity histogram MAME:", dict(sorted(lm.items())))
    print("lit segment brightness histogram ours:", dict(sorted(lo.items())))
    if "--json" in sys.argv:
        path = sys.argv[sys.argv.index("--json") + 1]
        with open(path, "w") as f:
            json.dump(dict(fit=fit, rows=rows), f, indent=1, default=list)
    return 0


if __name__ == "__main__":
    sys.exit(main())
