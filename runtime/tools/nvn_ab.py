#!/usr/bin/env python3
"""nvn_ab.py CSV [--skip N] [--col frame_us] [--boots 4000] [--seed 1]: the in-run A/B (RELIFT_NVN_AB, RELIFT_NVN_AB_CSV).

Reads the per-present CSV and prints, per column, the mean on-minus-off difference with a 95% interval.

Why not a plain bootstrap over blocks: the per-present series drifts (lag-1 autocorrelation of block means near 0.9)
and the game repeats work every 2N presents (a 30-present cycle with a 70 ms spike), so with the old fixed off-then-on
order that spike always landed in the same arm. The interval then described noise that was not there and its centre
was biased. This tool:
  * pairs the blocks by the runtime's pair index (the blk column; consecutive blocks 2k, 2k+1 when absent), so a pair
    holds one block of each arm whatever the order inside it,
  * takes a trimmed mean per block (first present, the flip, dropped; 10% cut from the top),
  * signs each pair's difference as on-minus-off (order inside the pair does not matter),
  * subtracts nothing by guesswork: with the runtime's random pair order drift enters pairs with random sign and
    averages out, and the interval comes from a moving-block bootstrap over the pair differences (the second block of a pair
    was about 1 ms cheaper in one measured indoor scene, the 30-present cycle puts its spike in the first block, so the pair
    differences are wide: that width is real and is kept; --stratify removes it but under-covers),
  * refuses to claim precision for a fixed order: if every pair has the same order the CSV is flagged biased and the
    interval is widened by the worst-case drift term (half the 90th-percentile step between adjacent block means).
Exit status 0 always; the verdict line says whether the interval excludes zero.
"""
import argparse
import csv
import math
import random
import statistics


def trimmed(xs, cut=0.1):
    xs = sorted(xs)
    k = int(len(xs) * cut)
    xs = xs[: len(xs) - k] if k else xs
    return sum(xs) / len(xs)


def blocks(rows, cols, skip):
    """Return [(blk, arm, {col: trimmed mean})] in run order; blocks of fewer than 4 presents are dropped."""
    out = []
    cur = None
    for i, r in enumerate(rows[skip:]):
        a = int(r["arm"])
        b = int(r["blk"]) if "blk" in r else None
        if cur is None or cur["arm"] != a or (b is not None and b != cur["blk"]):
            cur = {"arm": a, "blk": b, "v": []}
            out.append(cur)
            cur["first"] = True
            continue  # the first present of a block is the flip
        cur["v"].append({c: float(r[c]) for c in cols})
    res = []
    for k, b in enumerate(out):
        if len(b["v"]) >= 4:
            res.append((b["blk"] if b["blk"] is not None else k, b["arm"], {c: trimmed([x[c] for x in b["v"]]) for c in cols}))
    return res


