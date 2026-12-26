"""Writes the synthetic Pokemon Mini timer, interrupt, PRC, LCD, sound and port programs the oracle runs.

Each program is a homebrew-style cartridge image: the header marker, a reset
slot that jumps to its main code and one 6-byte slot per interrupt that jumps
to its handler. Main sets the register page to $20, writes its setup
registers, enables interrupts and then reads its sample registers into a RAM
ring for ever. Each handler clears its own flag, makes its extra register
writes, counts itself in RAM and returns.

    python3 -I gen.py OUT_DIR

writes OUT_DIR/<name>.min for every program and OUT_DIR/programs.txt with
one "name clocks [video|sound|port]" line each.

A port program runs a straight-line script of register writes and reads
(the I2C transfers to the EEPROM are bit-banged on $60 and $61) and then the
sample loop. Its image carries the input events the harness injects at
0x7E00: "EV", then 6-byte records (clock, u32 little endian; kind: K the
keys held, active high, Q the shock sensor's level; value), ended by kind 0.
"""

import sys
from pathlib import Path

SIZE = 0x8000
SLOT0 = 0x2108
MAIN = 0x2200
HANDLERS = 0x2800
COUNTERS = 0x1F00
RING = 0x1300
RING_END = 0x1E00

ACT = {}
for n, bit in zip(range(0x03, 0x0B), range(7, -1, -1)):
    ACT[n] = (0x27, 1 << bit)
for n, bit in zip(range(0x0B, 0x0F), range(5, 1, -1)):
    ACT[n] = (0x28, 1 << bit)
ACT[0x0F] = (0x2A, 0x80)
ACT[0x10] = (0x2A, 0x40)
for n, bit in zip(range(0x15, 0x1D), range(7, -1, -1)):
    ACT[n] = (0x29, 1 << bit)


class Image:
    """A cartridge image being assembled."""

    def __init__(self):
        self.b = bytearray([0xFF] * SIZE)
        self.b[0x2100:0x2102] = b"MN"

    def put(self, at, data):
        self.b[at:at + len(data)] = bytes(data)
        return at + len(data)


def jmp_long(at, target):
    """JMP #ssss at address at: the offset counts from the instruction's last byte."""
    off = (target - (at + 3) + 1) & 0xFFFF
    return [0xF3, off & 0xFF, off >> 8]


def rel8(at, target, op):
    """A two-byte relative branch at address at."""
    off = target - (at + 2) + 1
    if not -128 <= off <= 127:
        raise ValueError("branch out of range")
    return [op, off & 0xFF]


def writes(regs):
    """MOV [N+reg], #value for each (reg, value)."""
    out = []
    for reg, value in regs:
        out += [0xDD, reg, value]
    return out


def build(setup, sample, handlers):
    """The image of one program."""
    img = Image()
    img.put(0x2102, jmp_long(0x2102, MAIN))
    at = HANDLERS
    for i, (irq, extra) in enumerate(sorted(handlers.items())):
        img.put(SLOT0 + 6 * (irq - 3), jmp_long(SLOT0 + 6 * (irq - 3), at))
        reg, mask = ACT[irq]
        cnt = COUNTERS + 2 * irq
        code = writes([(reg, mask)] + extra)
        code += [0xA0, 0xB8, cnt & 0xFF, cnt >> 8, 0x90, 0xBC, cnt & 0xFF, cnt >> 8, 0xA8, 0xF9]
        at = img.put(at, code)
    code = [0xB4, 0x20] + writes(setup) + [0x9F, 0x00, 0xC5, RING & 0xFF, RING >> 8]
    at = img.put(MAIN, code)
    loop = at
    body = []
    for reg in sample:
        body += [0x44, reg, 0x68, 0x91]
    body += [0xD5, RING_END & 0xFF, RING_END >> 8]
    at = img.put(at, body)
    at = img.put(at, rel8(at, loop, 0xE4))
    at = img.put(at, [0xC5, RING & 0xFF, RING >> 8])
    img.put(at, rel8(at, loop, 0xF1))
    return bytes(img.b)


OSC_ALL = (0x19, 0x30)
PRI_ALL = [(0x20, 0xFF), (0x21, 0xC0), (0x22, 0x00)]
T1 = [0x30, 0x31, 0x36, 0x37, 0x27]
T2 = [0x38, 0x39, 0x3E, 0x3F, 0x27]
T3 = [0x48, 0x49, 0x4E, 0x4F, 0x27]


def timer_8(base, scale, osc, pre_l, pre_h, pvt=(0, 0)):
    """Setup of a timer in 8-bit mode, both halves running."""
    sreg = {0x30: 0x18, 0x38: 0x1A, 0x48: 0x1C}[base]
    out = [OSC_ALL, (sreg, scale)]
    if osc:
        out.append((sreg + 1 if base != 0x30 else 0x19, osc if base != 0x30 else 0x30 | osc))
    return out + [(base + 2, pre_l), (base + 3, pre_h), (base + 4, pvt[0]), (base + 5, pvt[1]),
                  (base, 0x06), (base + 1, 0x06)]


def timer_16(base, scale, osc, pre_l, pre_h, pvt=(0, 0)):
    """Setup of a timer in 16-bit mode."""
    sreg = {0x30: 0x18, 0x38: 0x1A, 0x48: 0x1C}[base]
    out = [OSC_ALL, (sreg, scale)]
    if osc:
        out.append((sreg + 1 if base != 0x30 else 0x19, osc if base != 0x30 else 0x30 | osc))
    return out + [(base + 2, pre_l), (base + 3, pre_h), (base + 4, pvt[0]), (base + 5, pvt[1]),
                  (base, 0x86)]


