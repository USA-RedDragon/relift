"""Differential test of the ARMv7 VFPv3 templates against qemu-arm.

Every VFP class runs seeded cases on qemu-arm -cpu cortex-a9 (VFPv3-D32)
and on the lifted IR (`cargo run --example step -- --v7`), with the same
state: r0 to r14, the flags, D0 to D31 and FPSCR, and 64 bytes of scratch
memory. Operands are drawn from NaNs (quiet and signaling, both signs),
infinities, zeros of both signs, denormals, the smallest and largest
normal numbers, values near the integer limits and random bits; FPSCR
has every rounding mode, flush-to-zero and default-NaN on and off, and
random cumulative bits. The comparison covers r0 to r14, NZCV, every D
register, FPSCR (mode and cumulative bits) and the scratch bytes. A
vector class runs with FPSCR.LEN and STRIDE set (the Cortex-A9 has the
short vectors), its registers in D0 to D15 and S0 to S31 as in
`v6k_vfp.py`, whose notes on qemu's vector bugs apply. The VFP system
registers other than FPSCR are UNDEFINED in user mode: those cases agree
when both sides stop. The fixed-point VCVT classes draw every size, signedness and fraction
count. Diffs are counted per class.

Usage: v7_vfp.py [--cases N] [--only NAME,...] [--negative] [--keep DIR]

`--negative` runs the negative control: the step side gets the
instruction with one operation bit flipped, so every class must show
diffs. Needs qemu-arm and devkitARM (DEVKITARM, default
/opt/devkitpro/devkitARM).
"""

import argparse
import os
import random
import resource
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[4]
BASE = 0x10000
SCRATCH = BASE + 0x1000
POOL = BASE + 0x1100
SAVE = BASE + 0x1200
SLOT = BASE + 0x2000
ARM_INSN = SLOT + 4
ARM_NEXT = SLOT + 8
CASES = BASE + 0x3000
CASE_SIZE = 16 + 64 + 256 + 64
OUT_SIZE = 64 + 256 + 4 + 64
SLOTS = 85
D0 = 51
FPSCR_CTRL = 83
FPSCR_STAT = 84
CTRL_MASK = 0x07F70000
STAT_MASK = 0xF800009F

F32 = [
    0x00000000, 0x80000000, 0x7F800000, 0xFF800000, 0x7FC00000, 0xFFC00000,
    0x7F800001, 0xFFA00000, 0x7FBFFFFF, 0x00000001, 0x807FFFFF, 0x00400000,
    0x00800000, 0x80800000, 0x7F7FFFFF, 0xFF7FFFFF, 0x3F800000, 0xBF800000,
    0x3F000000, 0x4F000000, 0xCF000000, 0x4F800000, 0x4EFFFFFF, 0x3FC00000,
    0x40200000, 0xBFC00000, 0x34000000, 0x0C000000,
]
F64 = [
    0x0000000000000000, 0x8000000000000000, 0x7FF0000000000000, 0xFFF0000000000000,
    0x7FF8000000000000, 0xFFF8000000000001, 0x7FF0000000000001, 0xFFF4000000000000,
    0x0000000000000001, 0x800FFFFFFFFFFFFF, 0x0008000000000000, 0x0010000000000000,
    0x7FEFFFFFFFFFFFFF, 0xFFEFFFFFFFFFFFFF, 0x3FF0000000000000, 0xBFF0000000000000,
    0x3FE0000000000000, 0x41E0000000000000, 0xC1E0000000000000, 0x41EFFFFFFFE00000,
    0x41DFFFFFFFC00000, 0x3FF8000000000000, 0x36A0000000000000, 0x3810000000000000,
    0x380FFFFFFFFFFFFF, 0x47EFFFFFE0000000, 0x47EFFFFFF0000000, 0x41F0000000000000,
]
I32 = [0, 1, 0xFFFFFFFF, 0x7FFFFFFF, 0x80000000, 0x01000001, 0xFFFFFF7F, 0x00FFFFFF]


