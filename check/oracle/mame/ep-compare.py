#!/usr/bin/env python3
"""Compare two ep-step outputs (MAME's ep-step and relift-step, or the
ep128emu step): the D/A levels sampled on the 250 kHz sound grid (every 16
T-states), the D/A edge times, the IRQ edge times, the IN results and the
scanline pixels. Prints one summary line per stream as key=value pairs.

usage: ep-compare.py A.txt B.txt [--from T] [--to T] [--skip-irq] [--json]
"""
import argparse
import json
import sys


def load(path):
    d = {"dac": [], "irq": [], "in": [], "line": {}, "pal": {}}
    with open(path) as f:
        for ln in f:
            p = ln.split()
            if not p:
                continue
            if p[0] == "dac":
                d["dac"].append((int(p[1]), int(p[2]), int(p[3])))
                if len(d["dac"]) > 1 and d["dac"][-2][0] == d["dac"][-1][0]:
                    d["dac"][-2:] = d["dac"][-1:]
            elif p[0] == "irq":
                d["irq"].append((int(p[1]), int(p[2])))
            elif p[0] == "in":
                d["in"].append((int(p[1]), p[2], p[3]))
            elif p[0] == "line":
                d["line"][int(p[1])] = (None if p[2] == "-" else int(p[2]), p[3])
            elif p[0] == "pal":
                d["pal"][p[1]] = p[2]
    return d


def level_at(dac, ticks):
    out = []
    i, l, r = 0, 0, 0
    for t in ticks:
        while i < len(dac) and dac[i][0] <= t:
            _, l, r = dac[i]
            i += 1
        out.append((l, r))
    return out


def edges(dac):
    e, l, r = [], 0, 0
    for t, nl, nr in dac:
        if (nl, nr) != (l, r):
            e.append(t)
        l, r = nl, nr
    return e


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("a")
    ap.add_argument("b")
    ap.add_argument("--from", dest="t0", type=int, default=0)
    ap.add_argument("--to", dest="t1", type=int, default=None)
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args()
    a, b = load(args.a), load(args.b)
    res = {}
    end = args.t1
    if end is None:
        end = max([x[0] for x in a["dac"] + b["dac"]] + [x[0] for x in a["irq"] + b["irq"]] + [0])
    ticks = list(range((args.t0 + 15) // 16 * 16, end + 1, 16))
    la, lb = level_at(a["dac"], ticks), level_at(b["dac"], ticks)
    diffs = [max(abs(x[0] - y[0]), abs(x[1] - y[1])) for x, y in zip(la, lb)]
    nd = sum(1 for x in diffs if x)
    res["samples"] = len(ticks)
    res["samples_differing"] = nd
    res["sample_max_abs"] = max(diffs) if diffs else 0
    res["sample_mean_abs"] = round(sum(diffs) / len(diffs), 4) if diffs else 0
    ea = [t for t in edges(a["dac"]) if args.t0 <= t <= end]
    eb = [t for t in edges(b["dac"]) if args.t0 <= t <= end]
    res["dac_edges"] = f"{len(ea)}/{len(eb)}"
    dt = [y - x for x, y in zip(ea, eb)]
    res["dac_edge_dt_max"] = max((abs(x) for x in dt), default=0)
    res["dac_edge_dt_set"] = sorted(set(dt))[:6]
    ia = [x for x in a["irq"] if args.t0 <= x[0] <= end]
    ib = [x for x in b["irq"] if args.t0 <= x[0] <= end]
    res["irq_edges"] = f"{len(ia)}/{len(ib)}"
    idt = [y[0] - x[0] for x, y in zip(ia, ib)]
    res["irq_level_mismatch"] = sum(1 for x, y in zip(ia, ib) if x[1] != y[1])
    res["irq_dt_max"] = max((abs(x) for x in idt), default=0)
    res["irq_dt_set"] = sorted(set(idt))[:6]
    ina, inb = a["in"], b["in"]
    res["in"] = f"{sum(1 for x, y in zip(ina, inb) if x == y)}/{len(ina)} equal"
    bad_in = [(x, y) for x, y in zip(ina, inb) if x != y][:4]
    if bad_in:
        res["in_first_diffs"] = bad_in
    if a["line"] or b["line"]:
        pal_a, pal_b = a["pal"], b["pal"]
        res["palette_differing"] = sum(1 for k in pal_a if pal_a[k] != pal_b.get(k))
        n_px = bad_px = bad_lines = 0
        rows = 0
        for n in sorted(set(a["line"]) & set(b["line"])):
            ra, pa = a["line"][n]
            rb, pb = b["line"][n]
            if ra is not None and rb is not None and ra != rb:
                rows += 1
            bad = 0
            for i in range(0, min(len(pa), len(pb)), 2):
                x, y = pa[i:i + 2], pb[i:i + 2]
                if x == "..":
                    continue
                n_px += 1
                if x != y:
                    bad += 1
            bad_px += bad
            bad_lines += 1 if bad else 0
        res["lines"] = f"{len(a['line'])}/{len(b['line'])}"
        res["row_mismatch"] = rows
        res["pixels"] = n_px
        res["pixels_differing"] = bad_px
        res["lines_differing"] = bad_lines
    if args.json:
        print(json.dumps(res))
    else:
        print(" ".join(f"{k}={v}" for k, v in res.items()))


if __name__ == "__main__":
    sys.exit(main())
