"""Differential test of the ARMv7 templates against qemu-arm.

The ARMv7 A32 additions and every 32-bit and new 16-bit Thumb encoding of
`V7_FORMS` (src/decode/generated.rs) that runs in user mode and does not
branch or access memory get random cases, seeded by their name, as in
`v6k.py`. Half of the Thumb cases run as the one instruction of an IT
block with a random condition (the IT instruction ahead of it in the
slot), which checks the condition and the flag rule of 16-bit forms in an
IT block. qemu-arm -cpu cortex-a9 runs the program; `cargo run --example
step -- --v7` runs the same cases on the lifted IR. A case the lifter
refuses as UNPREDICTABLE is counted apart, and one it finds UNDEFINED
agrees when qemu stops on it too, or when its condition fails and qemu
runs it as a NOP (IMPLEMENTATION DEFINED for a conditional UNDEFINED
instruction). The long multiplies get RdLo and RdHi apart, as in `v6k.py`
(the same register is UNPREDICTABLE).

Usage: v7.py [--cases N] [--only NAME,...] [--negative] [--keep DIR]

`--negative` runs the negative control: the step side gets the instruction
with two operation bits flipped, so every class must show diffs.
Needs qemu-arm and devkitARM (DEVKITARM, default /opt/devkitpro/devkitARM).
"""

import argparse
import os
import random
import resource
import re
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
THUMB_IT = SLOT + 0x22
THUMB_INSN = SLOT + 0x24
CASES = BASE + 0x3000
CASE_SIZE = 28 + 64 + 64
SLOTS = 85
CPSR_MASK = 0xF80F0200
NOP_T = 0xBF00

SKIP = {
    "SRS_A1": "privileged (UNDEFINED in user mode); tests/v6k.rs",
    "RFE_A1": "privileged (UNDEFINED in user mode); tests/v6k.rs",
    "MCRR_A1": "CP15 64-bit registers are not readable in user mode; tests/v6k.rs",
    "MRRC_A1": "CP15 64-bit registers are not readable in user mode; tests/v6k.rs",
    "MCR_A1": "CP15; tests/v5.rs",
    "MRC_A1": "CP15; tests/v5.rs",
    "MRRC_T1": "CP15 64-bit registers are not readable in user mode; tests/v6k.rs",
    "TBB_T1": "a table branch, which leaves the slot; tests/v7.rs",
    "SVC_A1": "a system call",
    "SVC_T1": "a system call",
    "BKPT_A1": "a breakpoint",
    "BKPT_T1": "a breakpoint",
    "LDM_e_A1": "privileged",
    "LDM_u_A1": "privileged",
    "LDM_uw_A1": "privileged",
    "STM_u_A1": "privileged",
    "STM_uw_A1": "privileged",
    "LDRT_A1": "privileged",
    "LDRT_A2": "privileged",
    "LDRBT_A1": "privileged",
    "LDRBT_A2": "privileged",
    "STRT_A1": "privileged",
    "STRT_A2": "privileged",
    "STRBT_A1": "privileged",
    "STRBT_A2": "privileged",
}

V7 = set("""MOV_i_A2 MOVT_A1 BFI_A1 BFC_A1 UBFX_A1 SBFX_A1 RBIT_A1 MLS_A1 DMB_A1 DSB_A1 ISB_A1 VMOV_i_A2""".split())

BRANCH_OR_MEMORY = re.compile(r"^(LD|ST|SWP|PLD|POP|PUSH|B_|BL|BX|BLX|ADR|SVC|BKPT|MCR|MRC)|_SP_")


def selected(name, group):
    if name in SKIP or BRANCH_OR_MEMORY.search(name) or name.startswith(("V", "MCR", "MRC", "MRS", "MSR", "CPS", "SETEND", "IT_", "CBNZ")):
        return name == "VMOV_i_A2"
    return name in V7 or group == "__DecodeT32" or name in T16_NEW


T16_NEW = {"NOP_T1", "YIELD_T1", "SEV_T1"}


def forms():
    text = (CRATE / "src/decode/generated.rs").read_text()
    body = text.split("pub(crate) static V7_FORMS")[1].split("];")[0]
    out = {}
    pat = r"Encoding::(\w+),\s*(0x[0-9a-f]+),\s*(0x[0-9a-f]+),\s*(true|false),\s*\"(\w+)\""
    for m in re.finditer(pat, body):
        out[m.group(1)] = (int(m.group(2), 16), int(m.group(3), 16), m.group(4) == "true", m.group(5))
    return out


def nib(w, at):
    return (w >> at) & 0xF