def f32(rng):
    r = rng.random()
    if r < 0.4:
        return rng.choice(F32)
    if r < 0.55:
        return rng.getrandbits(23) | (rng.getrandbits(1) << 31)
    if r < 0.75:
        return (rng.getrandbits(9) << 23 | rng.getrandbits(23)) & 0xFFFFFFFF
    e = rng.randrange(100, 160)
    return rng.getrandbits(1) << 31 | e << 23 | rng.getrandbits(23)


def f64(rng):
    r = rng.random()
    if r < 0.4:
        return rng.choice(F64)
    if r < 0.5:
        return f32_as_f64_exactish(rng)
    if r < 0.6:
        return rng.getrandbits(52) | (rng.getrandbits(1) << 63)
    if r < 0.75:
        return rng.getrandbits(64)
    e = rng.randrange(1000, 1080)
    return rng.getrandbits(1) << 63 | e << 52 | rng.getrandbits(52)


def f32_as_f64_exactish(rng):
    e = rng.choice([1023 - 126, 1023 - 127, 1023 - 140, 1023 - 149, 1023 - 150, 1023 + 127, 1023 + 128])
    return rng.getrandbits(1) << 63 | e << 52 | rng.getrandbits(52)


class Case:
    def __init__(self, name, word, rng):
        self.name = name
        self.word = word
        self.regs = [rng.getrandbits(32) for _ in range(15)]
        self.flags = rng.getrandbits(4) << 28
        self.d = [0] * 32
        for i in range(32):
            if rng.random() < 0.5:
                self.d[i] = f64(rng)
            else:
                self.d[i] = f32(rng) | f32(rng) << 32
        mode = rng.randrange(4) << 22 | rng.getrandbits(1) << 24 | rng.getrandbits(1) << 25
        cum = rng.getrandbits(5) | rng.getrandbits(1) << 7 if rng.random() < 0.3 else 0
        self.fpscr = mode | cum | rng.getrandbits(4) << 28
        self.scratch = bytes(rng.getrandbits(8) for _ in range(64))


def sreg(w, at, extra_at):
    """Single register number of the field at `at` with its low bit at `extra_at`."""
    return (w >> at & 0xF) << 1 | (w >> extra_at & 1)


def dreg(w, at, extra_at):
    return (w >> extra_at & 1) << 4 | (w >> at & 0xF)


def setreg(w, n, at, extra_at, single):
    if single:
        hi, lo = n >> 1, n & 1
    else:
        hi, lo = n & 0xF, n >> 4
    w &= ~(0xF << at) & ~(1 << extra_at)
    return w | hi << at | lo << extra_at


COND = 0xE << 28


def dp(opbits, sz, rng, two=False):
    """A VFP data-processing word: `opbits` the fixed bits (p q r s, opc),
    random registers in D0-D15 / S0-S31."""
    w = COND | opbits | 0xA00 | sz << 8
    single = sz == 0
    for at, ex in ((12, 22), (16, 7), (0, 5)):
        if two and at == 16:
            continue
        n = rng.randrange(32)
        w = setreg(w, n, at, ex, single)
    return w & 0xFFFFFFFF


def arith(op):
    """VADD (opbits 0x0E300000), etc., with N and M bits free."""
    return op


DP3 = {
    "VMLA": 0x0E000000,
    "VMLS": 0x0E000040,
    "VNMLS": 0x0E100000,
    "VNMLA": 0x0E100040,
    "VMUL": 0x0E200000,
    "VNMUL": 0x0E200040,
    "VADD": 0x0E300000,
    "VSUB": 0x0E300040,
    "VDIV": 0x0E800000,
}
DP2 = {
    "VMOV": 0x0EB00040,
    "VABS": 0x0EB000C0,
    "VNEG": 0x0EB10040,
    "VSQRT": 0x0EB100C0,
    "VCMP": 0x0EB40040,
    "VCMPE": 0x0EB400C0,
    "VCMPZ": 0x0EB50040,
    "VCMPEZ": 0x0EB500C0,
    "VCVTDS": 0x0EB700C0,
    "VCVTFU": 0x0EB80040,
    "VCVTFS": 0x0EB800C0,
    "VCVTRU": 0x0EBC0040,
    "VCVTU": 0x0EBC00C0,
    "VCVTRS": 0x0EBD0040,
    "VCVTS": 0x0EBD00C0,
}
VECTOR = {"VMLA", "VMLS", "VNMLS", "VNMLA", "VMUL", "VNMUL", "VADD", "VSUB", "VDIV", "VMOV", "VABS", "VNEG", "VSQRT"}