def programs():
    """Every program: name, clocks, setup, sample registers, handlers."""
    p = []
    ena_t = [(0x23, 0x3F)]
    for s in range(8):
        p.append((f"t1_8_osc1_p{s}", 600000,
                  PRI_ALL + ena_t + timer_8(0x30, 0x88 | s << 4 | s, 0, 0x13 + s, 0x05 + 3 * s), T1,
                  {0x07: [], 0x08: []}))
    for s in (0, 3, 7):
        p.append((f"t2_8_osc1_p{s}", 600000,
                  PRI_ALL + ena_t + timer_8(0x38, 0x88 | (7 - s) << 4 | s, 0, 0x40, 0x02), T2,
                  {0x05: [], 0x06: []}))
        p.append((f"t3_8_osc1_p{s}", 600000,
                  PRI_ALL + [(0x23, 0x03)] + timer_8(0x48, 0x88 | s << 4 | s, 0, 0x22, 0x31, (0x00, 0x10)), T3,
                  {0x09: [], 0x0A: []}))
    for s, pvt_h in ((0, 0x10), (2, 0x30), (4, 0x00)):
        p.append((f"t3_8_pivot_high_p{s}", 900000,
                  PRI_ALL + [(0x23, 0x03), OSC_ALL, (0x1C, 0x80 | s << 4), (0x4A, 0x00), (0x4B, 0x31),
                             (0x4C, 0xFF), (0x4D, pvt_h), (0x48, 0x02), (0x49, 0x06)], T3,
                  {0x09: [], 0x0A: []}))
    for s in (0, 2, 5):
        p.append((f"t1_16_osc1_p{s}", 900000,
                  PRI_ALL + ena_t + timer_16(0x30, 0x08 | s, 0, 0x34, 0x02 + s), T1, {0x07: [], 0x08: []}))
        p.append((f"t2_16_osc1_p{s}", 900000,
                  PRI_ALL + ena_t + timer_16(0x38, 0x08 | s, 0, 0x10, 0x01), T2, {0x05: [], 0x06: []}))
    for piv in ((0x80, 0x01), (0xFF, 0x00), (0x00, 0x02), (0xFF, 0x01)):
        p.append((f"t3_16_pivot_{piv[1]:02x}{piv[0]:02x}", 900000,
                  PRI_ALL + [(0x23, 0x03)] + timer_16(0x48, 0x08, 0, 0x40, 0x02, piv), T3, {0x09: [], 0x0A: []}))
    for s in (0, 3, 7):
        p.append((f"t1_8_osc2_p{s}", 1500000,
                  PRI_ALL + ena_t + timer_8(0x30, 0x88 | s << 4 | s, 0x03, 0x07, 0x03), T1, {0x07: [], 0x08: []}))
        p.append((f"t3_16_osc2_p{s}", 1500000,
                  PRI_ALL + [(0x23, 0x03)] + timer_16(0x48, 0x08 | s, 0x01, 0x05, 0x01, (0x80, 0x00)), T3,
                  {0x09: [], 0x0A: []}))
    p.append(("t256_all", 9000000, PRI_ALL + [(0x24, 0x3C), (0x40, 0x03)], [0x40, 0x41, 0x28], {
        0x0B: [], 0x0C: [], 0x0D: [], 0x0E: []}))
    p.append(("rtc_seconds", 9000000, [(0x08, 0x03)], [0x08, 0x09, 0x0A, 0x0B], {}))
    p.append(("rtc_reset_mid", 9000000, PRI_ALL + [(0x24, 0x04), (0x40, 0x03)], [0x09, 0x41], {
        0x0E: [(0x08, 0x03)]}))
    p.append(("irq_regs", 400000, [(0x20, 0xA5), (0x21, 0x5A), (0x22, 0xFF), (0x23, 0xFF), (0x24, 0xFF),
                                    (0x25, 0xFF), (0x26, 0xFF), (0x27, 0xFF), (0x28, 0xFF), (0x29, 0xFF),
                                    (0x2A, 0xFF)],
              [0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2A], {}))
    p.append(("timer_regs", 400000, [OSC_ALL, (0x18, 0xFF), (0x1A, 0x5A), (0x1B, 0xFF), (0x1C, 0xA5),
                                      (0x1D, 0xFF), (0x30, 0xFF), (0x31, 0xFF), (0x34, 0x12), (0x35, 0x34),
                                      (0x38, 0x7F), (0x39, 0x7F), (0x3C, 0x56), (0x3D, 0x78), (0x48, 0x0D),
                                      (0x49, 0xFF), (0x4C, 0x9A), (0x4D, 0xBC)],
              [0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x30, 0x31, 0x34, 0x35, 0x38, 0x39, 0x3C, 0x3D, 0x48, 0x49,
               0x4C, 0x4D, 0x00, 0x01, 0x02, 0x08], {}))
    p.append(("open_bus", 600000, [], [0x1E, 0x1F, 0x03, 0x42, 0x90, 0xC0], {}))
    p.append(("t1_rescale", 1500000,
              PRI_ALL + ena_t + timer_8(0x30, 0x99, 0, 0x30, 0x40) + timer_16(0x38, 0x0E, 0, 0x00, 0x08), T1 + [0x3E],
              {0x05: [(0x18, 0xAB), (0x30, 0x06)], 0x07: [(0x18, 0x99)], 0x08: []}))
    p.append(("t1_enable_toggle", 1500000,
              PRI_ALL + ena_t + timer_8(0x30, 0xCC, 0, 0x50, 0x20) + timer_16(0x38, 0x0D, 0, 0x80, 0x04), T1,
              {0x05: [(0x19, 0x20), (0x31, 0x02)], 0x07: [(0x19, 0x30), (0x30, 0x02)], 0x08: []}))
    p.append(("t3_mode_switch", 1500000,
              PRI_ALL + [(0x23, 0x33)] + timer_16(0x48, 0x89, 0, 0x60, 0x01, (0x30, 0x00))
              + timer_16(0x38, 0x0E, 0, 0x00, 0x06), T3,
              {0x05: [(0x48, 0x06), (0x49, 0x06)], 0x06: [], 0x09: [(0x48, 0x86)], 0x0A: []}))
    p.append(("prio_equal", 1500000,
              [(0x20, 0x55), (0x21, 0x40), (0x23, 0x3F), (0x24, 0x3C), (0x40, 0x03)]
              + timer_8(0x30, 0xBB, 0, 0x20, 0x30) + timer_8(0x38, 0xBB, 0, 0x21, 0x31), [0x27, 0x28, 0x36],
              {0x05: [], 0x06: [], 0x07: [], 0x08: [], 0x0B: [], 0x0C: [], 0x0D: [], 0x0E: []}))
    p.append(("prio_levels", 1500000,
              [(0x20, 0x1B), (0x21, 0xC0), (0x23, 0x3F), (0x24, 0x3C), (0x40, 0x03)]
              + timer_8(0x30, 0xBB, 0, 0x20, 0x30) + timer_8(0x38, 0xBB, 0, 0x21, 0x31), [0x27, 0x28, 0x36],
              {0x05: [], 0x06: [], 0x07: [], 0x08: [], 0x0B: [], 0x0C: [], 0x0D: [], 0x0E: []}))
    p.append(("enable_mask", 1500000,
              PRI_ALL + [(0x23, 0x08)] + timer_8(0x30, 0xAA, 0, 0x10, 0x18), [0x27, 0x23],
              {0x07: [(0x23, 0x04)], 0x08: [(0x23, 0x08)]}))
    return p


