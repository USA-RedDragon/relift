"""Differential test of the ARMv7 Advanced SIMD templates against qemu-arm.

Every Advanced SIMD encoding of `V7_FORMS` (src/decode/generated.rs), in
A32 and in Thumb state, gets random words seeded by its name; qemu-arm
-cpu cortex-a9 runs them and `cargo run --example step -- --v7` runs the
same words on the lifted IR, from the same state: r0 to r14, the flags,
D0 to D31, FPSCR and 128 bytes of scratch memory. D registers are drawn
from floating-point specials (NaNs, infinities, zeros, denormals, the
integer limits) and random bits; FPSCR has random rounding, FZ, DN and AHP
bits and cumulative bits, QC included. The element and structure loads
and stores get their base register field pointed at the middle of the
scratch memory (32-byte aligned, room for the 32 bytes the largest form
moves) and an index register of a few bytes, which only moves the base
by post-increment. Register fields are made even
where a Q form needs it, most of the time. The comparison covers r0 to
r14, NZCV, D0 to D31, FPSCR and the scratch bytes. A word the lifter
finds UNDEFINED agrees when qemu raises SIGILL on it (the driver catches
the signal and goes on); a case the lifter refuses as UNPREDICTABLE is
counted apart, and so is a word of an encoding outside `V7_FORMS` that
qemu runs (a random word the form's pattern lets through).

Usage: v7_neon.py [--cases N] [--only NAME,...] [--negative] [--keep DIR]

`--negative` runs the negative control: the step side gets the word with
two operation bits flipped. Needs qemu-arm and devkitARM (DEVKITARM,
default /opt/devkitpro/devkitARM).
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
SCRATCH_SIZE = 128
AT = SCRATCH + 32
POOL = BASE + 0x1100
SAVE = BASE + 0x1200
ALTSTACK = BASE + 0x4000
SLOT = BASE + 0x2000
ARM_INSN = SLOT + 4
ARM_NEXT = SLOT + 8
THUMB_INSN = SLOT + 0x24
CASES = BASE + 0x8000
CASE_SIZE = 20 + 64 + 256 + SCRATCH_SIZE
OUT_SIZE = 64 + 256 + 4 + SCRATCH_SIZE
SLOTS = 85
D0 = 51
FPSCR_CTRL = 83
FPSCR_STAT = 84
CTRL_MASK = 0x07F70000
STAT_MASK = 0xF800009F
STOPPED = 0xFFFFFFFF

VFP = set("""VLDM_A1 VLDM_A2 VSTM_A1 VSTM_A2 VLDR_A1 VSTR_A1 VMRS_A1 VMSR_A1 VMOV_s_A1 VMOV_rs_A1 VMOV_sr_A1
VMOV_r_A2 VCVT_iv_A1 VCVT_ds_A1 VCMP_A1 VCMP_A2 VABS_A2 VNEG_A2 VSQRT_A1 VADD_f_A2 VSUB_f_A2 VMUL_f_A2
VNMLA_A1 VNMLA_A2 VMLA_f_A2 VDIV_A1 VMOV_i_A2 VCVT_xv_A1 VCVT_xv_T1 VABS_T2 VADD_f_T2 VCMP_T1 VCMP_T2
VCVT_ds_T1 VCVT_iv_T1 VDIV_T1 VLDM_T1 VLDM_T2 VLDR_T1 VMLA_f_T2 VMOV_i_T2 VMOV_rs_T1 VMOV_r_T2
VMOV_sr_T1 VMOV_s_T1 VMRS_T1 VMSR_T1 VMUL_f_T2 VNEG_T2 VNMLA_T1 VNMLA_T2 VSQRT_T1 VSTM_T1 VSTM_T2
VSTR_T1 VSUB_f_T2 VMOV_d_T1 VMOV_ss_T1""".split())

F32 = [
    0x00000000, 0x80000000, 0x7F800000, 0xFF800000, 0x7FC00000, 0xFFC00000, 0x7F800001, 0xFFA00000,
    0x00000001, 0x807FFFFF, 0x00800000, 0x7F7FFFFF, 0x3F800000, 0xBF800000, 0x4F000000, 0xCF000000,
    0x3F000000, 0x7FFFFFFF, 0x80000001, 0x0000FFFF, 0xFFFF0000, 0x00007FFF, 0x00008000,
]

ELEMENTS = re.compile(r"^V(LD|ST)[1-4]_")


def forms():
    text = (CRATE / "src/decode/generated.rs").read_text()
    body = text.split("pub(crate) static V7_FORMS")[1].split("];")[0]
    out = {}
    pat = r"Encoding::(\w+),\s*(0x[0-9a-f]+),\s*(0x[0-9a-f]+),\s*(true|false),\s*\"(\w+)\""
    for m in re.finditer(pat, body):
        if m.group(1).startswith("V") and m.group(1) not in VFP:
            out[m.group(1)] = (int(m.group(2), 16), int(m.group(3), 16), m.group(4) == "true", m.group(5))
    return out


def dword(rng):
    r = rng.random()
    if r < 0.4:
        return rng.choice(F32) | rng.choice(F32) << 32
    if r < 0.5:
        return rng.choice([0, 0xFFFFFFFFFFFFFFFF, 0x8000000000000000, 0x7FFFFFFFFFFFFFFF, 0x0080008000800080])
    return rng.getrandbits(64)


class Case:
    def __init__(self, name, thumb, word, rng):
        self.name = name
        self.thumb = thumb
        self.word = word
        self.regs = [rng.getrandbits(32) for _ in range(15)]
        self.flags = rng.getrandbits(4) << 28
        self.d = [dword(rng) for _ in range(32)]
        mode = rng.randrange(4) << 22 | rng.getrandbits(1) << 24 | rng.getrandbits(1) << 25 | rng.getrandbits(1) << 26
        cum = rng.getrandbits(5) | rng.getrandbits(1) << 7 | rng.getrandbits(1) << 27 if rng.random() < 0.3 else 0
        self.fpscr = mode | cum | rng.getrandbits(4) << 28
        self.scratch = bytes(rng.getrandbits(8) for _ in range(SCRATCH_SIZE))


def even_regs(name, w, thumb, rng):
    if ELEMENTS.match(name) or rng.random() < 0.25:
        return w
    for at in (12, 16, 0):
        w &= ~(1 << at)
    return w


def make_case(name, form, rng):
    mask, value, thumb, group = form
    w = (rng.getrandbits(32) & ~mask) | (value & mask)
    if not thumb and (mask >> 28 != 0xF or value >> 28 == 0xE):
        w = (w & 0x0FFFFFFF) | (rng.choice([0xE] * 4 + list(range(15))) << 28)
    w = even_regs(name, w, thumb, rng)
    c = Case(name, thumb, w, rng)
    if ELEMENTS.match(name):
        n = rng.randrange(13)
        lo = w & 0xF
        while lo == n:
            n = rng.randrange(13)
        w = (w & ~(0xF << 16)) | n << 16
        c.word = w
        c.regs[n] = AT
        if lo not in (13, 15):
            c.regs[lo] = rng.choice([0, 8, 16, -8 & 0xFFFFFFFF])
    if name.startswith(("VDUP_r", "VMOV_rs", "VMOV_sr", "VMOV_d", "VMOV_ss")):
        for at in (12, 16):
            while (w >> at) & 0xF in (13, 15):
                w = (w & ~(0xF << at)) | rng.randrange(13) << at
        c.word = w
    return c


def slot_word(c):
    if c.thumb:
        return (c.word >> 16) | (c.word & 0xFFFF) << 16
    return c.word


def negative(c):
    return c.word ^ (1 << 8 | 1 << 21)


def assemble(cases, work):
    tc = Path(os.environ.get("DEVKITARM", "/opt/devkitpro/devkitARM")) / "bin"
    data = bytearray()
    for c in cases:
        entry = (THUMB_INSN | 1) if c.thumb else SLOT
        data += struct.pack("<5I", int(c.thumb), slot_word(c), c.flags, c.fpscr, 0)
        data += struct.pack("<16I", *(c.regs + [entry]))
        data += struct.pack("<32Q", *c.d) + c.scratch
    (work / "cases.bin").write_bytes(bytes(data))
    asm = DRIVER.format(base=BASE, scratch=SCRATCH, save=SAVE, slot=SLOT, cases=CASES, n=len(cases),
                        size=CASE_SIZE, words=SCRATCH_SIZE // 4, ssize=SCRATCH_SIZE, armi=ARM_INSN, thi=THUMB_INSN, alt=ALTSTACK, outsize=OUT_SIZE)
    (work / "drv.s").write_text(asm)
    subprocess.run([tc / "arm-none-eabi-as", "-mcpu=cortex-a9", "-mfpu=neon", "-o", "drv.o", "drv.s"], check=True,
                   cwd=work)
    subprocess.run([tc / "arm-none-eabi-ld", "-z", "max-page-size=4096", f"-Ttext={BASE:#x}", "-e", "_start", "-o",
                    "drv.elf", "drv.o"], check=True, cwd=work)


DRIVER = r"""
    .syntax unified
    .arm
    .fpu neon
    .text
    .global _start