def two_op(name, sz, rng):
    w = COND | DP2[name] | 0xA00 | sz << 8
    single = sz == 0
    d_single = single
    m_single = single
    if name == "VCVTDS":
        d_single = not single
    if name.startswith("VCVTF"):
        m_single = True
    if name in ("VCVTRU", "VCVTU", "VCVTRS", "VCVTS"):
        d_single = True
    nd = rng.randrange(32)
    w = setreg(w, nd, 12, 22, d_single)
    if not name.endswith("Z"):
        nm = rng.randrange(32)
        w = setreg(w, nm, 0, 5, m_single)
    return w


def make_word(name, rng):
    sz = rng.randrange(2) if name not in ("VMOVSR", "VMOVRS") else 0
    if name in DP3:
        return dp(DP3[name], sz, rng)
    if name in DP2:
        return two_op(name, sz, rng)
    raise KeyError(name)


def classes():
    out = []
    for n in list(DP3) + list(DP2):
        out.append(n)
        if n in VECTOR:
            out.append(n + ".V")
    out += ["VMOV.SR", "VMOV.RS", "VMOV.RRS", "VMOV.SRR", "VMOV.RRD", "VMOV.DRR", "VMOV.DR", "VMOV.RD",
            "VLDR", "VSTR", "VLDM", "VSTM", "VMRS", "VMSR", "VMRS.NZCV"] + list(SYSREG) + list(FIXED)
    return out


SYSREG = {"VMRS.FPSID": 0, "VMRS.MVFR1": 6, "VMRS.MVFR0": 7, "VMRS.FPEXC": 8}
FIXED = ["VCVT.TOFIX", "VCVT.FROMFIX"]


def fixed_case(name, c, rng):
    op = 1 if name == "VCVT.TOFIX" else 0
    sf = rng.choice([2, 3])
    U = rng.getrandbits(1)
    sx = rng.getrandbits(1)
    size = 32 if sx else 16
    fbits = rng.choice([1, size, rng.randrange(1, size + 1)])
    imm = size - fbits
    w = COND | 0x0EBA0A40 | op << 18 | U << 16 | sf << 8 | sx << 7 | (imm & 1) << 5 | imm >> 1
    single = sf == 2
    d = rng.randrange(32)
    if not op and rng.random() < 0.5:
        if single:
            c.d[d >> 1] = (c.d[d >> 1] & ~(0xFFFFFFFF << 32 * (d & 1))) | rng.choice(I32) << 32 * (d & 1)
        else:
            c.d[d] = rng.choice(I32) | rng.getrandbits(32) << 32
    return setreg(w, d, 12, 22, single)


def mem_case(name, c, rng):
    n = rng.randrange(13)
    c.regs[n] = SCRATCH + 32
    single = rng.random() < 0.5
    if name in ("VLDR", "VSTR"):
        L = 1 if name == "VLDR" else 0
        U = rng.getrandbits(1)
        imm = rng.randrange(8 if single else 7)
        w = COND | 0x0D000000 | U << 23 | L << 20 | n << 16 | (0xA00 if single else 0xB00) | imm
        d = rng.randrange(32)
        return setreg(w, d, 12, 22, single)
    L = 1 if name == "VLDM" else 0
    mode = rng.choice(["ia", "iaw", "dbw"])
    P, U, W = {"ia": (0, 1, 0), "iaw": (0, 1, 1), "dbw": (1, 0, 1)}[mode]
    if single:
        cnt = rng.randrange(1, 5)
        d = rng.randrange(0, 33 - cnt)
        imm = cnt
    else:
        cnt = rng.randrange(1, 5)
        d = rng.randrange(0, 33 - cnt)
        imm = 2 * cnt
    w = COND | 0x0C000000 | P << 24 | U << 23 | W << 21 | L << 20 | n << 16 | (0xA00 if single else 0xB00) | imm
    return setreg(w, d, 12, 22, single)


