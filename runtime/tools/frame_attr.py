#!/usr/bin/env python3
"""frame_attr.py ATTR_CSV [FIRST_PRESENT [LAST_PRESENT]]: reads RELIFT_NVN_FRAME_ATTR's per-present CSV and its .totals
file (RELIFT_NVN_ATTR_CSV) and prints, per A/B arm, the frame's critical-path split (game / GPU / display / render busy,
ms per present), the four named calls' ms, and the paired difference of adjacent A/B segments (arm 1 minus arm 0) with
its 95% interval for each column. The window is the CSV's present column (FIRST, LAST], default all.
With --top N it also prints the N largest render-busy parts per arm from the .totals file (whole run, cumulative).

Read it before building a cut: a part's ms on the render-busy column is the most removing it can save from the frame
while the render thread is what ends the frame (game and GPU parts small); a part's count says nothing about that."""
import csv
import statistics as st
import sys

COLS = [("frame_ns", "frame"), ("game_ns", "game"), ("gpu_ns", "gpu"), ("display_ns", "display"), ("busy_ns", "render busy"),
        ("cpu_ns", "render cpu"), ("civ_ns", "vkCreateImageView"), ("ads_ns", "vkAllocateDescriptorSets"),
        ("uds_ns", "vkUpdateDescriptorSets"), ("bar_ns", "vkCmdPipelineBarrier"),
        ("idle_ns", "game: no job posted"), ("lock_ns", "game: nvn lock held")]


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    top = 0
    if "--top" in sys.argv:
        top = int(sys.argv[sys.argv.index("--top") + 1])
        args = [a for a in args if a != str(top)]
    path = args[0]
    lo = int(args[1]) if len(args) > 1 else -1
    hi = int(args[2]) if len(args) > 2 else 1 << 62
    rows = []
    for r in csv.DictReader(open(path)):
        try:
            r = {k: float(v) for k, v in r.items()}
        except (TypeError, ValueError):
            continue
        if lo < r["present"] <= hi:
            rows.append(r)
    arms = sorted({int(r["arm"]) for r in rows})
    print(f"{path}: presents ({lo}, {hi}], {len(rows)} rows")
    for a in arms:
        A = [r for r in rows if int(r["arm"]) == a]
        parts = ", ".join(f"{name} {st.mean(r[c] for r in A) / 1e6:.3f}" for c, name in COLS if c in A[0])
        n = {k: st.mean(r[k] for r in A) for k in ("civ_n", "ads_n", "uds_n", "bar_n")}
        print(f"arm {a} n={len(A)} ms/present: {parts}; calls/present: civ {n['civ_n']:.1f} ads {n['ads_n']:.1f} "
              f"uds {n['uds_n']:.1f} barrier {n['bar_n']:.1f}")
    if set(arms) >= {0, 1}:
        seg, cur = [], None
        for r in rows:
            if int(r["arm"]) not in (0, 1):
                continue
            if cur is None or cur[0] != int(r["arm"]):
                cur = [int(r["arm"]), []]
                seg.append(cur)
            cur[1].append(r)
        seg = [s for s in seg if len(s[1]) > 50]
        for c, name in COLS:
            if c not in rows[0]:
                continue
            d = []
            for x, y in zip(seg, seg[1:]):
                m = st.mean(r[c] for r in y[1]) - st.mean(r[c] for r in x[1])
                d.append((m if y[0] == 1 else -m) / 1e6)
            if len(d) > 2:
                m, s = st.mean(d), st.stdev(d) / len(d) ** 0.5
                print(f"  arm1-arm0 {name:26s} {m:+.3f} ms 95% [{m - 1.96 * s:+.3f},{m + 1.96 * s:+.3f}] n={len(d)} pairs")
    if top:
        tot = {}
        for r in csv.DictReader(open(path + ".totals")):
            tot.setdefault(int(r["arm"]), []).append(r)
        for a, rs in sorted(tot.items()):
            pres = max(int(r["presents"]) for r in rs) or 1
            busy = sorted((r for r in rs if r["kind"] == "busy"), key=lambda r: -int(r["ns"]))[:top]
            print(f"arm {a} top {top} render-busy parts (whole run, {pres} presents):")
            for r in busy:
                print(f"   {int(r['ns']) / 1e6 / pres:7.3f} ms  {int(r['n']) / pres:8.1f}/present  {r['part']}")
            for k in ("game", "gpu", "display"):
                for r in sorted((r for r in rs if r["kind"] == k), key=lambda r: -int(r["ns"])):
                    print(f"   [{k}] {int(r['ns']) / 1e6 / pres:7.3f} ms  {int(r['n']) / pres:8.1f}/present  {r['part']}")


if __name__ == "__main__":
    main()
