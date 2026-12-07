#!/usr/bin/env python3
"""compare.py RELIFT_DIR DOLPHIN_DIR CASES.txt OUT_PREFIX

RELIFT_DIR holds gc-frame-N.png (640x480), DOLPHIN_DIR framedump_N.png (640x480 with AspectRatio = 6, see
dolphin-frames.sh; an older 640x528 dump is compared against relift's rows resampled the way Dolphin scales them). CASES.txt has the sweep's
"CASE page cell name" lines (any text around them). Each frame's page number is read from its marker row (bits in
cells 0..7, white = 1). Per cell (32x32, 2 px border skipped): mean abs difference and max difference over RGB.
Writes OUT_PREFIX.tsv (page, cell, name, mean, max, status) and OUT_PREFIX-pageN.png (ours | Dolphin | diff x8)
for pages with a failing cell. A cell passes when its max difference is at most TOL (default 1).
"""
import glob, os, re, sys
import numpy as np
from PIL import Image

CW, COLS, ROWS = 32, 20, 14
TOL = int(os.environ.get("SWEEP_TOL", "1"))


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


def page_of(a):
    bits = 0
    for i in range(8):
        px = a[CW * 0 + CW // 2, i * CW + CW // 2]
        if px.mean() > 128:
            bits |= 1 << i
    # cell 8 must be white and cell 9 black, or this is not a sweep frame
    ok = a[CW // 2, 8 * CW + CW // 2].mean() > 200 and a[CW // 2, 9 * CW + CW // 2].mean() < 50
    return bits if ok else None


def stretch(a, h=528):
    """Rows of a (480 lines) resampled to h lines by linear interpolation, as Dolphin's dump does (its frame dump
    stretches the 480-line XFB to 528 with a bilinear filter, so rows between source rows are blends)."""
    n = a.shape[0]
    if os.environ.get("SWEEP_RESAMPLE") == "nearest":  # the older, blind-to-blending mapping
        return a[[min(n - 1, (2 * y + 1) * n // (2 * h)) for y in range(h)]]
    s = (np.arange(h) + 0.5) * n / h - 0.5
    i0 = np.clip(np.floor(s).astype(int), 0, n - 1)
    i1 = np.clip(i0 + 1, 0, n - 1)
    w = (s - np.floor(s))[:, None, None]
    return np.floor(a[i0] * (1 - w) + a[i1] * w + 0.5).astype(np.int16)


def load(dirname, pat):
    pages = {}
    files = sorted(glob.glob(os.path.join(dirname, pat)), key=lambda p: int(re.findall(r"(\d+)\.png$", p)[0]))
    for f in files:
        try:
            a = np.asarray(Image.open(f).convert("RGB")).astype(np.int16)
        except Exception:
            continue
        raw = a
        if a.shape[0] == 528:  # Dolphin stretches 480 lines to 528: read the page marker off nearest rows
            rows = {}
            for y in range(528):
                rows.setdefault(min(479, (2 * y + 1) * 480 // (2 * 528)), y)
            a = a[[rows[r] for r in range(480)]]
        if a.shape[0] < 480:
            continue
        p = page_of(a)
        if p is not None:
            pages[p] = raw  # the last frame of a page (frames repeat while a page is held)
    return pages


def main():
    ours_dir, dol_dir, cases_file, out = sys.argv[1:5]
    names = {}
    for line in open(cases_file, errors="replace"):
        m = re.search(r"CASE (\d+) (\d+) (\S+)", line)
        if m:
            names[(int(m.group(1)), int(m.group(2)))] = m.group(3)
    ours = load(ours_dir, "gc-frame-*.png")
    dol = load(dol_dir, "framedump_*.png")
    rows = []
    bad_pages = set()
    for p in sorted(set(k[0] for k in names)):
        if p not in ours or p not in dol:
            for (pp, c), n in sorted(names.items()):
                if pp == p:
                    rows.append((p, c, n, -1, -1, "MISSING-" + ("OURS" if p not in ours else "DOLPHIN")))
            continue
        a, d = ours[p], dol[p]
        if a.shape[0] == 480 and d.shape[0] == 528:
            a = ours[p] = stretch(a)
        h = min(a.shape[0], d.shape[0])
        k = d.shape[0] / 480.0
        for (pp, c), n in sorted(names.items()):
            if pp != p:
                continue
            cx, cy = c % COLS, 1 + c // COLS
            ys, xs = slice(int(round(cy * CW * k)) + 3, int(round((cy + 1) * CW * k)) - 3), slice(cx * CW + 2, cx * CW + CW - 2)
            diff = np.abs(a[ys, xs] - d[ys, xs])
            mean, mx = float(diff.mean()), int(diff.max())
            st = "pass" if mx <= TOL else "FAIL"
            if st == "FAIL":
                bad_pages.add(p)
            rows.append((p, c, n, mean, mx, st))
    with open(out + ".tsv", "w") as f:
        for r in rows:
            f.write("%d\t%d\t%s\t%.3f\t%d\t%s\n" % r)
    for p in sorted(bad_pages):
        a, d = ours[p], dol[p]
        h = min(a.shape[0], d.shape[0])
        diff = np.clip(np.abs(a[:h] - d[:h]) * 8, 0, 255)
        labelled([a[:h], d[:h], diff], ["relift", "Dolphin", "|relift - Dolphin| x8"]).save(
            "%s-page%d.png" % (out, p))
    tot = len(rows)
    ok = sum(1 for r in rows if r[5] == "pass")
    print("cells %d pass %d fail %d missing %d" % (tot, ok, sum(1 for r in rows if r[5] == "FAIL"),
                                                   sum(1 for r in rows if r[5].startswith("MISSING"))))
    cats = {}
    for r in rows:
        k = re.match(r"([a-z0-9]+-[a-z]+|[a-z0-9]+)", r[2]).group(1)
        c = cats.setdefault(k, [0, 0])
        c[0] += r[5] == "pass"
        c[1] += 1
    for k, (a, b) in sorted(cats.items()):
        print("  %-18s %d/%d" % (k, a, b))


main()
