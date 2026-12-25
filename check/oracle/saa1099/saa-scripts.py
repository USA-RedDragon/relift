#!/usr/bin/env python3
"""Write the SAA1099 oracle scripts into a directory and print their names.

Each script drives one SAA1099 by register writes at sample times (31250 Hz,
256 clocks of 8 MHz each); see saasound-step.cpp for the format.
Usage: saa-scripts.py OUTDIR [NAME...]
"""
import os
import random
import sys


class Script:
    def __init__(self):
        self.lines = []

    def w(self, at, reg, val):
        self.lines.append(f"a {at} {reg:02x}")
        self.lines.append(f"d {at} {val:02x}")

    def a(self, at, reg):
        self.lines.append(f"a {at} {reg:02x}")

    def d(self, at, val):
        self.lines.append(f"d {at} {val:02x}")

    def end(self, at):
        self.lines.append(f"e {at}")
        return "\n".join(self.lines) + "\n"


def clear(s, at=0):
    s.w(at, 0x1C, 0x02)
    for r in range(31, -1, -1):
        if r != 0x1C:
            s.w(at, r, 0)
    s.w(at, 0x1C, 0x00)


def tone(octave, freq, amp=0xFF, ch=0):
    s = Script()
    clear(s)
    s.w(1, ch, amp)
    s.w(1, 0x08 + ch, freq)
    oreg = 0x10 + ch // 2
    s.w(1, oreg, octave << (4 * (ch & 1)))
    s.w(1, 0x14, 1 << ch)
    s.w(1, 0x1C, 0x01)
    return s.end(20000)


def six_tones():
    s = Script()
    clear(s)
    amps = [0x1F, 0x2E, 0x3D, 0x4C, 0x5B, 0x6A]
    freqs = [5, 60, 120, 180, 230, 255]
    octs = [2, 3, 4, 5, 6, 7]
    for c in range(6):
        s.w(1, c, amps[c])
        s.w(1, 0x08 + c, freqs[c])
    s.w(1, 0x10, octs[0] | octs[1] << 4)
    s.w(1, 0x11, octs[2] | octs[3] << 4)
    s.w(1, 0x12, octs[4] | octs[5] << 4)
    s.w(1, 0x14, 0x3F)
    s.w(1, 0x1C, 0x01)
    return s.end(30000)


def amp_sweep():
    s = Script()
    clear(s)
    s.w(1, 0x08, 128)
    s.w(1, 0x10, 4)
    s.w(1, 0x14, 0x01)
    s.w(1, 0x1C, 0x01)
    t = 1
    for a in range(256):
        s.w(t, 0x00, a)
        t += 97
    return s.end(t + 100)


def noise(param, chs=0x04, amp=0xF0, extra=None):
    s = Script()
    clear(s)
    for c in range(6):
        if chs & (1 << c):
            s.w(1, c, amp)
    s.w(1, 0x16, param)
    s.w(1, 0x15, chs)
    if extra:
        extra(s)
    s.w(1, 0x1C, 0x01)
    return s.end(40000)


def noise_from_tone():
    def ex(s):
        s.w(1, 0x08, 200)
        s.w(1, 0x0B, 100)
        s.w(1, 0x10, 0x05)
        s.w(1, 0x11, 0x30)
    return noise(0x33, chs=0x24, amp=0x9F, extra=ex)


def tone_and_noise():
    s = Script()
    clear(s)
    s.w(1, 0x00, 0xFF)
    s.w(1, 0x03, 0x7B)
    s.w(1, 0x08, 50)
    s.w(1, 0x0B, 210)
    s.w(1, 0x10, 0x03)
    s.w(1, 0x11, 0x50)
    s.w(1, 0x14, 0x09)
    s.w(1, 0x15, 0x09)
    s.w(1, 0x16, 0x21)
    s.w(1, 0x1C, 0x01)
    return s.end(40000)


def envelope(mode, bits3=False, rev=False, ext=False, group=0):
    s = Script()
    clear(s)
    base = group * 3
    for c in range(3):
        s.w(1, base + c, 0xF9 - 0x11 * c)
    s.w(1, 0x08 + base + 1, 240)
    s.w(1, 0x08 + base + 2, 100)
    s.w(1, 0x08 + base, 30)
    if group == 0:
        s.w(1, 0x10, 0x56)
        s.w(1, 0x11, 0x04)
    else:
        s.w(1, 0x11, 0x60)
        s.w(1, 0x12, 0x45)
    s.w(1, 0x14, 0x7 << base)
    ctl = 0x80 | (mode << 1) | (0x01 if rev else 0) | (0x10 if bits3 else 0) | (0x20 if ext else 0)
    s.w(1, 0x18 + group, ctl)
    s.w(1, 0x1C, 0x01)
    if ext:
        t = 200
        while t < 39000:
            s.a(t, 0x18 + group)
            t += 300
    return s.end(40000)


def env_no_tone():
    s = Script()
    clear(s)
    s.w(1, 0x02, 0xFF)
    s.w(1, 0x09, 200)
    s.w(1, 0x10, 0x60)
    s.w(1, 0x18, 0x80 | (5 << 1))
    s.w(1, 0x1C, 0x01)
    return s.end(30000)


