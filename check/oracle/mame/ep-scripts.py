#!/usr/bin/env python3
"""Write the Enterprise oracle scripts (the ep-step format, ep/ep-step.cpp)
into a directory, one NAME.txt per test. Every test is a fixed list of port
writes and reads at T-states (4 MHz) and, for Nick, video RAM contents.

usage: ep-scripts.py OUTDIR [NAME...]
"""
import os
import sys

TESTS = {}


def test(fn):
    TESTS[fn.__name__] = fn
    return fn


def ack_loop(lines, start, end, step, ack, read=True):
    t = start
    while t < end:
        if read:
            lines.append(f"i {t} b4")
        lines.append(f"o {t} b4 {ack:02x}")
        t += step
    lines.append(f"e {end}")


def irq_test(a7, end, step, extra=()):
    s = [f"o 0 a7 {a7:02x}"] + list(extra)
    s.append("o 0 b4 ff")
    ack_loop(s, 16, end, step, 0xff)
    return s


@test
def int_1khz():
    return irq_test(0x00, 40000, 64)


@test
def int_50hz():
    return irq_test(0x20, 400000, 512)


@test
def int_1hz():
    return irq_test(0x00, 12100000, 20000)


@test
def int_tone0():
    return irq_test(0x40, 40000, 32, ["o 0 a0 63", "o 0 a1 00"])


@test
def int_tone1():
    return irq_test(0x60, 40000, 32, ["o 0 a2 31", "o 0 a3 01"])


@test
def int_switch():
    s = ["o 0 a7 00", "o 0 b4 ff"]
    t = 16
    for i, a7 in enumerate([0x20, 0x00, 0x20, 0x00]):
        while t < 30000 * (i + 1):
            s += [f"i {t} b4", f"o {t} b4 ff"]
            t += 64
        s.append(f"o {t} a7 {a7:02x}")
    ack_loop(s, t, 200000, 64, 0xff)
    return s


def tone(regs, end=200000, a7=0x00, later=()):
    s = [f"o 0 {p:02x} {v:02x}" for p, v in regs]
    s.append(f"o 0 a7 {a7:02x}")
    s += list(later)
    s.append(f"e {end}")
    return s


@test
def tone_pure():
    return tone([(0xa0, 0x10), (0xa1, 0x00), (0xa8, 0x3f), (0xac, 0x21),
                 (0xa2, 0x99), (0xa3, 0x01), (0xa9, 0x15), (0xad, 0x30),
                 (0xa4, 0x07), (0xa5, 0x00), (0xaa, 0x0a), (0xae, 0x05)])


@test
def tone_period_change():
    return tone([(0xa0, 0x40), (0xa1, 0x00), (0xa8, 0x3f), (0xac, 0x3f)],
                later=[f"o {t} a0 {v:02x}" for t, v in [(1001, 0x10), (5003, 0x80), (20011, 0x03), (40000, 0xff)]])


@test
def tone_sync():
    return tone([(0xa0, 0x20), (0xa1, 0x00), (0xa8, 0x3f), (0xac, 0x3f), (0xa2, 0x33), (0xa9, 0x20), (0xad, 0x10)],
                later=[f"o {t} a7 {v:02x}" for t, v in [(3000, 0x01), (5000, 0x00), (9000, 0x03), (9500, 0x02), (12000, 0x00)]])


@test
def tone_volume():
    s = [(0xa0, 0x05), (0xa1, 0x00)]
    later = []
    for i in range(40):
        later.append(f"o {1000 + i * 997} a8 {(i * 7) & 0x3f:02x}")
        later.append(f"o {1000 + i * 997} ac {(i * 5) & 0x3f:02x}")
    return tone(s, end=50000, later=later)


@test
def dac_mode():
    later = []
    for i in range(32):
        later.append(f"o {2000 + i * 1000} a8 {(i * 3) & 0x3f:02x}")
        later.append(f"o {2000 + i * 1000} ac {(i * 11) & 0x3f:02x}")
    later += ["o 20000 a7 08", "o 30000 a7 10", "o 40000 a7 00"]
    later.sort(key=lambda x: int(x.split()[1]))
    return tone([(0xa0, 0x10), (0xa9, 0x3f), (0xa2, 0x22)], end=50000, a7=0x18, later=later)