def setnib(w, at, v):
    return (w & ~(0xF << at)) | (v << at)


class Case:
    def __init__(self, name, thumb, word, rng):
        self.name = name
        self.thumb = thumb
        self.word = word
        self.regs = [rng.getrandbits(32) for _ in range(15)]
        flags = rng.getrandbits(5) << 27 | rng.getrandbits(4) << 16
        self.flags = flags
        self.e = 0
        self.excl = None
        self.it = 0
        self.scratch = bytes(rng.getrandbits(8) for _ in range(64))


def free_regs(mask, w, rng, at=(0, 8, 12, 16)):
    for a in at:
        if (mask >> a) & 0xF == 0:
            while nib(w, a) == 15:
                w = setnib(w, a, rng.randrange(16))
    return w


def arm_word(mask, value, rng):
    w = (rng.getrandbits(32) & ~mask) | (value & mask)
    if mask >> 28 != 0xF or value >> 28 == 0xE:
        w = (w & 0x0FFFFFFF) | (rng.choice([0xE] * 4 + list(range(15))) << 28)
    return w


SHOULD_BE = [
    (re.compile(r"^(TST|TEQ|CMP|CMN)_"), 0x0000F000, 0),
    (re.compile(r"^(MOV|MVN)_"), 0x000F0000, 0),
    (re.compile(r"^MUL_"), 0x0000F000, 0),
    (re.compile(r"^CLZ_"), 0x000F0F00, 0x000F0F00),
]


def canonical(name, w):
    for pat, mask, value in SHOULD_BE:
        if pat.search(name):
            w = (w & ~mask) | value
    return w


def t32_regs(mask, w, rng):
    for a in (0, 8, 12, 16):
        if (mask >> a) & 0xF == 0:
            while nib(w, a) in (13, 15):
                w = setnib(w, a, rng.randrange(16))
    return w


LONG_T32 = {"SMULL_T1", "UMULL_T1", "SMLAL_T1", "UMLAL_T1", "SMLALBB_T1", "SMLALD_T1", "SMLSLD_T1", "UMAAL_T1"}


def make_case(name, form, rng):
    mask, value, thumb, group = form
    if group == "__DecodeT32":
        w = (rng.getrandbits(32) & ~mask) | (value & mask)
        w = t32_regs(mask, w, rng)
        while name in LONG_T32 and nib(w, 8) == nib(w, 12):
            w = setnib(w, 8, rng.choice([r for r in range(13) if r != nib(w, 12)]))
        c = Case(name, True, w, rng)
    elif thumb:
        w = (rng.getrandbits(16) & ~mask) | (value & mask)
        c = Case(name, True, w, rng)
    else:
        w = arm_word(mask, value, rng)
        w = canonical(name, free_regs(mask, w, rng))
        c = Case(name, False, w, rng)
    if c.thumb and rng.random() < 0.5:
        c.it = 0xBF08 | rng.randrange(15) << 4
    return c


def slot_word(c):
    """The instruction as the slot holds it: the first halfword low."""
    if c.thumb and c.word > 0xFFFF:
        return (c.word >> 16) | (c.word & 0xFFFF) << 16
    if c.thumb:
        return c.word | NOP_T << 16
    return c.word


def negative(c):
    if c.thumb and c.word > 0xFFFF:
        return c.word ^ (1 << 6 | 1 << 20)
    if c.thumb:
        return c.word ^ (1 << 6 | 1 << 12)
    return c.word ^ (1 << 5 | 1 << 22)


def assemble(cases, work):
    tc = Path(os.environ.get("DEVKITARM", "/opt/devkitpro/devkitARM")) / "bin"
    data = bytearray()
    for c in cases:
        entry = (THUMB_IT | 1) if c.thumb else SLOT
        regs = c.regs + [entry]
        excl_addr, excl_size = c.excl or (0, 0)
        it = c.it or NOP_T
        data += struct.pack("<7I", int(c.thumb), slot_word(c), c.e, c.flags, excl_addr, excl_size, it)
        data += struct.pack("<16I", *regs) + c.scratch
    (work / "cases.bin").write_bytes(bytes(data))
    asm = DRIVER.format(
        base=BASE, scratch=SCRATCH, pool=POOL, save=SAVE, slot=SLOT, cases=CASES, n=len(cases), size=CASE_SIZE,
        armi=ARM_INSN, thi=THUMB_INSN, thit=THUMB_IT,
    )
    (work / "drv.s").write_text(asm)
    subprocess.run([tc / "arm-none-eabi-as", "-mcpu=cortex-a9", "-o", "drv.o", "drv.s"], check=True, cwd=work)
    subprocess.run(
        [tc / "arm-none-eabi-ld", "-z", "max-page-size=4096", f"-Ttext={BASE:#x}", "-e", "_start", "-o", "drv.elf", "drv.o"],
        check=True,
        cwd=work,
    )


