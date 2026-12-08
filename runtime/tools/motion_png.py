#!/usr/bin/env python3
"""Makes a picture of a motion image dump (RELIFT_OBJECT_MOTION_DUMP, nvn_objmotion.c).

Usage: motion_png.py <motion-N.rg16f> <out.png> [--scale PX]

The dump is u32 width, u32 height, then RG16F texels (render pixels, towards the frame before), rows from the top.
Hue is the direction and brightness the length (full at --scale pixels, default 8). It also prints the length's
percentiles and the share of texels moving more than 0.5 px.
"""
import argparse
import colorsys
import struct
import sys
import zlib

import array


def half(h):
    s = (h >> 15) & 1
    e = (h >> 10) & 0x1F
    m = h & 0x3FF
    if e == 0:
        v = m / 1024.0 * 2.0 ** -14
    elif e == 31:
        v = float("inf") if m == 0 else float("nan")
    else:
        v = (1 + m / 1024.0) * 2.0 ** (e - 15)
    return -v if s else v


def png(path, w, h, rgb):
    raw = b"".join(b"\x00" + bytes(rgb[y * w * 3:(y + 1) * w * 3]) for y in range(h))

    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)))
        f.write(chunk(b"IDAT", zlib.compress(raw, 6)))
        f.write(chunk(b"IEND", b""))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dump")
    ap.add_argument("out")
    ap.add_argument("--scale", type=float, default=8.0)
    a = ap.parse_args()
    data = open(a.dump, "rb").read()
    w, h = struct.unpack_from("<II", data)
    hs = array.array("H")
    hs.frombytes(data[8:8 + w * h * 4])
    table = [half(i) for i in range(65536)]
    rgb = bytearray(w * h * 3)
    lens = []
    for i in range(w * h):
        x, y = table[hs[2 * i]], table[hs[2 * i + 1]]
        if x != x or y != y:
            x = y = 0.0
        ln = (x * x + y * y) ** 0.5
        lens.append(ln)
        hue = 0.0
        if ln > 0:
            import math
            hue = (math.atan2(y, x) / (2 * math.pi)) % 1.0
        r, g, b = colorsys.hsv_to_rgb(hue, 1.0, min(1.0, ln / a.scale))
        rgb[3 * i:3 * i + 3] = bytes((int(r * 255), int(g * 255), int(b * 255)))
    png(a.out, w, h, rgb)
    s = sorted(lens)
    moving = sum(1 for v in lens if v > 0.5) / len(lens)
    print(f"{w}x{h}: length p50 {s[len(s) // 2]:.2f} p90 {s[int(len(s) * 0.9)]:.2f} p99 {s[int(len(s) * 0.99)]:.2f} "
          f"max {s[-1]:.2f}; {100 * moving:.1f}% over 0.5 px")
    return 0


if __name__ == "__main__":
    sys.exit(main())