SND = [0x70, 0x71, 0x4E, 0x4F, 0x27]


def tone16(scale, pre, piv, vol, osc=0, ctrl=0x00):
    """Timer 3 in 16-bit mode on prescaler scale, the volume and AUD_CTRL."""
    out = [OSC_ALL, (0x1C, scale)]
    if osc:
        out.append((0x1D, osc))
    return out + [(0x4A, pre & 0xFF), (0x4B, pre >> 8), (0x4C, piv & 0xFF), (0x4D, piv >> 8), (0x48, 0x86),
                  (0x70, ctrl), (0x71, vol)]


def tone8(scale, pre, piv, vol, osc=0):
    """Timer 3 in 8-bit mode, both halves running, and the volume."""
    out = [OSC_ALL, (0x1C, scale)]
    if osc:
        out.append((0x1D, osc))
    return out + [(0x4A, pre[0]), (0x4B, pre[1]), (0x4C, piv[0]), (0x4D, piv[1]), (0x48, 0x06), (0x49, 0x06),
                  (0x70, 0x00), (0x71, vol)]


def sound_programs():
    """Every sound program: name, clocks, setup, sample registers, handlers."""
    p = []
    for v in range(8):
        p.append((f"snd_vol{v}", 500000, PRI_ALL + tone16(0x08, 199, 99, v), SND, {}))
    for c in range(1, 8):
        p.append((f"snd_ctrl{c}", 500000, PRI_ALL + tone16(0x08, 199, 99, 3, ctrl=c), SND, {}))
    for scale, pre, piv in ((0x08, 199, 0), (0x08, 199, 1), (0x08, 199, 100), (0x08, 199, 198), (0x08, 199, 199),
                            (0x08, 199, 200), (0x08, 199, 0xFFFF), (0x09, 0x400, 0x200), (0x08, 0x80, 0x40),
                            (0x08, 0x7F, 0x20), (0x08, 0, 0), (0x08, 1, 0), (0x08, 1, 1), (0x08, 0x1234, 0x0FFF),
                            (0x08, 0x00FF, 0x0080), (0x08, 0x0100, 0x00FF), (0x0A, 0x0055, 0x0011),
                            (0x0B, 0x0040, 0x0030), (0x0F, 0x0003, 0x0001)):
        p.append((f"snd16_s{scale & 7}_{pre:04x}_{piv:04x}", 500000, PRI_ALL + tone16(scale, pre, piv, 3), SND, {}))
    for scale, pre, piv in ((0x88, (0x10, 0x20), (0x00, 0x10)), (0x88, (0xFF, 0x09), (0xFF, 0x04)),
                            (0x88, (0x05, 0x31), (0x80, 0x00)), (0x88, (0x05, 0x31), (0x00, 0x31)),
                            (0x88, (0x05, 0x31), (0x00, 0x40)), (0x98, (0x03, 0x60), (0x7F, 0x30)),
                            (0x89, (0x20, 0x07), (0x10, 0x03)), (0x80, (0x00, 0x90), (0x00, 0x48))):
        name = f"snd8_{scale:02x}_{pre[1]:02x}{pre[0]:02x}_{piv[1]:02x}{piv[0]:02x}"
        p.append((name, 500000, PRI_ALL + tone8(scale, pre, piv, 3), SND, {}))
    for s in (0, 2):
        p.append((f"snd16_osc2_p{s}", 600000, PRI_ALL + tone16(0x08 | s, 0x20, 0x10, 3, osc=0x01), SND, {}))
    p.append(("snd8_osc2", 600000, PRI_ALL + tone8(0x88, (0x03, 0x08), (0x00, 0x04), 3, osc=0x03), SND, {}))
    t1 = timer_8(0x30, 0xAA, 0, 0x37, 0x52)
    ena = [(0x23, 0x3F)]
    p.append(("snd_irq_pivot_duty", 600000, PRI_ALL + ena + tone16(0x09, 0x0180, 0x0040, 3), SND,
              {0x09: [(0x4C, 0x30)], 0x0A: [(0x4C, 0xA0)]}))
    p.append(("snd_irq_volume", 900000, PRI_ALL + ena + t1 + tone16(0x08, 0x00C7, 0x0050, 1), SND,
              {0x07: [(0x71, 0x01)], 0x08: [(0x71, 0x03)]}))
    p.append(("snd_irq_volume_off", 900000, PRI_ALL + ena + t1 + tone16(0x08, 0x00C7, 0x0050, 2), SND,
              {0x07: [(0x71, 0x00)], 0x08: [(0x71, 0x02)]}))
    p.append(("snd_irq_mute", 900000, PRI_ALL + ena + t1 + tone16(0x08, 0x00C7, 0x0050, 3), SND,
              {0x07: [(0x70, 0x03)], 0x08: [(0x70, 0x00)]}))
    p.append(("snd_irq_enable", 900000, PRI_ALL + ena + t1 + tone16(0x08, 0x00C7, 0x0050, 3), SND,
              {0x07: [(0x48, 0x80)], 0x08: [(0x48, 0x84)]}))
    p.append(("snd_irq_reset", 900000, PRI_ALL + ena + t1 + tone16(0x08, 0x00C7, 0x0050, 3), SND,
              {0x07: [(0x48, 0x86)], 0x08: []}))
    p.append(("snd_irq_preset", 900000, PRI_ALL + ena + t1 + tone16(0x08, 0x00C7, 0x0050, 3), SND,
              {0x07: [(0x4A, 0x63)], 0x08: [(0x4A, 0xF0), (0x4B, 0x01)]}))
    p.append(("snd_irq_pivot_mid", 900000, PRI_ALL + ena + t1 + tone16(0x09, 0x0300, 0x0100, 3), SND,
              {0x07: [(0x4C, 0x80), (0x4D, 0x02)], 0x08: [(0x4C, 0x10), (0x4D, 0x00)]}))
    p.append(("snd_irq_osc", 900000, PRI_ALL + ena + t1 + tone16(0x08, 0x00C7, 0x0050, 3), SND,
              {0x07: [(0x1C, 0x00)], 0x08: [(0x1C, 0x08)]}))
    p.append(("snd_irq_mode", 900000, PRI_ALL + ena + t1 + tone16(0x88, 0x2010, 0x1000, 3), SND,
              {0x07: [(0x48, 0x06), (0x49, 0x06)], 0x08: [(0x48, 0x86)]}))
    return p