DRIVER = r"""
    .syntax unified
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
    clrex
    ldr r1, [r4, #4]
    ldr r0, [r4]
    cmp r0, #0
    ldreq r2, ={armi}
    streq r1, [r2]
    ldrne r2, ={thi}
    strne r1, [r2]
    ldrne r1, [r4, #24]
    ldrne r2, ={thit}
    strhne r1, [r2]
    ldr r0, [r4, #8]
    cmp r0, #0
    ldreq r1, =0xe1a00000
    ldrne r1, =0xf1010200
    ldr r2, ={slot}
    str r1, [r2]
    add r0, r4, #92
    ldr r1, ={scratch}
    mov r2, #16
1:  ldr r3, [r0], #4
    str r3, [r1], #4
    subs r2, r2, #1
    bne 1b
    ldr r0, [r4, #16]
    ldr r1, [r4, #20]
    cmp r0, #0
    beq 2f
    cmp r1, #1
    ldrexbeq r2, [r0]
    cmp r1, #2
    ldrexheq r2, [r0]
    cmp r1, #4
    ldrexeq r2, [r0]
    cmp r1, #8
    ldrexdeq r2, r3, [r0]
2:  ldr r0, [r4, #12]
    msr cpsr_fs, r0
    add r0, r4, #28
    ldmia r0, {{r0-r15}}
dump:
    mov r0, #1
    ldr r1, =save
    mov r2, #64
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
    .space 64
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
    mrs r0, cpsr
    setend le
    str r0, save + 60
    tst r0, #0x200
    ldr r0, save
    revne r0, r0
    str r0, save
    ldr r0, =save + 4
    stmia r0, {{r1-r14}}
    ldr pc, =dump
    .ltorg
    .org {cases} - {base}
case_tab:
    .incbin "cases.bin"
"""