@test
def tone_max_period():
    return tone([(0xa0, 0xff), (0xa1, 0x0f), (0xa8, 0x3f), (0xac, 0x3f),
                 (0xa2, 0x00), (0xa3, 0x00), (0xa9, 0x01), (0xad, 0x01)], end=600000)


def dist(code, swap=0, len_=0):
    return tone([(0xa0, 0x03), (0xa1, code << 4), (0xa8, 0x3f), (0xac, 0x3f),
                 (0xa6, (swap << 4) | (len_ << 2))], end=300000)


@test
def dist_poly4():
    return dist(1)


@test
def dist_poly5():
    return dist(2)


@test
def dist_poly7():
    return dist(3)


@test
def dist_poly17_swapped():
    return dist(3, swap=1, len_=0)


@test
def dist_poly9_swapped():
    return dist(3, swap=1, len_=3)


def noise(a6, extra=(), end=300000):
    regs = [(0xab, 0x3f), (0xaf, 0x3f), (0xa6, a6)] + list(extra)
    return tone(regs, end=end)


@test
def noise_17():
    return noise(0x00)


@test
def noise_15():
    return noise(0x04)


@test
def noise_11():
    return noise(0x08)


@test
def noise_9():
    return noise(0x0c)


@test
def noise_7():
    return noise(0x10)


@test
def noise_clk_tone0():
    return noise(0x01, [(0xa0, 0x02)])


@test
def noise_clk_tone2():
    return noise(0x03, [(0xa4, 0x05)])


@test
def noise_lowpass():
    return noise(0x20, [(0xa4, 0x11)])


@test
def noise_highpass():
    return noise(0x40, [(0xa0, 0x09)])


@test
def noise_ring():
    return noise(0x80, [(0xa2, 0x0d)])


def filt(r1, others):
    return tone([(0xa0, 0x07), (0xa1, r1), (0xa8, 0x3f), (0xac, 0x3f)] + others, end=100000)


@test
def hp_tone0():
    return filt(0x40, [(0xa2, 0x1d)])


@test
def ring_tone0():
    return filt(0x80, [(0xa4, 0x1d)])


@test
def hp_tone1():
    return tone([(0xa2, 0x05), (0xa3, 0x40), (0xa9, 0x3f), (0xad, 0x3f), (0xa4, 0x13)], end=100000)


@test
def ring_tone1():
    return tone([(0xa2, 0x05), (0xa3, 0x80), (0xa9, 0x3f), (0xad, 0x3f), (0xa6, 0x00)], end=100000)


@test
def hp_tone2():
    return tone([(0xa4, 0x05), (0xa5, 0x40), (0xaa, 0x3f), (0xae, 0x3f), (0xa6, 0x00)], end=100000)


@test
def ring_tone2():
    return tone([(0xa4, 0x05), (0xa5, 0x80), (0xaa, 0x3f), (0xae, 0x3f), (0xa0, 0x1b)], end=100000)


def fuzz(seed, end, ports, step):
    x = [seed]

    def rnd(n):
        x[0] = (x[0] * 6364136223846793005 + 1442695040888963407) & (2 ** 64 - 1)
        return (x[0] >> 33) % n

    s = ["o 0 b4 55"]
    t = 0
    while t < end:
        t += 1 + rnd(step)
        p = ports[rnd(len(ports))]
        v = rnd(256)
        if p == 0xa7:
            v &= 0x7f
        if p in (0xa0, 0xa2, 0xa4):
            v = rnd(48)
        if p in (0xa1, 0xa3, 0xa5):
            v &= 0xf0
        s.append(f"o {t} {p:02x} {v:02x}")
        if rnd(4) == 0:
            s += [f"i {t} b4", f"o {t} b4 {0x55 | (rnd(16) << 4 & 0xaa) | 0x0a:02x}"]
    s.append(f"e {end}")
    return s


SOUND_PORTS = [0xa0, 0xa1, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xab, 0xac, 0xad, 0xae, 0xaf]


@test
def fuzz_sound_a():
    return fuzz(1, 2000000, SOUND_PORTS, 3000)


@test
def fuzz_sound_b():
    return fuzz(2, 2000000, SOUND_PORTS, 300)


@test
def fuzz_effects():
    return [f"o 0 {p:02x} 3f" for p in range(0xa8, 0xb0)] + fuzz(3, 2000000, [0xa1, 0xa3, 0xa5, 0xa6, 0xa6, 0xa7], 800)