VSIZE = 0x10000
VMAIN = 0x2400
VRING = 0x1500
MAP_TILES = 0x6000
SPR_TILES = 0x8000


def lcg(seed, n):
    """n pseudo-random bytes from seed."""
    out = []
    x = seed
    for _ in range(n):
        x = (x * 1103515245 + 12345) & 0x7FFFFFFF
        out.append(x >> 16 & 0xFF)
    return out


def fill(start, end, seed, step):
    """MOV HL, start; A = seed; [HL++] = A; A += step until HL = end."""
    code = [0xC5, start & 0xFF, start >> 8, 0xB0, seed]
    loop = len(code)
    code += [0x68, 0x91, 0x02, step, 0xD5, end & 0xFF, end >> 8]
    return code, loop


def vbuild(setup, sample, handlers, ram=(), fills=(), wait_count=None, after_wait=()):
    """A video program: handlers with raw extra code, RAM fills and bytes, register writes, then a sample loop."""
    img = bytearray([0xFF] * VSIZE)
    img[0x2100:0x2102] = b"MN"
    img[0x2102:0x2105] = bytes(jmp_long(0x2102, VMAIN))
    img[MAP_TILES:MAP_TILES + 0x800] = bytes(lcg(7, 0x800))
    img[SPR_TILES:SPR_TILES + 0x2000] = bytes(lcg(11, 0x2000))
    at = HANDLERS - 0x600
    for irq, extra in sorted(handlers.items()):
        slot = SLOT0 + 6 * (irq - 3)
        img[slot:slot + 3] = bytes(jmp_long(slot, at))
        reg, mask = ACT[irq]
        cnt = COUNTERS + 2 * irq
        code = writes([(reg, mask)]) + list(extra)
        code += [0xA0, 0xB8, cnt & 0xFF, cnt >> 8, 0x90, 0xBC, cnt & 0xFF, cnt >> 8, 0xA8, 0xF9]
        img[at:at + len(code)] = bytes(code)
        at += len(code)
    assert at <= VMAIN
    code = [0xB4, 0x20]
    for start, end, seed, step in fills:
        part, loop = fill(start, end, seed, step)
        base = VMAIN + len(code)
        code += part
        code += rel8(VMAIN + len(code), base + loop, 0xE7)
    for start, data in ram:
        code += [0xC5, start & 0xFF, start >> 8]
        for v in data:
            code += [0xB5, v, 0x91]
    code += writes(setup)
    if wait_count is not None:
        loop = VMAIN + len(code)
        code += [0x44, 0x8A, 0x32, wait_count]
        code += rel8(VMAIN + len(code), loop, 0xE7)
        code += writes(after_wait)
    code += [0x9F, 0x00, 0xC5, VRING & 0xFF, VRING >> 8]
    loop = VMAIN + len(code)
    for reg in sample:
        code += [0x44, reg, 0x68, 0x91]
    code += [0xD5, RING_END & 0xFF, RING_END >> 8]
    code += rel8(VMAIN + len(code), loop, 0xE4)
    code += [0xC5, VRING & 0xFF, VRING >> 8]
    code += rel8(VMAIN + len(code), loop, 0xF1)
    img[VMAIN:VMAIN + len(code)] = bytes(code)
    assert VMAIN + len(code) < MAP_TILES
    return bytes(img)


PRC_ENA = [(0x20, 0xFF), (0x21, 0xC0), (0x22, 0x00), (0x23, 0xC0)]
BASES = [(0x82, MAP_TILES & 0xFF), (0x83, MAP_TILES >> 8), (0x84, 0x00),
         (0x87, SPR_TILES & 0xFF), (0x88, SPR_TILES >> 8), (0x89, 0x00)]
FB_FILL = (0x1000, 0x1300, 0x13, 0x25)
MAP_FILL = (0x1360, 0x14E0, 0x00, 0x07)
LCD_ON = [(0xFE, 0x2F), (0xFE, 0xAF), (0xFE, 0x81), (0xFE, 0x30)]


def sprites(n, seed):
    """n sprite attribute blocks: positions over the whole virtual screen, every flag combination."""
    out = []
    r = lcg(seed, 4 * n)
    for i in range(n):
        out += [r[4 * i] & 0x7F, r[4 * i + 1] & 0x7F, r[4 * i + 2] & 0x7F, (r[4 * i + 3] & 0x07) | (0x08 if i % 5 else 0)]
    return out


def lcd_writes(page, col, data):
    """Page and column set, then data bytes."""
    return [(0xFE, 0xB0 | page), (0xFE, 0x10 | col >> 4), (0xFE, col & 0x0F)] + [(0xFF, d) for d in data]


