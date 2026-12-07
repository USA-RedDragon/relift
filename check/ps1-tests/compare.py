#!/usr/bin/env python3 -I
"""compare.py RELEASE_DIR OUT_DIR: per test, relift's TTY text (out/<name>.err) against the console
capture psx.log, and its VRAM dump (out/<name>.vram) against vram.png. Prints one table row per
program: PASS, FAIL (first differing line / pixel count) or NOCAP (no capture shipped)."""
import sys, os, glob, re
import numpy as np
from PIL import Image
rel, out = sys.argv[1:3]
def text(p):
    s = open(p, errors="replace").read().replace("\r", "")
    ls = [l.rstrip() for l in s.split("\n")]
    ls = [l for l in ls if not l.startswith("exit ") and not l.startswith("ResetGraph") and l.strip() and not l.startswith("[relift")]
    return ls
rows = []
for d in sorted(glob.glob(rel + "/**/*.exe", recursive=True)):
    if "/tools/" in d: continue
    r = os.path.relpath(d, rel)[:-4]
    name = r.replace("/", "_"); dirn = os.path.dirname(d)
    err = f"{out}/{name}.err"
    if not os.path.exists(err): rows.append((r, "NORUN", "")); continue
    stop = [l for l in open(err, errors="replace") if "[relift error stop]" in l]
    stop = re.sub(r"; report written.*", "", stop[0].split("[relift error stop]")[1].strip()) if stop else ""
    res = []
    log = f"{dirn}/psx.log"
    if os.path.exists(log):
        a, b = text(log), text(err)
        a = [l for l in a if not l.startswith("%")]
        if a == b[:len(a)] and not stop: res.append("text ok")
        else:
            n = next((i for i, (x, y) in enumerate(zip(a, b)) if x != y), min(len(a), len(b)))
            res.append(f"text differs at line {n+1}: want {a[n] if n < len(a) else '<end>'!r} got {b[n] if n < len(b) else '<end>'!r}")
    for png in sorted(glob.glob(dirn + "/vram*.png")):
        v = f"{out}/{name}.vram"
        if not os.path.exists(v) or os.path.getsize(v) != 1024*1024: res.append(f"{os.path.basename(png)}: no vram"); continue
        w = np.fromfile(v, "<u2").reshape(512, 1024)
        im = np.array(Image.open(png).convert("RGB")).astype(int)
        rgb = np.stack([(w & 31) << 3, ((w >> 5) & 31) << 3, ((w >> 10) & 31) << 3], -1).astype(int)
        diff = int((np.abs(rgb - im).max(-1) > 7).sum())
        res.append(f"{os.path.basename(png)}: {diff} px differ" if diff else f"{os.path.basename(png)} ok")
    if not res: res.append("NOCAP (ran)" if not stop else "NOCAP")
    ok = all(x.endswith("ok") for x in res) and not stop
    rows.append((r, "PASS" if ok else ("NOCAP" if res == ["NOCAP (ran)"] or res == ["NOCAP"] else "FAIL"), "; ".join(res) + (f" | stop: {stop}" if stop else "")))
for r in rows: print(f"{r[0]:45s} {r[1]:6s} {r[2][:230]}")
print({k: sum(1 for r in rows if r[1] == k) for k in ("PASS", "FAIL", "NOCAP", "NORUN")})
