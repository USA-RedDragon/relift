#!/usr/bin/env python3
"""exampare.py NAME OURS_DIR DOLPHIN_DIR OUT_DIR [FRAMES]

relift copy N is compared with Dolphin dump N: the references are made with ImmediateXFB (dolphin-frames.sh), where
Dolphin dumps each copy to the XFB once, as it is made, so the numbers are the same copy. (Before, Dolphin dumped once
per VI field with copies lost, and this script took the best of dumps 1..2N+2: lesson19's copy 31 then met dump 28,
copy 30, and showed a difference that was only the lost copies.) EXAMPARE_SEARCH=1 still reports the best match over
dumps 1..2N+2, for older references. Per frame: mean absolute difference per channel, the share of pixels off by more
than 8 and by more than 32. Writes a side-by-side PNG (relift | Dolphin | difference x4) per frame into OUT_DIR. Both
frames are 640x480 when Dolphin dumps with AspectRatio = 6 (see dolphin-frames.sh); an older 640x528 dump is compared
against relift's rows stretched linearly. Prints one TSV line per frame: name, frame, dolphin_frame, mean, over8,
over32."""
import os, sys
import numpy as np
from PIL import Image

name, ours, dol, out = sys.argv[1:5]
frames = [int(x) for x in sys.argv[5].split(",")] if len(sys.argv) > 5 else [2, 31, 61]
os.makedirs(out, exist_ok=True)


def labelled(panels, labels):
    """The panels side by side, each under a header naming its source (so a difference image is never read as a
    picture)."""
    from PIL import ImageDraw, ImageFont

    img = np.concatenate(panels, axis=1).astype(np.uint8)
    bar = 40
    out = Image.new("RGB", (img.shape[1], img.shape[0] + bar), (255, 255, 255))
    out.paste(Image.fromarray(img), (0, bar))
    dr = ImageDraw.Draw(out)
    font = ImageFont.load_default(size=28)
    w = panels[0].shape[1]
    for i, t in enumerate(labels):
        dr.text((i * w + 8, 4), t, fill=(0, 0, 0), font=font)
        if i:
            dr.line([(i * w, 0), (i * w, out.height)], fill=(255, 255, 0), width=2)
    return out


def load(p):
    return np.asarray(Image.open(p).convert("RGB")).astype(int)


for n in frames:
    a_p = os.path.join(ours, "gc-frame-%d.png" % n)
    if not os.path.exists(a_p):
        print("%s\t%d\t-\tMISSING-OURS" % (name, n))
        continue
    a = load(a_p)
    best = None
    for k in (range(1, 2 * n + 3) if os.environ.get("EXAMPARE_SEARCH") == "1" else (n,)):
        d_p = os.path.join(dol, "framedump_%d.png" % k)
        if k < 1 or not os.path.exists(d_p):
            continue
        d = load(d_p)
        n0, h = a.shape[0], d.shape[0]  # Dolphin's dump stretches the XFB linearly
        sy = (np.arange(h) + 0.5) * n0 / h - 0.5
        i0 = np.clip(np.floor(sy).astype(int), 0, n0 - 1)
        i1 = np.clip(i0 + 1, 0, n0 - 1)
        wy = (sy - np.floor(sy))[:, None, None]
        rows = np.floor(a[i0] * (1 - wy) + a[i1] * wy + 0.5).astype(a.dtype)
        diff = np.abs(rows - d)
        m = diff.mean()
        if best is None or m < best[0]:
            best = (m, k, rows, d, diff)
    if best is None:
        print("%s\t%d\t-\tMISSING-DOLPHIN" % (name, n))
        continue
    m, k, a2, d, diff = best
    worst = diff.max(axis=2)
    print("%s\t%d\t%d\t%.3f\t%.4f\t%.4f" % (name, n, k, m, (worst > 8).mean(), (worst > 32).mean()))
    panels = [a2, d, np.clip(diff * 4, 0, 255)]
    labels = ["relift copy %d" % n, "Dolphin dump %d" % k, "|relift - Dolphin| x4"]
    sbs = labelled(panels, labels)
    sbs.resize((sbs.width // 2, sbs.height // 2)).save(os.path.join(out, "%s-%d.png" % (name, n)))