_start:
    ldr r0, ={base}
    ldr r1, =0x10000
    mov r2, #7
    mov r7, #125
    svc #0
    ldr r0, =altss
    mov r1, #0
    mov r7, #186
    svc #0
    mov r6, #4
    bl trap
    mov r6, #7
    bl trap
    mov r6, #11
    bl trap
    ldr r4, =case_tab
    ldr r5, =({n})
loop:
    cmp r5, #0
    beq done
    ldr r0, =cur
    str r4, [r0]
    str r5, [r0, #4]
    ldr r1, [r4, #4]
    ldr r0, [r4]
    cmp r0, #0
    ldreq r2, ={armi}
    ldrne r2, ={thi}
    str r1, [r2]
    add r0, r4, #84
    vldmia r0!, {{d0-d15}}
    vldmia r0!, {{d16-d31}}
    ldr r1, ={scratch}
    mov r2, #{words}
1:  ldr r3, [r0], #4
    str r3, [r1], #4
    subs r2, r2, #1
    bne 1b
    ldr r0, [r4, #12]
    vmsr fpscr, r0
    ldr r0, [r4, #8]
    msr cpsr_f, r0
    add r0, r4, #20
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
trap:
    mov r0, r6
    ldr r1, =act
    mov r2, #0
    mov r3, #8
    mov r7, #174
    svc #0
    bx lr
stopped:
    ldr r0, =save
    ldr r1, ={stop}
    str r1, [r0, #60]
    b dump
    .ltorg
    .align 2
altss:
    .word {alt}
    .word 0
    .word 0x2000
act:
    .word stopped
    .word 0x48000000
    .word 0
    .word 0
    .word 0
    .org {scratch} - {base}
    .space {ssize}
    .org {save} - {base}
save:
    .space {outsize}
cur:
    .space 8
    .org {slot} - {base}
    mov r0, r0
    mov r0, r0
    b after
    .org {slot} - {base} + 0x20
    .thumb
    nop
    nop
    nop
    nop
    bx pc
    nop
    .arm
    b after
after:
    str r0, save
    ldr r0, =save + 4
    stmia r0, {{r1-r14}}
    mrs r0, cpsr
    str r0, save + 60
    ldr r0, =save + 64
    vstmia r0!, {{d0-d15}}
    vstmia r0!, {{d16-d31}}
    vmrs r1, fpscr
    str r1, [r0], #4
    mov r1, #0
    vmsr fpscr, r1
    ldr r1, ={scratch}
    mov r2, #{words}
1:  ldr r3, [r1], #4
    str r3, [r0], #4
    subs r2, r2, #1
    bne 1b
    ldr pc, =dump
    .ltorg
    .org {alt} - {base}
    .space 0x2000
    .org {cases} - {base}
case_tab:
    .incbin "cases.bin"
""".replace("{stop}", str(STOPPED))


def run_qemu(work):
    try:
        p = subprocess.run(["qemu-arm", "-cpu", "cortex-a9", "drv.elf"], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           cwd=work, preexec_fn=lambda: resource.setrlimit(resource.RLIMIT_CORE, (0, 0)), timeout=60)
        out = p.stdout
    except subprocess.TimeoutExpired as e:
        out = e.stdout or b""
    got = []
    for i in range(len(out) // OUT_SIZE):
        rec = out[OUT_SIZE * i: OUT_SIZE * (i + 1)]
        vals = struct.unpack("<16I", rec[:64])
        if vals[15] == STOPPED:
            got.append(None)
            continue
        d = struct.unpack("<32Q", rec[64:320])
        fpscr = struct.unpack("<I", rec[320:324])[0]
        got.append((list(vals[:15]), vals[15], list(d), fpscr, rec[324:324 + SCRATCH_SIZE]))
    return got


def step_lines(cases, pool, neg):
    lines = []
    for c in cases:
        slots = [0] * SLOTS
        slots[:15] = c.regs
        f = c.flags
        slots[15:19] = [f >> 31 & 1, f >> 30 & 1, f >> 29 & 1, f >> 28 & 1]
        slots[19] = int(c.thumb)
        slots[20] = 0x10
        for i in range(32):
            slots[D0 + i] = c.d[i]
        slots[FPSCR_CTRL] = c.fpscr & CTRL_MASK
        slots[FPSCR_STAT] = c.fpscr & STAT_MASK
        word = negative(c) if neg else c.word
        if c.thumb:
            word = (word >> 16) | (word & 0xFFFF) << 16
        pc = THUMB_INSN if c.thumb else ARM_INSN
        parts = [f"{int(c.thumb):x}", f"{word:x}", "0", f"{pc:x}", f"{SCRATCH:x}", f"{POOL:x}"]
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
        return None if undefined else f"qemu stopped; step {s[:60]}"
    if undefined and not c.thumb and c.word >> 28 not in (0xE, 0xF) and q[0] == c.regs:
        return None
    if not s.startswith("ok "):
        return s
    t = s.split()
    nxt = int(t[1], 16)
    vals = [int(x, 16) for x in t[2: 2 + SLOTS]]
    scratch = bytes.fromhex(t[2 + SLOTS])
    want = THUMB_INSN + 4 if c.thumb else ARM_NEXT
    if nxt != want:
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
    ap.add_argument("--cases", type=int, default=32)
    ap.add_argument("--only", default="")
    ap.add_argument("--negative", action="store_true")
    ap.add_argument("--keep")
    a = ap.parse_args()
    fs = forms()
    only = set(a.only.split(",")) if a.only else None
    names = [n for n in fs if only is None or n in only]
    cases = []
    for n in names:
        rng = random.Random(f"v7-neon:{n}")
        cases += [make_case(n, fs[n], rng) for _ in range(a.cases)]
    pool = bytes(random.Random("v7-neon:pool").getrandbits(8) for _ in range(192))
    work = Path(a.keep) if a.keep else Path(tempfile.mkdtemp(prefix="v7-neon-"))
    work.mkdir(parents=True, exist_ok=True)
    done = []
    hung = {}
    todo = list(cases)
    while todo:
        part = todo[:500]
        assemble(part, work)
        got = run_qemu(work)
        done += list(zip(part, got))
        if len(got) < len(part):
            bad = part[len(got)]
            hung[bad.name] = hung.get(bad.name, 0) + 1
            print(f"qemu stopped at {bad.name} {bad.word:08x}", file=sys.stderr)
            todo = todo[len(got) + 1:]
        else:
            todo = todo[len(part):]
    step = run_step(step_lines([c for c, _ in done], pool, a.negative))
    results = {}
    unpredictable = 0
    other = []
    for (c, q), s in zip(done, step):
        if "is UNPREDICTABLE" in s:
            unpredictable += 1
            continue
        if "is unallocated" in s and q is not None:
            other.append(f"{c.name}:{c.word:08x}")
            continue
        r = results.setdefault(c.name, [0, 0, []])
        r[0] += 1
        why = compare(c, q, s)
        if why:
            r[1] += 1
            if len(r[2]) < 3:
                r[2].append(f"{c.word:08x} fpscr={c.fpscr:08x}: {why}")
    groups = {"A32": [0, 0, 0], "T32": [0, 0, 0]}
    for n in names:
        r = results.get(n, [0, 0, []])
        g = groups["T32" if fs[n][2] else "A32"]
        g[0] += 1
        g[1] += r[0]
        g[2] += r[1]
        print(f"{n}\t{r[0]}\t{r[1]}" + ("\t" + " | ".join(r[2]) if r[2] else ""))
    for g, (f, n, d) in groups.items():
        print(f"group NEON {g}\tforms {f}\tcases {n}\tdiffs {d}")
    total = sum(r[1] for r in results.values())
    print(f"total\t{sum(r[0] for r in results.values())}\t{total}\tunpredictable {unpredictable}\thung {hung}")
    print(f"other encodings (no V7 form, qemu runs them): {len(other)} {other}")
    if a.negative:
        clean = [n for n in names if results.get(n, [0, 0])[1] == 0]
        print(f"negative control: {len(names) - len(clean)} of {len(names)} classes show diffs; clean: {clean}")
        return 0
    return 1 if total or hung else 0


if __name__ == "__main__":
    sys.exit(main())