@test
def fuzz_timers():
    return fuzz(4, 9000000, [0xa7, 0xa0, 0xa2, 0xa1, 0xa3], 20000)


def lpt(base, entries):
    out = []
    for i, e in enumerate(entries):
        sc, mb, lm, rm, ld1, ld2, cols = e
        b = [sc, mb, lm, rm, ld1 & 0xff, ld1 >> 8, ld2 & 0xff, ld2 >> 8] + list(cols)
        out.append(f"v {base + i * 16:04x} " + " ".join(f"{x:02x}" for x in b))
    return out


def frame(mode_entries, data, frames=2, extra=()):
    """A full PAL table: VSYNC block, the given blocks, filler to 312 lines.
    The border blocks end their display at slot 54 so no line starts with
    the display still on from the line before."""
    base = 0x0000
    blank = 0
    ents = []
    ents.append((256 - 3, 0x00, 0x3f, 0x00, 0, 0, [0] * 8))
    ents.append((256 - 2, 0x00, 0x06, 0x3f, 0, 0, [0] * 8))
    ents.append((256 - 1, 0x00, 0x3f, 0x20, 0, 0, [0] * 8))
    ents.append((256 - 19, 0x02, 0x06, 0x36, 0, 0, [0] * 8))
    used = 3 + 2 + 1 + 19
    for e in mode_entries:
        ents.append(e)
        used += 256 - e[0]
    rest = 312 - used
    while rest > 0:
        n = min(rest, 255)
        ents.append((256 - n, 0x82 if blank == 0 else 0x02, 0x06, 0x36, 0, 0, [0] * 8))
        blank += 1
        rest -= n
    ents[-1] = (ents[-1][0], ents[-1][1] | 0x01) + ents[-1][2:]
    s = lpt(base, ents)
    for addr, bs in data:
        for i in range(0, len(bs), 64):
            chunk = bs[i:i + 64]
            s.append(f"v {addr + i:04x} " + " ".join(f"{x:02x}" for x in chunk))
    s += [f"o 0 82 {base >> 4 & 0xff:02x}", f"o 0 83 {0x40 | (base >> 12):02x}", f"o 0 83 {0xc0 | (base >> 12):02x}",
          "o 0 81 2a", "o 0 80 15"]
    s += list(extra)
    s.append(f"e {256 * 312 * frames + 300}")
    return s


def pattern(n, seed):
    x = seed
    out = []
    for _ in range(n):
        x = (x * 1103515245 + 12345) & 0x7fffffff
        out.append((x >> 16) & 0xff)
    return out


PAL = [0x00, 0xff, 0x49, 0xb6, 0x24, 0x92, 0x6d, 0xdb]


@test
def nick_pixel():
    ents = [(256 - 40, (c << 5) | (1 << 1) | 0x10, 0x0e, 0x32, 0x4000 + c * 0x1000, 0, PAL) for c in range(4)]
    return frame(ents, [(0x4000, pattern(0x4000, 3))])


@test
def nick_lpixel():
    ents = [(256 - 40, (c << 5) | (7 << 1) | 0x10, 0x0a, 0x36, 0x4000 + c * 0x1000, 0, PAL) for c in range(4)]
    return frame(ents, [(0x4000, pattern(0x4000, 5))])


@test
def nick_attribute():
    ents = [(256 - 80, (2 << 1) | 0x10, 0x0c, 0x34, 0x4000, 0x6000, PAL),
            (256 - 80, (2 << 1), 0x0c, 0x34, 0x4800, 0x6800, PAL)]
    return frame(ents, [(0x4000, pattern(0x1000, 7)), (0x6000, pattern(0x1000, 9))])


@test
def nick_ch256():
    ents = [(256 - 8 * 10, (c << 5) | (3 << 1), 0x0c, 0x34, 0x4000 + c * 0x100, 0x00a0 - 1, PAL) for c in (0, 1)]
    return frame(ents, [(0x4000, pattern(0x400, 11)), (0xa000, pattern(0x2000, 13))])


@test
def nick_ch128():
    ents = [(256 - 8 * 10, (c << 5) | (4 << 1), 0x0c, 0x34, 0x4000 + c * 0x100, 0x0140 - 1, PAL) for c in (0, 3)]
    return frame(ents, [(0x4000, pattern(0x400, 17)), (0xa000, pattern(0x2000, 19))])