def xfer_case(name, c, rng):
    t = rng.randrange(15)
    t2 = rng.randrange(15)
    while t2 == t:
        t2 = rng.randrange(15)
    if name in ("VMOV.SR", "VMOV.RS"):
        op = 1 if name == "VMOV.SR" else 0
        n = rng.randrange(32)
        return COND | 0x0E000A10 | op << 20 | (n >> 1) << 16 | t << 12 | (n & 1) << 7
    if name in ("VMOV.RRS", "VMOV.SRR"):
        op = 1 if name == "VMOV.SRR" else 0
        m = rng.randrange(31)
        return COND | 0x0C400A10 | op << 20 | t2 << 16 | t << 12 | (m & 1) << 5 | m >> 1
    if name in ("VMOV.RRD", "VMOV.DRR"):
        op = 1 if name == "VMOV.DRR" else 0
        m = rng.randrange(32)
        return COND | 0x0C400B10 | (m >> 4) << 5 | op << 20 | t2 << 16 | t << 12 | (m & 0xF)
    if name in ("VMOV.DR", "VMOV.RD"):
        op = 1 if name == "VMOV.DR" else 0
        d = rng.randrange(32)
        h = rng.getrandbits(1)
        return COND | 0x0E000B10 | op << 20 | h << 21 | (d & 0xF) << 16 | (d >> 4) << 7 | t << 12
    if name == "VMRS":
        return COND | 0x0EF10A10 | t << 12
    if name == "VMRS.NZCV":
        return COND | 0x0EF1FA10
    if name in SYSREG:
        return COND | 0x0EF00A10 | SYSREG[name] << 16 | t << 12
    if name == "VMSR":
        c.regs[t] = rng.getrandbits(32) & ~(1 << 26)
        return COND | 0x0EE10A10 | t << 12
    raise KeyError(name)


def make_case(name, rng):
    base = name.split(".")[0] if name.endswith(".V") else name
    c = Case(name, 0, rng)
    if name.endswith(".V"):
        w = make_word(base, rng)
        if w >> 8 & 1:
            for at, ex in ((12, 22), (16, 7), (0, 5)):
                w &= ~(1 << ex)
        single = (w >> 8 & 1) == 0
        bank = 8 if single else 4
        stride = 1 if single else rng.choice([1, 2])
        if not single and base in DP2:
            w = setreg(w, rng.randrange(4), 0, 5, False)
        lmax = bank // stride
        length = rng.randrange(1, lmax + 1)
        c.fpscr = c.fpscr & ~0x00370000 | (length - 1) << 16 | (3 << 20 if stride == 2 else 0)
        c.word = w
    elif base in DP3 or base in DP2:
        c.word = make_word(base, rng)
    elif base in FIXED:
        c.word = fixed_case(base, c, rng)
    elif base in ("VLDR", "VSTR", "VLDM", "VSTM"):
        c.word = mem_case(base, c, rng)
    else:
        c.word = xfer_case(base, c, rng)
    if rng.random() < 0.15:
        c.word = (c.word & 0x0FFFFFFF) | rng.randrange(14) << 28
    return c


def negative(c):
    w = c.word
    kind = w >> 8 & 0xE
    if kind == 0xA and w >> 24 & 0xF == 0xE and not w >> 4 & 1:
        return w ^ (1 << 6) if (w >> 23 & 1) == 0 or (w >> 16 & 0xF) in (0, 1, 4, 5) else w ^ (1 << 16)
    return w ^ (1 << 23) if w >> 25 & 7 == 6 else w ^ (1 << 20)


def assemble(cases, work):
    tc = Path(os.environ.get("DEVKITARM", "/opt/devkitpro/devkitARM")) / "bin"
    data = bytearray()
    for c in cases:
        data += struct.pack("<4I", c.word, c.flags, c.fpscr, 0)
        data += struct.pack("<16I", *(c.regs + [SLOT]))
        data += struct.pack("<32Q", *c.d) + c.scratch
    (work / "cases.bin").write_bytes(bytes(data))
    asm = DRIVER.format(base=BASE, scratch=SCRATCH, pool=POOL, save=SAVE, slot=SLOT, cases=CASES, n=len(cases),
                        size=CASE_SIZE, armi=ARM_INSN)
    (work / "drv.s").write_text(asm)
    subprocess.run([tc / "arm-none-eabi-as", "-mcpu=cortex-a9", "-mfpu=vfpv3", "-o", "drv.o", "drv.s"], check=True,
                   cwd=work)
    subprocess.run([tc / "arm-none-eabi-ld", "-z", "max-page-size=4096", f"-Ttext={BASE:#x}", "-e", "_start", "-o",
                    "drv.elf", "drv.o"], check=True, cwd=work)