def run_qemu(work, n):
    p = subprocess.run(
        ["qemu-arm", "-cpu", "cortex-a9", "drv.elf"],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        cwd=work,
        preexec_fn=lambda: resource.setrlimit(resource.RLIMIT_CORE, (0, 0)),
    )
    out = p.stdout
    got = []
    for i in range(len(out) // 128):
        rec = out[128 * i : 128 * (i + 1)]
        vals = struct.unpack("<16I", rec[:64])
        got.append((list(vals[:15]), vals[15], rec[64:]))
    return got, p.returncode, p.stderr.decode(errors="replace")


def step_lines(cases, pool, neg):
    lines = []
    for c in cases:
        f = c.flags
        slots = [0] * SLOTS
        slots[:15] = c.regs
        slots[15:19] = [f >> 31 & 1, f >> 30 & 1, f >> 29 & 1, f >> 28 & 1]
        slots[19] = int(c.thumb)
        slots[20] = 0x10
        slots[23] = (f & 0x0FFFFF00) | (0x200 if c.e else 0)
        word = negative(c) if neg else c.word
        if c.thumb and word > 0xFFFF:
            word = (word >> 16) | (word & 0xFFFF) << 16
        pc = THUMB_INSN if c.thumb else ARM_INSN
        parts = [f"{int(c.thumb):x}", f"{word:x}", f"{c.it:x}", f"{pc:x}", f"{SCRATCH:x}", f"{POOL:x}"]
        parts += [f"{v:x}" for v in slots]
        parts += [c.scratch.hex(), pool.hex()]
        if c.excl:
            parts.append(f"excl={c.excl[0]:x},{c.excl[1]:x}")
        lines.append(" ".join(parts))
    return lines


def run_step(lines):
    env = dict(os.environ)
    p = subprocess.run(
        ["cargo", "run", "-q", "--locked", "-p", "relift-cpu-arm32", "--example", "step", "--", "--v7"],
        input="\n".join(lines) + "\n",
        stdout=subprocess.PIPE,
        text=True,
        cwd=ROOT,
        env=env,
        check=True,
    )
    return p.stdout.splitlines()


COND_HOLDS = [
    lambda n, z, c, v: z,
    lambda n, z, c, v: not z,
    lambda n, z, c, v: c,
    lambda n, z, c, v: not c,
    lambda n, z, c, v: n,
    lambda n, z, c, v: not n,
    lambda n, z, c, v: v,
    lambda n, z, c, v: not v,
    lambda n, z, c, v: c and not z,
    lambda n, z, c, v: not c or z,
    lambda n, z, c, v: n == v,
    lambda n, z, c, v: n != v,
    lambda n, z, c, v: not z and n == v,
    lambda n, z, c, v: z or n != v,
    lambda n, z, c, v: True,
]


def cond_fails(c):
    """The case's condition (the IT condition in Thumb state) fails."""
    if c.thumb:
        if not c.it:
            return False
        cond = c.it >> 4 & 0xF
    else:
        cond = c.word >> 28
    if cond == 0xF:
        return False
    f = c.flags
    return not COND_HOLDS[cond](f >> 31 & 1, f >> 30 & 1, f >> 29 & 1, f >> 28 & 1)


def compare(c, q, s):
    undefined = "is UNDEFINED" in s or "is unallocated" in s
    if q is None:
        if undefined:
            return None
        return "qemu did not reach the dump"
    if undefined and cond_fails(c) and q[0] == c.regs and not (q[1] ^ c.flags) & CPSR_MASK:
        return None
    if not s.startswith("ok "):
        return s
    t = s.split()
    nxt = int(t[1], 16)
    vals = [int(x, 16) for x in t[2 : 2 + SLOTS]]
    scratch = bytes.fromhex(t[2 + SLOTS])
    want_next = THUMB_INSN + (4 if c.word > 0xFFFF else 2) if c.thumb else ARM_NEXT
    if nxt != want_next:
        return f"next {nxt:#x} want {want_next:#x}"
    regs, cpsr, qs = q
    for i in range(15):
        if regs[i] != vals[i]:
            return f"r{i} step {vals[i]:#x} qemu {regs[i]:#x}"
    scpsr = vals[15] << 31 | vals[16] << 30 | vals[17] << 29 | vals[18] << 28 | vals[23]
    if (scpsr ^ cpsr) & CPSR_MASK:
        return f"cpsr step {scpsr & CPSR_MASK:#x} qemu {cpsr & CPSR_MASK:#x}"
    if scratch != qs:
        return "scratch differs"
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cases", type=int, default=64)
    ap.add_argument("--only", default="")
    ap.add_argument("--negative", action="store_true")
    ap.add_argument("--keep")
    a = ap.parse_args()
    fs = forms()
    only = set(a.only.split(",")) if a.only else None
    names = [n for n in fs if selected(n, fs[n][3]) and (only is None or n in only)]
    cases = []
    for n in names:
        rng = random.Random(f"v7:{n}")
        cases += [make_case(n, fs[n], rng) for _ in range(a.cases)]
    pool = bytes(random.Random("v7:pool").getrandbits(8) for _ in range(192))
    work = Path(a.keep) if a.keep else Path(tempfile.mkdtemp(prefix="v7-qemu-"))
    work.mkdir(parents=True, exist_ok=True)
    (work / "pool.bin").write_bytes(pool)
    results = {}
    todo = list(cases)
    done = []
    while todo:
        assemble(todo, work)
        got, rc, err = run_qemu(work, len(todo))
        done += [(c, q) for c, q in zip(todo, got)]
        if len(got) < len(todo):
            done.append((todo[len(got)], None))
            todo = todo[len(got) + 1 :]
        else:
            todo = []
    unpredictable = {}
    step = run_step(step_lines([c for c, _ in done], pool, a.negative))
    for (c, q), s in zip(done, step):
        r = results.setdefault(c.name, [0, 0, []])
        if "is UNPREDICTABLE" in s:
            unpredictable[c.name] = unpredictable.get(c.name, 0) + 1
            continue
        r[0] += 1
        why = compare(c, q, s)
        if why:
            r[1] += 1
            if len(r[2]) < 3:
                r[2].append(f"{c.word:08x}: {why}")
    total = sum(r[1] for r in results.values())
    for n in names:
        r = results.get(n, [0, 0, []])
        print(f"{n}\t{r[0]}\t{r[1]}" + ("\t" + " | ".join(r[2]) if r[2] else ""))
    print(f"total\t{sum(r[0] for r in results.values())}\t{total}\tunpredictable {sum(unpredictable.values())}")
    for n, why in SKIP.items():
        if n in fs:
            print(f"skip\t{n}\t{why}", file=sys.stderr)
    if a.negative:
        clean = [n for n in names if results.get(n, [0, 0])[1] == 0]
        print(f"negative control: {len(names) - len(clean)} of {len(names)} classes show diffs; clean: {clean}")
        return 0
    return 1 if total else 0


if __name__ == "__main__":
    sys.exit(main())