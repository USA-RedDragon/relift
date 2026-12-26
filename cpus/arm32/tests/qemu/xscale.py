"""Differential test of the XScale iWMMXt and DSP templates against qemu-arm.

Every iWMMXt encoding of `XSCALE_FORMS` (src/decode/generated.rs) gets
random cases, seeded by its name: the free bits of the form, random core
registers and flags, random wR0 to wR15 (with saturation-prone element
values), random wCSSF, wCASF and wCGR0 to wCGR3 (shift counts and
alignment offsets near the element sizes half the time), and a 64-byte
scratch area for WLDR and WSTR, whose cases cover every addressing mode
(offset, pre-indexed with writeback, post-indexed). The DSP instructions
MIA, MIAPH, MIAxy, MAR and MRA are the TMIA, TMIAPH, TMIAxy, TMCRR and
TMRRC encodings with wR0 (acc0 on the PXA27x); a quarter of those cases
use wR0. All cases of a run go into one static ARM program that loads the
state with WLDRD and WLDRW, stores the control registers back as they
stand before the instruction (so the cases do not depend on the control
register write rules, which TMCR and WLDRW cases test), runs the
instruction and writes the core registers, the CPSR, wR0 to wR15, the
control registers and the scratch bytes to stdout. The oracle is an
unmodified qemu-arm -cpu pxa270 (QEMU 8.2.10; newer releases dropped the
PXA CPUs), run as a black box: give its path in RELIFT_QEMU_PXA270. `cargo
run --example step -- --xscale` runs the same cases on the lifted IR. A
case the lifter finds UNDEFINED agrees when qemu stops on it too.

Where a public source fixes a rule and QEMU 8.2.10 does not follow it
(`QEMU_DEFECTS`: WANDN, the US and SS forms of WADD, WSUB and WPACK, WSAD,
TMIA and the LDC/STC forms with P, U and W all clear), a case that differs
from QEMU counts as a QEMU-defect case, not a diff, when the lifted result
equals this script's own model of the documented rule (`reference`)
everywhere QEMU's output is replaced. The summary line gives the cases,
the diffs and the QEMU-defect cases. WLDRW to wCID is not generated: QEMU
writes wCID, which the PXA27x defines as read-only, and the written value
would leak into later cases of the run.

Usage: RELIFT_QEMU_PXA270=PATH xscale.py [--cases N] [--only NAME,...]
[--negative] [--keep DIR]

`--negative` runs the negative control: the step side gets the instruction
with two operation bits flipped, so every class must show diffs.
Needs devkitARM (DEVKITARM, default /opt/devkitpro/devkitARM).
"""

import argparse
import os
import random
import re
import resource
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[4]
CRATE = ROOT / "cpus/arm32"
BASE = 0x10000
SCRATCH = BASE + 0x1000
POOL = BASE + 0x1100
SAVE = BASE + 0x1200
SLOT = BASE + 0x2000
ARM_INSN = SLOT + 4
ARM_NEXT = SLOT + 8
CASES = BASE + 0x3000
CASE_SIZE = 296
OUT_SIZE = 28 + 64 + 128 + 32 + 64
SLOTS = 74
CPSR_MASK = 0xF8000000
WC_NUMBERS = [0, 1, 2, 3, 8, 9, 10, 11]

LOADSTORE = re.compile(r"^W(LD|ST)R")


def forms():
    text = (CRATE / "src/decode/generated.rs").read_text()
    body = text.split("pub(crate) static XSCALE_FORMS")[1].split("];")[0]
    out = {}
    for m in re.finditer(r"Encoding::(\w+),\s*(0x[0-9a-f]+),\s*(0x[0-9a-f]+),\s*(true|false),\s*\"(\w+)\"", body):
        if m.group(5) == "__DecodeA32_SysASIMDFP" and re.match(r"^(W|T)[A-Z]", m.group(1)):
            out[m.group(1)] = (int(m.group(2), 16), int(m.group(3), 16))
    return out


def nib(w, at):
    return (w >> at) & 0xF


def setnib(w, at, v):
    return (w & ~(0xF << at)) | (v << at)