@test
def nick_ch64():
    ents = [(256 - 8 * 10, (c << 5) | (5 << 1), 0x0c, 0x34, 0x4000 + c * 0x100, 0x0280 - 1, PAL) for c in (0, 2)]
    return frame(ents, [(0x4000, pattern(0x400, 23)), (0xa000, pattern(0x2000, 29))])


@test
def nick_altind():
    ents = [(256 - 40, (0 << 5) | (1 << 1) | 0x10, 0xc8, 0x38, 0x4000, 0, PAL),
            (256 - 40, (0 << 5) | (3 << 1), 0xcc, 0xf4, 0x4800, 0x00a0 - 1, PAL),
            (256 - 40, (1 << 5) | (1 << 1) | 0x10, 0x88, 0x38, 0x5000, 0, PAL)]
    return frame(ents, [(0x4000, pattern(0x2000, 31)), (0xa000, pattern(0x2000, 37))])


@test
def nick_margins():
    ents = []
    for i, (lm, rm) in enumerate([(0, 63), (8, 54), (20, 21), (30, 30), (40, 10), (1, 60), (12, 50), (9, 53)]):
        ents.append((256 - 16, (1 << 1) | 0x10 | ((i & 3) << 5), lm, rm, 0x4000 + i * 0x400, 0, PAL))
    return frame(ents, [(0x4000, pattern(0x2000, 41))])


@test
def nick_vres_off():
    ents = [(256 - 60, (1 << 1), 0x0e, 0x32, 0x4000, 0, PAL), (256 - 60, (7 << 1) | (3 << 5), 0x0e, 0x32, 0x5000, 0, PAL)]
    return frame(ents, [(0x4000, pattern(0x2000, 43))])


@test
def nick_vint_irq():
    ents = [(256 - 30, (1 << 1) | 0x10 | 0x80, 0x0e, 0x32, 0x4000, 0, PAL),
            (256 - 30, (1 << 1) | 0x10 | 0x80, 0x0e, 0x32, 0x4000, 0, PAL),
            (256 - 30, (1 << 1) | 0x10, 0x0e, 0x32, 0x4000, 0, PAL),
            (256 - 30, (1 << 1) | 0x10 | 0x80, 0x0e, 0x32, 0x4000, 0, PAL)]
    extra = ["o 0 b4 30"]
    t = 64
    while t < 256 * 312 * 2:
        extra += [f"i {t} b4", f"o {t} b4 30"]
        t += 128
    return frame(ents, [(0x4000, pattern(0x1000, 47))], extra=extra)


@test
def nick_lpt_reload():
    ents = [(256 - 50, (1 << 1) | 0x10, 0x0e, 0x32, 0x4000, 0, PAL)]
    extra = ["o 30000 82 00", "o 30000 83 40", "o 60000 83 c0", "o 61000 80 1f", "o 70000 81 99"]
    return frame(ents, [(0x4000, pattern(0x2000, 53))], frames=3, extra=extra)


def nick_fuzz(seed):
    x = [seed]

    def rnd(n):
        x[0] = (x[0] * 6364136223846793005 + 1442695040888963407) & (2 ** 64 - 1)
        return (x[0] >> 33) % n

    ents = []
    for _ in range(24):
        mode = [1, 2, 3, 4, 5, 7][rnd(6)]
        mb = (rnd(4) << 5) | (mode << 1) | (0x10 if rnd(2) else 0)
        lm = (rnd(4) << 6) | (8 + rnd(8))
        rm = (rnd(4) << 6) | (40 + rnd(14))
        cols = [rnd(256) for _ in range(8)]
        ents.append((256 - 8, mb, lm, rm, 0x4000 + rnd(0x40) * 0x100, rnd(0x400), cols))
    return frame(ents, [(0x4000, pattern(0xb000, seed))], extra=["o 0 80 %02x" % rnd(256)])


@test
def nick_fuzz_a():
    return nick_fuzz(61)


@test
def nick_fuzz_b():
    return nick_fuzz(67)


@test
def nick_fuzz_c():
    return nick_fuzz(71)


def main():
    if len(sys.argv) < 2:
        print(__doc__, file=sys.stderr)
        return 2
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    names = sys.argv[2:] or list(TESTS)
    for n in names:
        lines = TESTS[n]()
        with open(os.path.join(out, n + ".txt"), "w") as f:
            f.write("\n".join(lines) + "\n")
    print(" ".join(names))
    return 0


if __name__ == "__main__":
    sys.exit(main())