def video_programs():
    """Every PRC and LCD program: name, clocks, builder arguments."""
    p = []
    for r in range(8):
        p.append((f"prc_copy_rate{r}", 1500000, dict(
            setup=PRC_ENA + LCD_ON + [(0x81, r << 1), (0x80, 0x08)], sample=[0x8A, 0x81, 0x27],
            handlers={0x03: [], 0x04: []}, fills=[FB_FILL])))
    for size, scrolls in ((0, ((0, 0), (0, 64), (5, 70))), (1, ((32, 32), (40, 0))), (2, ((96, 0), (97, 1))),
                          (3, ((96, 64), (3, 5)))):
        for sx, sy in scrolls:
            p.append((f"prc_map{size}_x{sx}_y{sy}", 600000, dict(
                setup=PRC_ENA + LCD_ON + BASES + [(0x80, 0x0A | size << 4), (0x86, sx), (0x85, sy), (0x81, 0x08)],
                sample=[0x8A, 0x85, 0x86], handlers={0x03: [], 0x04: []}, fills=[MAP_FILL])))
    p.append(("prc_map_invert", 600000, dict(
        setup=PRC_ENA + LCD_ON + BASES + [(0x80, 0x3B), (0x86, 7), (0x85, 9), (0x81, 0x08)], sample=[0x8A],
        handlers={0x03: [], 0x04: []}, fills=[MAP_FILL])))
    p.append(("prc_scroll_anim", 2500000, dict(
        setup=PRC_ENA + LCD_ON + BASES + [(0x80, 0x3A), (0x81, 0x08)], sample=[0x8A, 0x86],
        handlers={0x03: [], 0x04: [0x85, 0x86, 0x85, 0x85]}, fills=[MAP_FILL])))
    for seed in (1, 2, 3):
        p.append((f"prc_sprites{seed}", 600000, dict(
            setup=PRC_ENA + LCD_ON + BASES + [(0x80, 0x0C), (0x81, 0x08)], sample=[0x8A],
            handlers={0x03: [], 0x04: []}, fills=[FB_FILL], ram=[(0x1300, sprites(24, seed))])))
    p.append(("prc_map_sprites", 1500000, dict(
        setup=PRC_ENA + LCD_ON + BASES + [(0x80, 0x1F), (0x81, 0x0A), (0x86, 9)], sample=[0x8A, 0x81],
        handlers={0x03: [], 0x04: [0x85, 0x85]}, fills=[MAP_FILL], ram=[(0x1300, sprites(24, 9))])))
    p.append(("prc_render_no_copy", 600000, dict(
        setup=PRC_ENA + LCD_ON + BASES + [(0x80, 0x06), (0x81, 0x08)], sample=[0x8A],
        handlers={0x03: [], 0x04: []}, fills=[MAP_FILL, FB_FILL])))
    p.append(("prc_rate_change", 2000000, dict(
        setup=PRC_ENA + LCD_ON + [(0x81, 0x00), (0x80, 0x08)], sample=[0x8A, 0x81],
        handlers={0x03: [0xDD, 0x81, 0x0E], 0x04: [0xDD, 0x81, 0x02]}, fills=[FB_FILL])))
    p.append(("prc_enable_at_render_count", 600000, dict(
        setup=PRC_ENA + LCD_ON + BASES + [(0x81, 0x08)], sample=[0x8A], handlers={0x03: [], 0x04: []},
        fills=[MAP_FILL], wait_count=0x18, after_wait=[(0x80, 0x0A)])))
    p.append(("prc_enable_at_copy_count", 600000, dict(
        setup=PRC_ENA + LCD_ON + [(0x81, 0x08)], sample=[0x8A], handlers={0x03: [], 0x04: []},
        fills=[FB_FILL], wait_count=0x39, after_wait=[(0x80, 0x08)])))
    p.append(("prc_regs", 400000, dict(
        setup=[(r, 0xFF) for r in range(0x82, 0x90)] + [(0x80, 0x37), (0x81, 0xFF)],
        sample=list(range(0x80, 0x90)), handlers={})))
    data = lcg(5, 96 * 8)
    direct = LCD_ON[:]
    for page in range(8):
        direct += lcd_writes(page, 0, data[page * 96:page * 96 + 96])
    direct += lcd_writes(8, 0, [0xFF] * 4) + lcd_writes(2, 130, [0x11, 0x22, 0x33, 0x44])
    p.append(("lcd_direct", 600000, dict(setup=direct, sample=[0xFE, 0xFF], handlers={})))
    reads = LCD_ON + lcd_writes(1, 5, [0xA1, 0xB2, 0xC3, 0xD4]) + [(0xFE, 0xB1), (0xFE, 0x10), (0xFE, 0x05)]
    p.append(("lcd_reads", 400000, dict(setup=reads, sample=[0xFF, 0xFF, 0xFE], handlers={})))
    rmw = LCD_ON + lcd_writes(3, 16, [1, 2, 3, 4, 5]) + [(0xFE, 0xB3), (0xFE, 0x11), (0xFE, 0x00), (0xFE, 0xE0)]
    rmw += [(0xFE, 0x15), (0xFF, 0x99), (0xFF, 0x98), (0xFE, 0xEE), (0xFF, 0x77)]
    p.append(("lcd_rmw", 400000, dict(setup=rmw, sample=[0xFF, 0xFF], handlers={})))
    for name, cmds in (("start_line", [(0xFE, 0x55)]), ("scan_reverse", [(0xFE, 0xC8)]),
                       ("start_scan", [(0xFE, 0x4B), (0xFE, 0xC8)]), ("invert", [(0xFE, 0xA7)]),
                       ("all_on", [(0xFE, 0xA5)]), ("adc", [(0xFE, 0xA1)]), ("bias", [(0xFE, 0xA3)]),
                       ("display_off", [(0xFE, 0xAE)]), ("power_off", [(0xFE, 0x28)]),
                       ("reset", [(0xFE, 0xA1), (0xFE, 0xA7), (0xFE, 0x44), (0xFE, 0xE2)]),
                       ("indicator", [(0xFE, 0xB1), (0xFE, 0xAD), (0xFE, 0x02), (0xFE, 0x13), (0xFF, 0x5A)]),
                       ("volume_data_port", [(0xFE, 0x81), (0xFF, 0x0C)]),
                       ("volume_query", [(0xFE, 0x81)])):
        setup = PRC_ENA + LCD_ON + cmds + [(0x81, 0x08), (0x80, 0x08)]
        p.append((f"lcd_{name}", 600000, dict(setup=setup, sample=[0xFE, 0x8A], handlers={0x03: [], 0x04: []},
                                               fills=[FB_FILL])))
    p.append(("lcd_power_on_volume", 600000, dict(
        setup=PRC_ENA + [(0xFE, 0x2F), (0xFE, 0xAF), (0x81, 0x08), (0x80, 0x08)], sample=[0xFE, 0x8A],
        handlers={0x03: [], 0x04: []}, fills=[FB_FILL])))
    sweep = [0xDD, 0xFE, 0x81, 0xB8, (COUNTERS + 8) & 0xFF, (COUNTERS + 8) >> 8, 0x78, 0xFE]
    p.append(("lcd_contrast_sweep", 4000000, dict(
        setup=PRC_ENA + LCD_ON + [(0x81, 0x08), (0x80, 0x08)], sample=[0x8A], handlers={0x03: [], 0x04: sweep},
        fills=[FB_FILL])))
    blink = [0xB8, (COUNTERS + 8) & 0xFF, (COUNTERS + 8) >> 8, 0x22, 0x01, 0x2A, 0xA6, 0x78, 0xFE]
    p.append(("lcd_blend_grey", 2500000, dict(
        setup=PRC_ENA + LCD_ON + [(0x81, 0x08), (0x80, 0x08)], sample=[0x8A], handlers={0x03: [], 0x04: blink},
        fills=[FB_FILL])))
    return p