def element_value(rng):
    v = 0
    for i in range(8):
        b = rng.getrandbits(8)
        if rng.random() < 0.3:
            b = rng.choice([0x00, 0x7F, 0x80, 0xFF, 0x01, 0xFE])
        v |= b << (8 * i)
    return v


class Case:
    def __init__(self, name, word, rng):
        self.name = name
        self.word = word
        self.regs = [rng.getrandbits(32) for _ in range(15)]
        self.flags = rng.getrandbits(5) << 27
        self.wr = [element_value(rng) for _ in range(16)]
        near = rng.random() < 0.5
        cgr = [rng.randrange(72) if near else rng.getrandbits(32) for _ in range(4)]
        self.wc = [rng.getrandbits(32) & 0xF, rng.getrandbits(8), rng.getrandbits(32)] + cgr
        self.scratch = bytes(rng.getrandbits(8) for _ in range(64))


def not15(w, at, rng):
    while nib(w, at) == 15:
        w = setnib(w, at, rng.randrange(15))
    return w


def make_case(name, form, rng):
    mask, value = form
    w = (rng.getrandbits(32) & ~mask) | (value & mask)
    if mask >> 28 != 0xF:
        w = (w & 0x0FFFFFFF) | (rng.choice([0xE] * 6 + list(range(15))) << 28)
    c = Case(name, w, rng)
    if name in ("TMCRR_A1", "TMRRC_A1"):
        w = not15(not15(w, 12, rng), 16, rng)
        while name == "TMRRC_A1" and nib(w, 12) == nib(w, 16):
            w = setnib(w, 12, rng.randrange(15))
        if rng.random() < 0.25:
            w = setnib(w, 0, 0)
    elif name.startswith("TMIA"):
        w = not15(not15(w, 0, rng), 12, rng)
        if rng.random() < 0.25:
            w &= ~(0xF << 5)
    elif name in ("TMCR_A1", "TMRC_A1"):
        w = setnib(w, 16, rng.choice(WC_NUMBERS))
        if name == "TMCR_A1":
            w = not15(w, 12, rng)
    elif name in ("TBCST_A1", "TINSR_A1", "TEXTRM_A1", "TMOVMSK_A1"):
        w = not15(w, 12, rng)
    elif name in ("WSRA_A1", "WSLL_A1", "WSRL_A1", "WROR_A1"):
        if w >> 8 & 1:
            w = setnib(w, 0, rng.choice([8, 9, 10, 11]))
        elif rng.random() < 0.5:
            c.wr[nib(w, 0)] = rng.randrange(72)
    elif LOADSTORE.search(name):
        w = loadstore(name, c, w, rng)
    c.word = w
    return c