DRIVER = r"""
    .syntax unified
    .arm
    .fpu vfpv3
    .text
    .global _start
_start:
    ldr r0, ={base}
    ldr r1, =0x10000
    mov r2, #7
    mov r7, #125
    svc #0
    ldr r4, =case_tab
    ldr r5, =({n})
loop:
    cmp r5, #0
    beq done
    ldr r0, =cur
    str r4, [r0]
    str r5, [r0, #4]
    ldr r1, [r4]
    ldr r2, ={armi}
    str r1, [r2]
    add r0, r4, #80
    vldmia r0, {{d0-d15}}
    add r0, r4, #208
    vldmia r0, {{d16-d31}}
    add r0, r4, #336
    ldr r1, ={scratch}
    mov r2, #16
1:  ldr r3, [r0], #4
    str r3, [r1], #4
    subs r2, r2, #1
    bne 1b
    ldr r0, [r4, #8]
    vmsr fpscr, r0
    ldr r0, [r4, #4]
    msr cpsr_f, r0
    add r0, r4, #16
    ldmia r0, {{r0-r15}}
dump:
    mov r0, #1
    ldr r1, =save
    ldr r2, ={outsize}
    mov r7, #4
    svc #0
    ldr r0, =cur
    ldr r4, [r0]
    ldr r5, [r0, #4]
    add r4, r4, #{size}
    sub r5, r5, #1
    b loop
done:
    mov r0, #0
    mov r7, #1
    svc #0
    .ltorg
    .org {scratch} - {base}
    .space 64
    .org {save} - {base}
save:
    .space 64 + 256 + 4 + 64
cur:
    .space 8
    .org {slot} - {base}
    mov r0, r0
    mov r0, r0
    b after
after:
    str r0, save
    ldr r0, =save + 4
    stmia r0, {{r1-r14}}
    mrs r0, cpsr
    str r0, save + 60
    ldr r0, =save + 64
    vstmia r0!, {{d0-d15}}
    vstmia r0, {{d16-d31}}
    vmrs r1, fpscr
    ldr r0, =save + 320
    str r1, [r0]
    mov r1, #0
    vmsr fpscr, r1
    ldr r0, ={scratch}
    ldr r1, =save + 324
    mov r2, #16
1:  ldr r3, [r0], #4
    str r3, [r1], #4
    subs r2, r2, #1
    bne 1b
    ldr pc, =dump
    .ltorg
    .org {cases} - {base}
case_tab:
    .incbin "cases.bin"
""".replace("{outsize}", str(OUT_SIZE))