PSIZE = 0x8000
PMAIN = 0x3000
EVENTS = 0x7E00
DIR_BASE = 0x20
DATA_BASE = 0x20


class Bus:
    """A script of port accesses that bit-bangs the I2C bus (SDA bit 2, SCL bit 3) as a program would."""

    def __init__(self, dir_base=DIR_BASE, data_base=DATA_BASE):
        self.s = []
        self.dir_base = dir_base
        self.data_base = data_base
        self.scl = 1
        self.sda = 1
        self.out = 1
        self.s.append(("w", 0x61, self.data()))
        self.s.append(("w", 0x60, self.dirv()))

    def data(self):
        return self.data_base | self.scl << 3 | self.sda << 2

    def dirv(self):
        return self.dir_base | 0x08 | self.out << 2

    def lines(self, scl=None, sda=None):
        if scl is not None:
            self.scl = scl
        if sda is not None:
            self.sda = sda
        self.s.append(("w", 0x61, self.data()))

    def drive(self, out):
        if out != self.out:
            self.out = out
            self.s.append(("w", 0x60, self.dirv()))

    def read(self):
        self.s.append(("r", 0x61))

    def start(self):
        self.drive(1)
        if not self.sda:
            self.lines(sda=1)
        if not self.scl:
            self.lines(scl=1)
        self.lines(sda=0)
        self.lines(scl=0)

    def stop(self):
        self.drive(1)
        if self.scl:
            self.lines(scl=0)
        self.lines(sda=0)
        self.lines(scl=1)
        self.lines(sda=1)

    def bit(self, b):
        self.lines(sda=b)
        self.lines(scl=1)
        self.lines(scl=0)

    def send(self, byte, bits=8):
        self.drive(1)
        for i in range(7, 7 - bits, -1):
            self.bit(byte >> i & 1)
        if bits < 8:
            return
        self.drive(0)
        self.lines(scl=1)
        self.read()
        self.lines(scl=0)
        self.drive(1)

    def recv(self, ack):
        self.drive(0)
        for _ in range(8):
            self.lines(scl=1)
            self.read()
            self.lines(scl=0)
        self.drive(1)
        self.bit(0 if ack else 1)

    def write(self, addr, data, stop=True):
        self.start()
        for b in [0xA0, addr >> 8, addr & 0xFF] + list(data):
            self.send(b)
        if stop:
            self.stop()

    def poll(self, tries):
        for _ in range(tries):
            self.start()
            self.send(0xA0)
        self.stop()

    def random_read(self, addr, n):
        self.start()
        self.send(0xA0)
        self.send(addr >> 8)
        self.send(addr & 0xFF)
        self.current_read(n)

    def current_read(self, n):
        self.start()
        self.send(0xA1)
        for i in range(n):
            self.recv(i + 1 < n)
        self.stop()


def script_code(script):
    """The bytes of a script: MOV [N+reg], #value for a write, MOV A, [N+reg] for a read."""
    out = []
    for item in script:
        out += [0xDD, item[1], item[2]] if item[0] == "w" else [0x44, item[1]]
    return out


def pbuild(setup, script, sample, handlers, events=()):
    """A port program: setup writes, interrupts on, the script, the sample loop; events for the harness."""
    img = bytearray([0xFF] * PSIZE)
    img[0x2100:0x2102] = b"MN"
    img[0x2102:0x2105] = bytes(jmp_long(0x2102, PMAIN))
    at = HANDLERS
    for irq, extra in sorted(handlers.items()):
        slot = SLOT0 + 6 * (irq - 3)
        img[slot:slot + 3] = bytes(jmp_long(slot, at))
        reg, mask = ACT[irq]
        cnt = COUNTERS + 2 * irq
        code = writes([(reg, mask)] + extra)
        code += [0xA0, 0xB8, cnt & 0xFF, cnt >> 8, 0x90, 0xBC, cnt & 0xFF, cnt >> 8, 0xA8, 0xF9]
        img[at:at + len(code)] = bytes(code)
        at += len(code)
    assert at <= PMAIN
    code = [0xB4, 0x20] + writes(setup) + [0x9F, 0x00] + script_code(script)
    code += [0xC5, RING & 0xFF, RING >> 8]
    loop = PMAIN + len(code)
    for reg in sample:
        code += [0x44, reg, 0x68, 0x91]
    code += [0xD5, RING_END & 0xFF, RING_END >> 8]
    code += rel8(PMAIN + len(code), loop, 0xE4)
    code += [0xC5, RING & 0xFF, RING >> 8]
    code += rel8(PMAIN + len(code), loop, 0xF1)
    assert PMAIN + len(code) <= EVENTS, len(code)
    img[PMAIN:PMAIN + len(code)] = bytes(code)
    ev = bytearray(b"EV")
    for clock, kind, value in events:
        ev += bytes([clock & 0xFF, clock >> 8 & 0xFF, clock >> 16 & 0xFF, clock >> 24 & 0xFF, ord(kind), value])
    ev += bytes(6)
    assert EVENTS + len(ev) <= PSIZE
    img[EVENTS:EVENTS + len(ev)] = ev
    return bytes(img)