def loadstore(name, c, w, rng):
    size = {"B": 1, "H": 2, "W": 4, "D": 8}[name[4]]
    if rng.random() < 0.9:
        while (w >> 24 & 1) == 0 and (w >> 21 & 1) == 0:
            w ^= 1 << rng.choice([24, 21])
    n = rng.randrange(15)
    w = setnib(w, 16, n)
    if name.endswith("WC_A1"):
        w = setnib(w, 12, rng.choice(WC_NUMBERS[1:] if name.startswith("WLDR") else WC_NUMBERS))
    scale = 1 if size < 4 else 4
    imm = rng.randrange(0, 16 // scale) * (size if size < 4 else 1)
    imm = min(imm, 255)
    w = (w & ~0xFF) | imm
    c.regs[n] = SCRATCH + 32
    return w


def negative(c):
    return c.word ^ (1 << 20 | 1 << 22)


def assemble(cases, work):
    tc = Path(os.environ.get("DEVKITARM", "/opt/devkitpro/devkitARM")) / "bin"
    data = bytearray()
    for c in cases:
        data += struct.pack("<2I", c.word, c.flags)
        data += struct.pack("<16I", *(c.regs + [SLOT]))
        data += b"".join(struct.pack("<Q", v) for v in c.wr)
        data += struct.pack("<7I", *c.wc)
        data += c.scratch + b"\0" * 4
    (work / "cases.bin").write_bytes(bytes(data))
    asm = DRIVER.format(
        base=BASE, scratch=SCRATCH, pool=POOL, save=SAVE, slot=SLOT, cases=CASES, n=len(cases), size=CASE_SIZE,
        armi=ARM_INSN,
    )
    (work / "drv.s").write_text(asm)
    subprocess.run([tc / "arm-none-eabi-as", "-mcpu=iwmmxt", "-o", "drv.o", "drv.s"], check=True, cwd=work)
    subprocess.run(
        [tc / "arm-none-eabi-ld", "-z", "max-page-size=4096", f"-Ttext={BASE:#x}", "-e", "_start", "-o", "drv.elf", "drv.o"],
        check=True,
        cwd=work,
    )


DRIVER = r"""
    .arm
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
    add r0, r4, #228
    ldr r1, ={scratch}
    mov r2, #16
1:  ldr r3, [r0], #4
    str r3, [r1], #4
    subs r2, r2, #1
    bne 1b
    add r0, r4, #72
    wldrd wr0, [r0], #8
    wldrd wr1, [r0], #8
    wldrd wr2, [r0], #8
    wldrd wr3, [r0], #8
    wldrd wr4, [r0], #8
    wldrd wr5, [r0], #8
    wldrd wr6, [r0], #8
    wldrd wr7, [r0], #8
    wldrd wr8, [r0], #8
    wldrd wr9, [r0], #8
    wldrd wr10, [r0], #8
    wldrd wr11, [r0], #8
    wldrd wr12, [r0], #8
    wldrd wr13, [r0], #8
    wldrd wr14, [r0], #8
    wldrd wr15, [r0], #8
    wldrw wcon, [r0], #4
    wldrw wcssf, [r0], #4
    wldrw wcasf, [r0], #4
    wldrw wcgr0, [r0], #4
    wldrw wcgr1, [r0], #4
    wldrw wcgr2, [r0], #4
    wldrw wcgr3, [r0], #4
    ldr r0, =pre
    wstrw wcon, [r0, #0]
    wstrw wcssf, [r0, #4]
    wstrw wcasf, [r0, #8]
    wstrw wcgr0, [r0, #12]
    wstrw wcgr1, [r0, #16]
    wstrw wcgr2, [r0, #20]
    wstrw wcgr3, [r0, #24]
    ldr r0, [r4, #4]
    msr cpsr_f, r0
    add r0, r4, #8
    ldmia r0, {{r0-r15}}
dump:
    ldr r0, =save + 64
    wstrd wr0, [r0], #8
    wstrd wr1, [r0], #8
    wstrd wr2, [r0], #8
    wstrd wr3, [r0], #8
    wstrd wr4, [r0], #8
    wstrd wr5, [r0], #8
    wstrd wr6, [r0], #8
    wstrd wr7, [r0], #8
    wstrd wr8, [r0], #8
    wstrd wr9, [r0], #8
    wstrd wr10, [r0], #8
    wstrd wr11, [r0], #8
    wstrd wr12, [r0], #8
    wstrd wr13, [r0], #8
    wstrd wr14, [r0], #8
    wstrd wr15, [r0], #8
    wstrw wcid, [r0], #4
    wstrw wcon, [r0], #4
    wstrw wcssf, [r0], #4
    wstrw wcasf, [r0], #4
    wstrw wcgr0, [r0], #4
    wstrw wcgr1, [r0], #4
    wstrw wcgr2, [r0], #4
    wstrw wcgr3, [r0], #4
    mov r0, #1
    ldr r1, =pre
    mov r2, #28
    mov r7, #4
    svc #0
    mov r0, #1
    ldr r1, =save
    mov r2, #224
    mov r7, #4
    svc #0
    mov r0, #1
    ldr r1, ={scratch}
    mov r2, #64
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
    .org {pool} - {base}
    .incbin "pool.bin"
    .org {save} - {base}
save:
    .space 224
pre:
    .space 28
    .balign 8
cur:
    .space 8
    .org {slot} - {base}
    mov r0, r0
    mov r0, r0
    b after
after:
    str r0, save
    mrs r0, cpsr
    str r0, save + 60
    ldr r0, =save + 4
    stmia r0, {{r1-r14}}
    ldr pc, =dump
    .ltorg
    .org {cases} - {base}
case_tab:
    .incbin "cases.bin"
"""


def run_qemu(qemu, work):
    p = subprocess.run(
        [qemu, "-cpu", "pxa270", "drv.elf"],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        cwd=work,
        preexec_fn=lambda: resource.setrlimit(resource.RLIMIT_CORE, (0, 0)),
    )
    out = p.stdout
    got = []
    for i in range(len(out) // OUT_SIZE):
        rec = out[OUT_SIZE * i : OUT_SIZE * (i + 1)]
        pre = list(struct.unpack("<7I", rec[:28]))
        post = rec[28:]
        vals = struct.unpack("<16I", post[:64])
        wr = list(struct.unpack("<16Q", post[64:192]))
        wc = list(struct.unpack("<8I", post[192:224]))
        got.append((pre, list(vals[:15]), vals[15], wr, wc, post[224:288]))
    return got, p.returncode, p.stderr.decode(errors="replace")


def step_lines(cases, pres, pool, neg):
    lines = []
    for c, pre in zip(cases, pres):
        f = c.flags
        slots = [0] * SLOTS
        slots[:15] = c.regs
        slots[15:19] = [f >> 31 & 1, f >> 30 & 1, f >> 29 & 1, f >> 28 & 1]
        slots[20] = 0x10
        slots[23] = f & 0x0FFFFF00
        slots[51:67] = c.wr
        slots[67:74] = pre if pre is not None else c.wc
        word = negative(c) if neg else c.word
        parts = ["0", f"{word:x}", "0", f"{ARM_INSN:x}", f"{SCRATCH:x}", f"{POOL:x}"]
        parts += [f"{v:x}" for v in slots]
        parts += [c.scratch.hex(), pool.hex()]
        lines.append(" ".join(parts))
    return lines


def run_step(lines):
    p = subprocess.run(
        ["cargo", "run", "-q", "--locked", "-p", "relift-cpu-arm32", "--example", "step", "--", "--xscale"],
        input="\n".join(lines) + "\n",
        stdout=subprocess.PIPE,
        text=True,
        cwd=ROOT,
        check=True,
    )
    return p.stdout.splitlines()


WC_NAMES = ["wcon", "wcssf", "wcasf", "wcgr0", "wcgr1", "wcgr2", "wcgr3"]


def nz_fields(r, esize):
    f = 0
    for e in range(64 // esize):
        x = (r >> (e * esize)) & ((1 << esize) - 1)
        k = (e + 1) * esize // 8 - 1
        f |= ((x >> (esize - 1) & 1) << 3 | (x == 0) << 2) << (4 * k)
    return f


def sat(v, bits, unsigned):
    lo, hi = (0, (1 << bits) - 1) if unsigned else (-(1 << (bits - 1)), (1 << (bits - 1)) - 1)
    return (min(max(v, lo), hi) & ((1 << bits) - 1), v < lo or v > hi)


def sx(x, bits):
    return x - (1 << bits) if x >> (bits - 1) & 1 else x


QEMU_DEFECTS = {
    "WANDN_A1": "DUI0204 table 6-3: WZERO is a form of WANDN, so WANDN is AND NOT",
    "WADD_A1": "DUI0204 chapter 6 and 4.6.1: the US and SS forms saturate",
    "WSUB_A1": "DUI0204 chapter 6 and 4.6.1: the US and SS forms saturate",
    "WPACK_A1": "DUI0204 table 6-2 (WPACKHUS): the US and SS forms saturate",
    "WSAD_A1": "PXA27x manual 1.2.1.2: a sum of absolute differences",
    "TMIA_A1": "DUI0204 4.5.11: MIA multiplies 32 by 32 bits",
    "PUW0": "sail-arm LDC/STC decode: P, U and W all clear is UNDEFINED",
}


def reference(c, q):
    """The documented result of a QEMU-defect case as replacements of
    QEMU's output: {"wr": (d, v), "wcasf": v, "wcssf": v}, or "undef"."""
    w = c.word
    name = c.name
    if LOADSTORE.search(name) and not (w >> 24 & 1) and not (w >> 23 & 1) and not (w >> 21 & 1):
        return "undef"
    if w >> 28 != 0xE and name != "WLDRWC_A1" and name != "WSTRWC_A1":
        f = c.flags
        n, z, cc, v = f >> 31 & 1, f >> 30 & 1, f >> 29 & 1, f >> 28 & 1
        cond = w >> 28
        passed = [z, not z, cc, not cc, n, not n, v, not v, cc and not z, not cc or z,
                  n == v, n != v, not z and n == v, z or n != v, True][cond]
        if not passed:
            return None
    pre = q[0]
    d, rn, rm = w >> 12 & 15, w >> 16 & 15, w & 15
    a, b = c.wr[rn], c.wr[rm]
    out = {}
    if name == "WANDN_A1":
        r = a & ~b & (2**64 - 1)
        out = {"wr": (d, r), "wcasf": nz_fields(r, 64)}
    elif name in ("WADD_A1", "WSUB_A1"):
        size, st = w >> 22 & 3, w >> 20 & 3
        if st == 0 or size == 3 or st == 2:
            return None
        es = 8 << size
        r = 0
        sats = 0
        for e in range(64 // es):
            x, y = (a >> (e * es)) & ((1 << es) - 1), (b >> (e * es)) & ((1 << es) - 1)
            if st == 3:
                x, y = sx(x, es), sx(y, es)
            t = x - y if name == "WSUB_A1" else x + y
            v_, q_ = sat(t, es, st == 1)
            r |= v_ << (e * es)
            if q_:
                sats |= 1 << ((e + 1) * es // 8 - 1)
        out = {"wr": (d, r), "wcasf": nz_fields(r, es), "wcssf": pre[1] | sats}
    elif name == "WPACK_A1":
        size, u = w >> 22 & 3, w >> 21 & 1
        if size == 0:
            return None
        es = 8 << size
        half = es // 2
        cnt = 64 // es
        r = 0
        sats = 0
        for e in range(2 * cnt):
            src = a if e < cnt else b
            i = e if e < cnt else e - cnt
            v_, q_ = sat(sx((src >> (i * es)) & ((1 << es) - 1), es), half, u == 0)
            r |= v_ << (e * half)
            if q_:
                sats |= 1 << ((e + 1) * half // 8 - 1)
        out = {"wr": (d, r), "wcasf": nz_fields(r, half), "wcssf": pre[1] | sats}
    elif name == "WSAD_A1":
        es = 16 if w >> 22 & 1 else 8
        acc = 0 if w >> 20 & 1 else c.wr[d] & 0xFFFFFFFF
        t = acc + sum(abs(((a >> (e * es)) & ((1 << es) - 1)) - ((b >> (e * es)) & ((1 << es) - 1))) for e in range(64 // es))
        out = {"wr": (d, t & 0xFFFFFFFF)}
    elif name == "TMIA_A1":
        rs = w >> 12 & 15
        d = w >> 5 & 15
        rmm = w & 15
        p_ = sx(c.regs[rmm], 32) * sx(c.regs[rs], 32)
        out = {"wr": (d, (c.wr[d] + p_) & (2**64 - 1))}
    else:
        return None
    return out


def defect_key(c):
    w = c.word
    if LOADSTORE.search(c.name) and not (w >> 24 & 1) and not (w >> 23 & 1) and not (w >> 21 & 1):
        return "PUW0"
    return c.name if c.name in QEMU_DEFECTS else None


def patched(q, ref):
    pre, regs, cpsr, wr, wc, qs = q
    wr = list(wr)
    wc = list(wc)
    if "wr" in ref:
        wr[ref["wr"][0]] = ref["wr"][1]
    if "wcasf" in ref:
        wc[3] = ref["wcasf"]
    if "wcssf" in ref:
        wc[2] = ref["wcssf"]
    return (pre, regs, cpsr, wr, wc, qs)


def compare(c, q, s):
    if q is None:
        if s.startswith("err ") and "UNDEFINED" in s:
            return None
        return "qemu did not reach the dump: " + s
    if not s.startswith("ok "):
        return s
    t = s.split()
    nxt = int(t[1], 16)
    vals = [int(x, 16) for x in t[2 : 2 + SLOTS]]
    scratch = bytes.fromhex(t[2 + SLOTS])
    if nxt != ARM_NEXT:
        return f"next {nxt:#x} want {ARM_NEXT:#x}"
    _, regs, cpsr, wr, wc, qs = q
    for i in range(15):
        if regs[i] != vals[i]:
            return f"r{i} step {vals[i]:#x} qemu {regs[i]:#x}"
    scpsr = vals[15] << 31 | vals[16] << 30 | vals[17] << 29 | vals[18] << 28 | vals[23]
    if (scpsr ^ cpsr) & CPSR_MASK:
        return f"cpsr step {scpsr & CPSR_MASK:#x} qemu {cpsr & CPSR_MASK:#x}"
    for i in range(16):
        if wr[i] != vals[51 + i]:
            return f"wr{i} step {vals[51 + i]:#x} qemu {wr[i]:#x}"
    for i in range(7):
        if wc[1 + i] != vals[67 + i]:
            return f"{WC_NAMES[i]} step {vals[67 + i]:#x} qemu {wc[1 + i]:#x}"
    if scratch != qs:
        return "scratch differs"
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cases", type=int, default=64)
    ap.add_argument("--only", default="")
    ap.add_argument("--negative", action="store_true")
    ap.add_argument("--keep")
    ap.add_argument("--seed", default="xscale")
    a = ap.parse_args()
    qemu = os.environ.get("RELIFT_QEMU_PXA270")
    if not qemu:
        print("RELIFT_QEMU_PXA270 is not set: skipped", file=sys.stderr)
        return 77
    fs = forms()
    only = set(a.only.split(",")) if a.only else None
    names = [n for n in fs if only is None or n in only]
    cases = []
    for n in names:
        rng = random.Random(f"{a.seed}:{n}")
        cases += [make_case(n, fs[n], rng) for _ in range(a.cases)]
    pool = bytes(random.Random(f"{a.seed}:pool").getrandbits(8) for _ in range(192))
    work = Path(a.keep) if a.keep else Path(tempfile.mkdtemp(prefix="xscale-qemu-"))
    work.mkdir(parents=True, exist_ok=True)
    (work / "pool.bin").write_bytes(pool)
    todo = list(cases)
    done = []
    wcid = None
    while todo:
        assemble(todo, work)
        got, _, _ = run_qemu(qemu, work)
        for c, q in zip(todo, got):
            done.append((c, q))
            wcid = q[4][0]
        if len(got) < len(todo):
            done.append((todo[len(got)], None))
            todo = todo[len(got) + 1 :]
        else:
            todo = []
    pres = [q[0] if q else None for _, q in done]
    step = run_step(step_lines([c for c, _ in done], pres, pool, a.negative))
    results = {}
    for (c, q), s in zip(done, step):
        r = results.setdefault(c.name, [0, 0, [], 0])
        r[0] += 1
        why = compare(c, q, s)
        if why and not a.negative and q is not None and defect_key(c):
            ref = reference(c, q)
            if ref == "undef":
                if s.startswith("err ") and "UNDEFINED" in s:
                    r[3] += 1
                    why = None
            elif ref:
                after = compare(c, patched(q, ref), s)
                if after is None:
                    r[3] += 1
                    why = None
                else:
                    why = "after the documented rule: " + after
        if why:
            r[1] += 1
            if len(r[2]) < 3:
                r[2].append(f"{c.word:08x}: {why}")
    total = sum(r[1] for r in results.values())
    defects = sum(r[3] for r in results.values())
    for n in names:
        r = results.get(n, [0, 0, [], 0])
        print(f"{n}\t{r[0]}\t{r[1]}\t{r[3]}" + ("\t" + " | ".join(r[2]) if r[2] else ""))
    head = f"total\t{sum(r[0] for r in results.values())}\t{total}\t{defects}\tseed {a.seed}"
    print(head + (f"\twcid {wcid:#x}" if wcid is not None else ""))
    if a.negative:
        clean = [n for n in names if results.get(n, [0, 0])[1] == 0]
        print(f"negative control: {len(names) - len(clean)} of {len(names)} classes show diffs; clean: {clean}")
        return 0
    return 1 if total else 0


if __name__ == "__main__":
    sys.exit(main())
