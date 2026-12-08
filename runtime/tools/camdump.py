#!/usr/bin/env python3
"""camdump.py: reads the camera search's checks (RELIFT_NVN_MOTION_DUMP=<dir>, nvn_motion.c) and explains each score.

  camdump.py <dir> [--from N] [--to N] [--tol T]

For each check: the frames, the best candidate, the runtime's score and the still camera's, whether guest memory at the
candidate's bank still held the snapshot when the scene's draws ended and two frames later (a torn or stale read
otherwise), how far the camera moved (mean reprojection shift in samples), and the score again under other rules:
  bilin   the runtime's rule (bilinear depth of the frame before within the tolerance)
  tolN    bilinear with tolerance N times the runtime's
  rel     bilinear within a relative tolerance (1e-3 of the depth)
  brkt    within the 2x2 neighbourhood's depth range (plus the tolerance): a surface between samples
  shift   the frame pair's own depth with the matrices of the pair one frame later (a camera one frame off)
"""
import struct, sys, os, glob
import numpy as np

W, H = 64, 36


def load(path):
    b = open(path, 'rb').read()
    hdr = struct.unpack_from('<8I', b, 0)
    best, still = struct.unpack_from('<2d', b, 32)
    o = 48
    recs = []
    for _ in range(2):
        meta = struct.unpack_from('<8I', b, o); o += 32
        m = np.frombuffer(b, '<f4', 16, o).astype(np.float64); o += 64
        d = np.frombuffer(b, '<f4', W * H, o).astype(np.float64).reshape(H, W); o += W * H * 4
        recs.append(dict(x=meta[0], y=meta[1], w=meta[2], h=meta[3], inv=meta[4], held_end=meta[5], held_now=meta[6],
                         m=m, d=d))
    return dict(a=hdr[2], b=hdr[3], bank=hdr[4], off=hdr[5], flags=hdr[6], found=hdr[7], best=best, still=still,
                cur=recs[0], prev=recs[1])


def rowmajor(m, flags):
    m = m.reshape(4, 4)
    return m.T if flags & 4 else m


def reproj(cur, prev, flags):
    c, p = rowmajor(cur, flags), rowmajor(prev, flags)
    try:
        return p @ np.linalg.inv(c)
    except np.linalg.LinAlgError:
        return None


def score(rep, flags, dc, dp, rule='bilin', tol=2e-5):
    y_up, m1 = flags & 1, flags & 2
    gy, gx = np.mgrid[0:H, 0:W]
    u, v = (gx + 0.5) / W, (gy + 0.5) / H
    ok = (dc > 0) & (dc < 1)
    p = np.stack([2 * u - 1, (1 - 2 * v) if y_up else (2 * v - 1), (2 * dc - 1) if m1 else dc, np.ones_like(u)], -1)
    q = p @ rep.T
    w = q[..., 3]
    ok &= w > 1e-9
    nx, ny, nz = q[..., 0] / w, q[..., 1] / w, q[..., 2] / w
    pu, pv = (nx + 1) / 2, ((1 - ny) / 2) if y_up else ((ny + 1) / 2)
    ok &= (pu >= 0) & (pv >= 0) & (pu < 1) & (pv < 1)
    want = (nz + 1) / 2 if m1 else nz
    fx = np.clip(pu * W - 0.5, 0, W - 1); fy = np.clip(pv * H - 0.5, 0, H - 1)
    x0 = np.floor(fx).astype(int); y0 = np.floor(fy).astype(int)
    x1 = np.minimum(x0 + 1, W - 1); y1 = np.minimum(y0 + 1, H - 1)
    ax, ay = fx - x0, fy - y0
    d00, d01, d10, d11 = dp[y0, x0], dp[y0, x1], dp[y1, x0], dp[y1, x1]
    bil = (d00 * (1 - ax) + d01 * ax) * (1 - ay) + (d10 * (1 - ax) + d11 * ax) * ay
    if rule == 'bilin':
        good = np.abs(want - bil) <= tol
    elif rule == 'rel':
        good = np.abs(want - bil) <= np.maximum(tol, 1e-3 * np.abs(want))
    elif rule == 'brkt':
        lo = np.minimum(np.minimum(d00, d01), np.minimum(d10, d11)); hi = np.maximum(np.maximum(d00, d01), np.maximum(d10, d11))
        good = (want >= lo - tol) & (want <= hi + tol)
    n = ok.sum()
    if n < W * H // 4:
        return -1, 0
    shift = np.hypot((pu - u) * W, (pv - v) * H)[ok].mean()
    return float(good[ok].sum()) / n, float(shift)


def main():
    a = sys.argv[1:]
    d = a[0]
    lo = int(a[a.index('--from') + 1]) if '--from' in a else 0
    hi = int(a[a.index('--to') + 1]) if '--to' in a else 1 << 40
    tol = float(a[a.index('--tol') + 1]) if '--tol' in a else 2e-5
    cs = [load(p) for p in sorted(glob.glob(os.path.join(d, 'check-*.bin')))]
    cs = [c for c in cs if lo <= c['a'] <= hi]
    byframe = {c['a']: c for c in cs}
    print('frame  cand        held(end,now)  shift  run   still | bilin  tol5   tol25  rel    brkt   shift+1')
    for c in cs:
        f = c['flags']
        rep = reproj(c['cur']['m'], c['prev']['m'], f)
        if rep is None:
            continue
        r = {}
        r['bilin'], sh = score(rep, f, c['cur']['d'], c['prev']['d'], 'bilin', tol)
        r['tol5'], _ = score(rep, f, c['cur']['d'], c['prev']['d'], 'bilin', tol * 5)
        r['tol25'], _ = score(rep, f, c['cur']['d'], c['prev']['d'], 'bilin', tol * 25)
        r['rel'], _ = score(rep, f, c['cur']['d'], c['prev']['d'], 'rel', tol)
        r['brkt'], _ = score(rep, f, c['cur']['d'], c['prev']['d'], 'brkt', tol)
        n = byframe.get(c['a'] + 1)
        s1 = -1
        if n is not None and n['bank'] == c['bank'] and n['off'] == c['off']:
            rep1 = reproj(n['cur']['m'], n['prev']['m'], f)
            if rep1 is not None:
                s1, _ = score(rep1, f, c['cur']['d'], c['prev']['d'], 'bilin', tol)
        held = f"{c['cur']['held_end']}{c['cur']['held_now']},{c['prev']['held_end']}{c['prev']['held_now']}"
        print(f"{c['a']:6d} {c['bank']}+{c['off']:#05x}/{f:<2d} {held:>13s} {sh:6.2f} {c['best']:.3f} {c['still']:.3f} | "
              f"{r['bilin']:.3f}  {r['tol5']:.3f}  {r['tol25']:.3f}  {r['rel']:.3f}  {r['brkt']:.3f}  {s1:.3f}")


if __name__ == '__main__':
    main()
