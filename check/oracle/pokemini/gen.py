"""Writes the synthetic Pokemon Mini timer and interrupt programs the oracle runs.

Each program is a homebrew-style cartridge image: the header marker, a reset
slot that jumps to its main code and one 6-byte slot per interrupt that jumps
to its handler. Main sets the register page to $20, writes its setup
registers, enables interrupts and then reads its sample registers into a RAM
ring for ever. Each handler clears its own flag, makes its extra register
writes, counts itself in RAM and returns.

    python3 -I gen.py OUT_DIR

writes OUT_DIR/<name>.min for every program and OUT_DIR/programs.txt with
one "name clocks" line each.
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


def main():
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    lines = []
    for name, clocks, setup, sample, handlers in programs():
        (out / f"{name}.min").write_bytes(build(setup, sample, handlers))
        lines.append(f"{name} {clocks}\n")
    (out / "programs.txt").write_text("".join(lines))


if __name__ == "__main__":
    main()
