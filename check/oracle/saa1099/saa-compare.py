#!/usr/bin/env python3
"""Compare two SAA1099 sample streams (one 'LEFT RIGHT' line per sample).

Each stream is given as KIND:PATH, KIND naming its scale: 'saasound' (raw
amplifier sums, 480 = one channel at amplitude 15 with no envelope), 'mame'
(MAME's stream integers, 30719 = the same), 'relift' (rl_saa1099_generate's
values). Both are put on SAASound's raw scale and compared per sample and
channel. Prints: samples, differing values, max and mean absolute
difference (in SAASound raw units; one channel at full scale is 480), and
the first differing sample.
Usage: saa-compare.py KIND:A KIND:B [RELIFT_SCALE]
"""
import sys

SCALE = {"saasound": 1.0, "mame": 480.0 / (15 * 32767 / 16)}


def load(spec, relift_scale):
    kind, path = spec.split(":", 1)
    k = SCALE.get(kind, relift_scale)
    out = []
    with open(path) as f:
        for ln in f:
            p = ln.split()
            if len(p) == 2:
                out.append((float(p[0]) * k, float(p[1]) * k))
    return out


def main():
    rs = float(sys.argv[3]) if len(sys.argv) > 3 else 1.0
    a = load(sys.argv[1], rs)
    b = load(sys.argv[2], rs)
    n = min(len(a), len(b))
    diff = 0
    mx = 0.0
    tot = 0.0
    first = None
    for i in range(n):
        for c in range(2):
            d = abs(a[i][c] - b[i][c])
            if d > 0.5:
                diff += 1
                if first is None:
                    first = i
            mx = max(mx, d)
            tot += d
    mean = tot / (2 * n) if n else 0.0
    extra = "" if len(a) == len(b) else f" length {len(a)} vs {len(b)}"
    print(f"samples {n} differing {diff} max {mx:.1f} mean {mean:.3f} first {first}{extra}")


if __name__ == "__main__":
    main()