def run_qemu(work):
    p = subprocess.run(["qemu-arm", "-cpu", "cortex-a9", "drv.elf"], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                       cwd=work, preexec_fn=lambda: resource.setrlimit(resource.RLIMIT_CORE, (0, 0)))
    out = p.stdout
    got = []
    for i in range(len(out) // OUT_SIZE):
        rec = out[OUT_SIZE * i: OUT_SIZE * (i + 1)]
        vals = struct.unpack("<16I", rec[:64])
        d = struct.unpack("<32Q", rec[64:320])
        fpscr = struct.unpack("<I", rec[320:324])[0]
        got.append((list(vals[:15]), vals[15], list(d), fpscr, rec[324:388]))
    return got


def step_lines(cases, pool, neg):
    lines = []
    for c in cases:
        slots = [0] * SLOTS
        slots[:15] = c.regs
        f = c.flags
        slots[15:19] = [f >> 31 & 1, f >> 30 & 1, f >> 29 & 1, f >> 28 & 1]
        slots[20] = 0x10
        for i in range(32):
            slots[D0 + i] = c.d[i]
        slots[FPSCR_CTRL] = c.fpscr & CTRL_MASK
        slots[FPSCR_STAT] = c.fpscr & STAT_MASK
        word = negative(c) if neg else c.word
        parts = ["0", f"{word:x}", "0", f"{ARM_INSN:x}", f"{SCRATCH:x}", f"{POOL:x}"]
        parts += [f"{v:x}" for v in slots]
        parts += [c.scratch.hex(), pool.hex()]
        lines.append(" ".join(parts))
    return lines


def run_step(lines):
    p = subprocess.run(["cargo", "run", "-q", "--locked", "-p", "relift-cpu-arm32", "--example", "step", "--", "--v7"],
                       input="\n".join(lines) + "\n", stdout=subprocess.PIPE, text=True, cwd=ROOT, check=True)
    return p.stdout.splitlines()


def compare(c, q, s):
    undefined = "is UNDEFINED" in s or "is unallocated" in s
    if q is None:
        return None if undefined else "qemu did not reach the dump"
    if undefined and c.word >> 28 != 0xE and q[0] == c.regs:
        return None
    if not s.startswith("ok "):
        return s
    t = s.split()
    nxt = int(t[1], 16)
    vals = [int(x, 16) for x in t[2: 2 + SLOTS]]
    scratch = bytes.fromhex(t[2 + SLOTS])
    if nxt != ARM_NEXT:
        return f"next {nxt:#x}"
    regs, cpsr, d, fpscr, qs = q
    for i in range(15):
        if regs[i] != vals[i]:
            return f"r{i} step {vals[i]:#x} qemu {regs[i]:#x}"
    sf = vals[15] << 31 | vals[16] << 30 | vals[17] << 29 | vals[18] << 28
    if (sf ^ cpsr) & 0xF0000000:
        return f"nzcv step {sf >> 28:x} qemu {cpsr >> 28:x}"
    for i in range(32):
        if d[i] != vals[D0 + i]:
            return f"d{i} step {vals[D0 + i]:#018x} qemu {d[i]:#018x}"
    sfp = vals[FPSCR_CTRL] | vals[FPSCR_STAT]
    if sfp != fpscr:
        return f"fpscr step {sfp:#010x} qemu {fpscr:#010x}"
    if scratch != qs:
        return "scratch differs"
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cases", type=int, default=256)
    ap.add_argument("--only", default="")
    ap.add_argument("--negative", action="store_true")
    ap.add_argument("--keep")
    a = ap.parse_args()
    only = set(a.only.split(",")) if a.only else None
    names = [n for n in classes() if only is None or n in only]
    cases = []
    for n in names:
        rng = random.Random(f"v7-vfp:{n}")
        cases += [make_case(n, rng) for _ in range(a.cases)]
    pool = bytes(random.Random("v7-vfp:pool").getrandbits(8) for _ in range(192))
    work = Path(a.keep) if a.keep else Path(tempfile.mkdtemp(prefix="v7-vfp-"))
    work.mkdir(parents=True, exist_ok=True)
    todo = list(cases)
    done = []
    while todo:
        assemble(todo, work)
        got = run_qemu(work)
        done += list(zip(todo, got))
        if len(got) < len(todo):
            done.append((todo[len(got)], None))
            todo = todo[len(got) + 1:]
        else:
            todo = []
    step = run_step(step_lines([c for c, _ in done], pool, a.negative))
    results = {}
    for (c, q), s in zip(done, step):
        r = results.setdefault(c.name, [0, 0, []])
        r[0] += 1
        why = compare(c, q, s)
        if why:
            r[1] += 1
            if len(r[2]) < 3:
                r[2].append(f"{c.word:08x} fpscr={c.fpscr:08x}: {why}")
    total = sum(r[1] for r in results.values())
    for n in names:
        r = results.get(n, [0, 0, []])
        print(f"{n}\t{r[0]}\t{r[1]}" + ("\t" + " | ".join(r[2]) if r[2] else ""))
    print(f"total\t{sum(r[0] for r in results.values())}\t{total}")
    if a.negative:
        clean = [n for n in names if results.get(n, [0, 0])[1] == 0]
        print(f"negative control: {len(names) - len(clean)} of {len(names)} classes show diffs; clean: {clean}")
        return 0
    return 1 if total else 0


if __name__ == "__main__":
    sys.exit(main())