def pairs(bl):
    """Group blocks into pairs holding one block of each arm: by blk // 2 when blk is a real index, else consecutive."""
    by = {}
    for k, (blk, arm, m) in enumerate(bl):
        by.setdefault(blk // 2, []).append((k, arm, m))
    return [sorted(v) for v in by.values() if len(v) == 2 and v[0][1] != v[1][1]]


def acf1(x):
    if len(x) < 3:
        return 0.0
    mu = sum(x) / len(x)
    den = sum((v - mu) ** 2 for v in x)
    return sum((x[i] - mu) * (x[i + 1] - mu) for i in range(len(x) - 1)) / den if den else 0.0


def mbb(d, boots, rng):
    """Moving-block bootstrap of the mean of d; block length 1 + round(3 * |rho|) capped at n/3."""
    n = len(d)
    L = max(1, min(n // 3, 1 + round(3 * max(0.0, acf1(d)))))
    means = []
    for _ in range(boots):
        s = 0.0
        got = 0
        while got < n:
            st = rng.randrange(n - L + 1)
            take = min(L, n - got)
            s += sum(d[st : st + take])
            got += take
        means.append(s / n)
    means.sort()
    return means[int(0.025 * boots)], means[int(0.975 * boots) - 1], L


def strat_mbb(d, on_first, boots, rng):
    """Mean of d with the pairs split by which arm came first: the average of the two strata's means (a position-in-pair
    effect, +P when on is first and -P when second, cancels exactly), moving-block bootstrap inside each stratum."""
    sa = [x for x, o in zip(d, on_first) if o]
    sb = [x for x, o in zip(d, on_first) if not o]
    if len(sa) < 3 or len(sb) < 3:
        m = sum(d) / len(d)
        lo, hi, L = mbb(d, boots, rng)
        return m, lo, hi, L
    m = (sum(sa) / len(sa) + sum(sb) / len(sb)) / 2
    ra, rb = acf1(sa), acf1(sb)
    L = max(1, min(len(sa) // 3, len(sb) // 3, 1 + round(3 * max(0.0, ra, rb))))
    means = []
    for _ in range(boots):
        t = 0.0
        for x in (sa, sb):
            n = len(x)
            s_, got = 0.0, 0
            while got < n:
                st = rng.randrange(n - L + 1)
                take = min(L, n - got)
                s_ += sum(x[st : st + take])
                got += take
            t += s_ / n
        means.append(t / 2)
    means.sort()
    return m, means[int(0.025 * boots)], means[int(0.975 * boots) - 1], L


def analyse(path, skip=0, cols=None, boots=4000, seed=1, rows=None, stratify=False):
    rows = rows if rows is not None else load(path)
    allc = [c for c in rows[0].keys() if c not in ("present", "arm", "blk")]
    cols = cols or allc
    bl = blocks(rows, cols, skip)
    ps = pairs(bl)
    res = {"presents": len(rows) - skip, "blocks": len(bl), "pairs": len(ps), "cols": {}}
    on_first = sum(1 for p in ps if p[0][1] == 1)
    res["on_first"] = on_first
    res["fixed_order"] = len(ps) > 2 and on_first in (0, len(ps))
    rng = random.Random(seed)
    for c in cols:
        d = []
        off_m = []
        on_m = []
        for p in ps:
            off = next(m[c] for _, a, m in p if a == 0)
            on = next(m[c] for _, a, m in p if a == 1)
            d.append(on - off)
            off_m.append(off)
            on_m.append(on)
        if len(d) < 4:
            continue
        if stratify:
            mean, lo, hi, L = strat_mbb(d, [p[0][1] == 1 for p in ps], boots, rng)
        else:
            mean = sum(d) / len(d)
            lo, hi, L = mbb(d, boots, rng)
        if res["fixed_order"]:
            seq = [m[c] for _, _, m in bl]
            steps = sorted(abs(seq[i + 1] - seq[i]) for i in range(len(seq) - 1))
            drift = steps[int(0.9 * (len(steps) - 1))] / 2
            lo, hi = min(lo, mean - drift), max(hi, mean + drift)
        res["cols"][c] = {
            "off": sum(off_m) / len(d), "on": sum(on_m) / len(d), "diff": mean, "lo": lo, "hi": hi,
            "block": L, "rho": acf1(d), "excludes_zero": lo > 0 or hi < 0,
        }
    return res


def load(path):
    """The CSV's rows; a row cut short by a run that was still writing (or killed) is dropped."""
    return [r for r in csv.DictReader(open(path)) if None not in r.values() and "" not in r.values()]


def windows(path, size, skip=0):
    """Cut the CSV into windows of about size presents, each starting at the first block of a pair."""
    rows = load(path)[skip:]
    # split on pair boundaries once a window holds at least size presents
    out, cur, last = [], [], None
    for r in rows:
        pair = int(r["blk"]) // 2
        if cur and pair != last and len(cur) >= size:
            out.append(cur)
            cur = []
        cur.append(r)
        last = pair
    if len(cur) >= size * 0.8:
        out.append(cur)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("csv")
    ap.add_argument("--skip", type=int, default=0)
    ap.add_argument("--col", action="append")
    ap.add_argument("--boots", type=int, default=4000)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--stratify", action="store_true", help="average the pairs with on first and on second separately "
                    "(cancels the position-in-pair effect, tighter, but under-covers on 1500-present windows in the "
                    "calibration runs: use it only to look, not to decide)")
    ap.add_argument("--windows", type=int, help="also cut the CSV into windows of this many presents and report, per "
                    "column, how many windows have an interval excluding zero (an A/A CSV should give about 5%%)")
    a = ap.parse_args()
    r = analyse(a.csv, a.skip, a.col, a.boots, a.seed, stratify=a.stratify)
    print(f"{r['presents']} presents, {r['blocks']} blocks, {r['pairs']} pairs, on first in {r['on_first']}")
    if r["fixed_order"]:
        print("WARNING: every pair has the same order (a CSV from before RELIFT_NVN_AB's random order): drift and the "
              "game's periodic work fall in one arm; the interval is widened by a drift step and is not calibrated")
    for c, v in r["cols"].items():
        flag = "DIFFERS" if v["excludes_zero"] else "no difference shown"
        print(f"{c:12s} off {v['off']:10.1f} on {v['on']:10.1f} diff {v['diff']:+9.1f} 95% [{v['lo']:+.1f}, {v['hi']:+.1f}] "
              f"(pair rho {v['rho']:+.2f}, bootstrap block {v['block']}) {flag}")
    if a.windows:
        ws = windows(a.csv, a.windows, a.skip)
        for c in r["cols"]:
            res = [analyse(a.csv, 0, [c], a.boots, a.seed, rows=w, stratify=a.stratify)["cols"].get(c) for w in ws]
            res = [x for x in res if x]
            miss = sum(1 for x in res if x["excludes_zero"])
            print(f"{c:12s} {len(res)} windows of ~{a.windows} presents: {miss} exclude zero; window diffs "
                  + " ".join(f"{x['diff']:+.0f}" for x in res))


if __name__ == "__main__":
    main()