def env_rewrite():
    s = Script()
    clear(s)
    s.w(1, 0x02, 0xEE)
    s.w(1, 0x0A, 90)
    s.w(1, 0x09, 230)
    s.w(1, 0x10, 0x50)
    s.w(1, 0x11, 0x05)
    s.w(1, 0x14, 0x04)
    s.w(1, 0x18, 0x80 | (5 << 1))
    s.w(1, 0x1C, 0x01)
    s.w(3001, 0x18, 0x80 | (3 << 1))
    s.w(9007, 0x18, 0x80 | (2 << 1) | 0x10)
    s.w(15013, 0x18, 0x00)
    s.w(17011, 0x18, 0x80 | (7 << 1) | 0x01)
    return s.end(30000)


def freq_change():
    s = Script()
    clear(s)
    s.w(1, 0x00, 0xFF)
    s.w(1, 0x08, 10)
    s.w(1, 0x10, 0x01)
    s.w(1, 0x14, 0x01)
    s.w(1, 0x1C, 0x01)
    t = 50
    for k in range(60):
        s.w(t, 0x08, (k * 37) & 0xFF)
        t += 173
        s.w(t, 0x10, k % 8)
        t += 211
    return s.end(t + 2000)


def octave_then_freq():
    s = Script()
    clear(s)
    s.w(1, 0x01, 0xFF)
    s.w(1, 0x09, 100)
    s.w(1, 0x10, 0x20)
    s.w(1, 0x14, 0x02)
    s.w(1, 0x1C, 0x01)
    t = 300
    for k in range(40):
        s.w(t, 0x10, ((k % 6) + 1) << 4)
        s.w(t, 0x09, (k * 53) & 0xFF)
        t += 389
    return s.end(t + 2000)


def sync_hold():
    s = Script()
    clear(s)
    for c in range(6):
        s.w(1, c, 0x88 + c)
        s.w(1, 0x08 + c, 40 * c + 3)
    s.w(1, 0x10, 0x43)
    s.w(1, 0x11, 0x65)
    s.w(1, 0x12, 0x27)
    s.w(1, 0x14, 0x3F)
    s.w(1, 0x15, 0x21)
    s.w(1, 0x16, 0x10)
    s.w(1, 0x1C, 0x01)
    t = 1000
    for k in range(20):
        s.w(t, 0x1C, 0x03)
        t += 37 + 11 * k
        s.w(t, 0x1C, 0x01)
        t += 991
    return s.end(t + 500)


def enable_toggle():
    s = Script()
    clear(s)
    s.w(1, 0x00, 0xFF)
    s.w(1, 0x02, 0x7F)
    s.w(1, 0x08, 140)
    s.w(1, 0x0A, 33)
    s.w(1, 0x09, 250)
    s.w(1, 0x10, 0x52)
    s.w(1, 0x11, 0x03)
    s.w(1, 0x14, 0x05)
    s.w(1, 0x18, 0x80 | (3 << 1))
    s.w(1, 0x1C, 0x01)
    t = 1500
    for k in range(15):
        s.w(t, 0x1C, 0x00)
        t += 501 + 7 * k
        s.w(t, 0x1C, 0x01)
        t += 1303
    return s.end(t + 500)


def random_run(seed):
    rng = random.Random(seed)
    s = Script()
    clear(s)
    s.w(1, 0x1C, 0x01)
    t = 2
    regs = [0, 1, 2, 3, 4, 5, 8, 9, 10, 11, 12, 13, 16, 17, 18, 20, 21, 22, 24, 25]
    while t < 60000:
        r = rng.choice(regs)
        v = rng.randrange(256)
        if r in (24, 25) and rng.random() < 0.5:
            v &= 0xDF
        s.w(t, r, v)
        if rng.random() < 0.05:
            s.w(t, 0x1C, rng.choice([1, 1, 1, 3, 0]))
        if rng.random() < 0.03:
            s.w(t + 5, 0x1C, 1)
        t += rng.randrange(1, 400)
    return s.end(60000)


def scripts():
    out = {}
    for o in range(8):
        out[f"tone_oct{o}"] = lambda o=o: tone(o, (o * 41 + 7) & 0xFF, 0xA5, o % 6)
    out["tone_f0_o0"] = lambda: tone(0, 0, 0xFF, 0)
    out["tone_f255_o7"] = lambda: tone(7, 255, 0xFF, 5)
    out["six_tones"] = six_tones
    out["amp_sweep"] = amp_sweep
    for p in range(3):
        out[f"noise{p}"] = lambda p=p: noise(p | (p << 4), chs=0x09)
    out["noise_from_tone"] = noise_from_tone
    out["tone_and_noise"] = tone_and_noise
    for m in range(8):
        out[f"env_mode{m}"] = lambda m=m: envelope(m)
    out["env_mode5_3bit"] = lambda: envelope(5, bits3=True)
    out["env_mode3_rev"] = lambda: envelope(3, rev=True)
    out["env_mode4_3bit_rev"] = lambda: envelope(4, bits3=True, rev=True, group=1)
    out["env_ext_mode5"] = lambda: envelope(5, ext=True)
    out["env_ext_mode2_g1"] = lambda: envelope(2, ext=True, group=1)
    out["env_no_tone"] = env_no_tone
    out["env_rewrite"] = env_rewrite
    out["freq_change"] = freq_change
    out["octave_then_freq"] = octave_then_freq
    out["sync_hold"] = sync_hold
    out["enable_toggle"] = enable_toggle
    for k in range(4):
        out[f"random{k}"] = lambda k=k: random_run(1000 + k)
    return out


def main():
    d = sys.argv[1]
    os.makedirs(d, exist_ok=True)
    all_ = scripts()
    names = sys.argv[2:] or list(all_)
    for n in names:
        with open(os.path.join(d, n + ".txt"), "w") as f:
            f.write(all_[n]())
    print(" ".join(names))


if __name__ == "__main__":
    main()