KEYS_IRQ = [(0x21, 0x0C), (0x25, 0xFF)]
SHOCK_IRQ = [(0x22, 0x03), (0x26, 0x40)]
KEY_SAMPLE = [0x52, 0x29, 0x2A]


def key_events(seed, n, start, span):
    """n key masks at pseudo-random clocks after start, every key and power among them."""
    r = lcg(seed, 3 * n)
    out = []
    t = start
    for i in range(n):
        t += 200 + (r[3 * i] << 8 | r[3 * i + 1]) % span
        out.append((t, "K", r[3 * i + 2]))
    return out + [(t + 5000, "K", 0)]


def port_programs():
    """Every port program: name, clocks, builder arguments."""
    p = []
    unknown = [0x44, 0x45, 0x46, 0x47, 0x50, 0x51, 0x54, 0x55, 0x62]
    regs = [(0x10, 0xFF), (0x52, 0x00)] + [(r, 0xFF) for r in unknown]
    after = [(0x10, 0x00)] + [(r, 0x5A) for r in unknown]
    script = [("r", r) for r in [0x10, 0x52, 0x60, 0x61] + unknown]
    script += [("w", r, v) for r, v in regs] + [("r", r) for r in [0x10, 0x52] + unknown]
    script += [("w", r, v) for r, v in after] + [("r", r) for r in [0x10] + unknown]
    p.append(("port_regs", 600000, dict(setup=[], script=script, sample=[0x10, 0x52, 0x60, 0x61, 0x62], handlers={})))
    script = [("w", 0x53, 0xFF), ("r", 0x53), ("r", 0x54), ("r", 0x55), ("r", 0x60), ("r", 0x61),
              ("w", 0x54, 0x5A), ("r", 0x54), ("r", 0x55), ("r", 0x60), ("w", 0x55, 0x33), ("r", 0x55), ("r", 0x60),
              ("w", 0x60, 0x32), ("r", 0x60)]
    p.append(("port_fallthrough", 600000, dict(setup=[], script=script, sample=[0x53, 0x54, 0x55, 0x60], handlers={})))
    script = []
    for d in (0x00, 0xFF, 0x0F, 0xF0, 0x55, 0xAA, 0x32, 0x13):
        for v in (0x00, 0xFF, 0x5A, 0xA5):
            script += [("w", 0x60, d), ("w", 0x61, v), ("r", 0x60), ("r", 0x61)]
    p.append(("port_dir_data", 600000, dict(setup=[], script=script, sample=[0x60, 0x61], handlers={})))
    t1 = timer_8(0x30, 0xAA, 0, 0x37, 0x52)
    ena = PRI_ALL + [(0x23, 0x3F)]
    p.append(("port_rumble", 900000, dict(setup=ena + t1 + [(0x60, 0x32), (0x61, 0x20)], script=[],
                                           sample=[0x61], handlers={0x07: [(0x61, 0x30)], 0x08: [(0x61, 0x20)]})))
    p.append(("port_rumble_dir", 900000, dict(setup=ena + t1 + [(0x60, 0x22), (0x61, 0x30)], script=[],
                                               sample=[0x60], handlers={0x07: [(0x60, 0x32)], 0x08: [(0x60, 0x22)]})))
    p.append(("port_ir_tx", 900000, dict(setup=ena + t1 + [(0x60, 0x22), (0x61, 0x20)], script=[],
                                          sample=[0x61], handlers={0x07: [(0x61, 0x22)], 0x08: [(0x61, 0x20)]})))
    p.append(("port_ir_tx_dir", 900000, dict(setup=ena + t1 + [(0x60, 0x20), (0x61, 0x22)], script=[],
                                              sample=[0x61], handlers={0x07: [(0x60, 0x22)], 0x08: [(0x60, 0x20)]})))
    p.append(("port_ir_disable", 900000, dict(setup=ena + t1 + [(0x60, 0x23), (0x61, 0x00)], script=[],
                                               sample=[0x61], handlers={0x07: [(0x61, 0x23)], 0x08: [(0x61, 0x01)]})))
    key_handlers = {n: [] for n in range(0x15, 0x1D)}
    p.append(("keys_scan", 1500000, dict(setup=[], script=[], sample=[0x52], handlers={},
                                         events=key_events(3, 60, 360000, 20000))))
    p.append(("keys_scan_fast", 600000, dict(setup=[], script=[], sample=[0x52], handlers={},
                                              events=key_events(4, 70, 360000, 2000))))
    p.append(("keys_irq", 1500000, dict(setup=KEYS_IRQ, script=[], sample=KEY_SAMPLE, handlers=key_handlers,
                                        events=key_events(5, 60, 360000, 20000))))
    p.append(("keys_irq_masked", 1500000, dict(setup=[(0x21, 0x0C), (0x25, 0xA5)], script=[], sample=KEY_SAMPLE,
                                               handlers=key_handlers, events=key_events(6, 60, 360000, 20000))))
    p.append(("keys_irq_off", 1500000, dict(setup=[(0x21, 0x00), (0x25, 0xFF)], script=[], sample=KEY_SAMPLE,
                                            handlers={}, events=key_events(7, 60, 360000, 20000))))
    p.append(("keys_flags_only", 1500000, dict(setup=[(0x25, 0x00)], script=[], sample=KEY_SAMPLE + [0x25],
                                               handlers={}, events=key_events(8, 40, 360000, 30000))))
    shocks = []
    t = 380000
    for w in lcg(9, 40):
        shocks += [(t, "Q", 1), (t + 100 + w * 40, "Q", 0)]
        t += 25000 + w * 50
    p.append(("shock_irq", 1800000, dict(setup=SHOCK_IRQ, script=[], sample=[0x2A, 0x52], handlers={0x10: []},
                                         events=shocks)))
    p.append(("shock_flag_only", 1800000, dict(setup=[(0x22, 0x03)], script=[], sample=[0x2A], handlers={},
                                               events=shocks)))
    mixed = sorted(shocks[:30] + key_events(10, 40, 360000, 25000))
    p.append(("keys_shock_mixed", 1500000, dict(setup=KEYS_IRQ + SHOCK_IRQ, script=[], sample=KEY_SAMPLE,
                                                handlers={**key_handlers, 0x10: []}, events=mixed)))
    data = lcg(21, 64)

    def ee(name, bus, clocks=1500000):
        p.append((name, clocks, dict(setup=[], script=bus.s, sample=[0x61], handlers={})))

    b = Bus()
    b.write(0x0123, [0x5A])
    b.poll(3)
    b.random_read(0x0122, 4)
    ee("ee_byte", b)
    b = Bus()
    b.write(0x0040, data[:32])
    b.poll(3)
    b.random_read(0x0038, 48)
    ee("ee_page", b)
    b = Bus()
    b.write(0x005C, data[:40])
    b.poll(3)
    b.random_read(0x0040, 64)
    ee("ee_page_wrap", b)
    b = Bus()
    b.write(0x1FFE, data[:2])
    b.poll(40)
    b.write(0x0000, data[2:4])
    b.poll(40)
    b.random_read(0x1FFC, 8)
    b.current_read(4)
    ee("ee_read_wrap", b, 2500000)
    b = Bus()
    b.write(0x0300, data[:8])
    b.poll(40)
    b.random_read(0x0302, 2)
    b.current_read(3)
    b.current_read(1)
    ee("ee_current_read", b, 2500000)
    b = Bus()
    b.write(0x0200, data[:4])
    b.poll(45)
    b.write(0x0210, data[4:6])
    b.random_read(0x0200, 2)
    b.poll(45)
    b.random_read(0x0200, 20)
    ee("ee_ack_poll", b, 2500000)
    b = Bus()
    b.start()
    b.send(0xA2)
    b.send(0x01)
    b.send(0x00)
    b.send(0x77)
    b.stop()
    b.start()
    b.send(0x50)
    b.send(0xA0)
    b.send(0x01)
    b.send(0x08)
    b.send(0x66)
    b.stop()
    b.poll(40)
    b.start()
    b.send(0xB1)
    b.recv(False)
    b.stop()
    b.random_read(0x0100, 12)
    ee("ee_nack", b, 2500000)
    b = Bus()
    b.write(0x0500, data[:4])
    b.poll(40)
    b.start()
    b.send(0xA0)
    b.send(0x05)
    b.send(0x00)
    b.start()
    b.send(0xA1)
    b.recv(False)
    for _ in range(3):
        b.drive(0)
        for _ in range(8):
            b.lines(scl=1)
            b.read()
            b.lines(scl=0)
        b.drive(1)
        b.bit(0)
    b.stop()
    ee("ee_read_nack_go_on", b, 2500000)
    b = Bus()
    b.start()
    b.send(0xA0, 4)
    b.stop()
    b.write(0x0600, data[:3], stop=False)
    b.send(0x99, 3)
    b.stop()
    b.poll(40)
    b.write(0x0610, data[3:5], stop=False)
    b.send(0x42, 5)
    b.start()
    b.send(0xA0)
    b.send(0x06)
    b.send(0x20)
    b.send(0x11)
    b.stop()
    b.poll(40)
    b.random_read(0x05FC, 40)
    ee("ee_mid_byte", b, 3000000)
    b = Bus()
    b.write(0x0700, data[:2], stop=False)
    b.lines(scl=0, sda=0)
    b.s.append(("w", 0x61, DATA_BASE | 0x0C))
    b.scl, b.sda = 1, 1
    b.poll(40)
    b.start()
    b.send(0xA0)
    b.send(0x07)
    b.send(0x00)
    b.s.append(("w", 0x61, DATA_BASE | 0x0C))
    b.s.append(("w", 0x61, DATA_BASE | 0x08))
    b.s.append(("w", 0x61, DATA_BASE))
    b.scl, b.sda = 0, 0
    b.send(0xA1)
    b.recv(True)
    b.recv(False)
    b.stop()
    b.random_read(0x0700, 4)
    ee("ee_both_lines", b, 2500000)
    b = Bus(dir_base=0x30, data_base=0x30)
    b.write(0x0800, data[:6])
    b.poll(40)
    b.random_read(0x0800, 6)
    ee("ee_with_rumble", b, 2500000)
    return p


def main():
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    lines = []
    for name, clocks, setup, sample, handlers in programs():
        (out / f"{name}.min").write_bytes(build(setup, sample, handlers))
        lines.append(f"{name} {clocks}\n")
    for name, clocks, args in video_programs():
        (out / f"{name}.min").write_bytes(vbuild(**args))
        lines.append(f"{name} {clocks} video\n")
    for name, clocks, setup, sample, handlers in sound_programs():
        (out / f"{name}.min").write_bytes(build(setup, sample, handlers))
        lines.append(f"{name} {clocks} sound\n")
    for name, clocks, args in port_programs():
        (out / f"{name}.min").write_bytes(pbuild(**args))
        lines.append(f"{name} {clocks} port\n")
    (out / "programs.txt").write_text("".join(lines))


if __name__ == "__main__":
    main()
