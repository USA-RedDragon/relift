"""Differential test of the ARMv6K templates against qemu-arm.

Every ARMv6K encoding of `V6K_FORMS` (src/decode/generated.rs) that runs in
user mode and does not branch gets random cases (loads and stores only the
v6 ones and the unaligned word and halfword forms), seeded by its name: the free bits of the form,
random registers, flags and GE bits, and memory in a 64-byte scratch area.
All cases of a run go into one static ARM program that writes each case's
instruction into a slot, loads the state, runs it, and writes r0 to r14,
the CPSR and the scratch bytes to stdout. qemu-arm -cpu arm11mpcore runs it;
`cargo run --example step -- --v6k` runs the same cases on the lifted IR.
Diffs are counted per class (the encoding's name).

Usage: v6k.py [--cases N] [--only NAME,...] [--negative] [--keep DIR]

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
THUMB_INSN = SLOT + 0x22
THUMB_NEXT = SLOT + 0x24
CASES = BASE + 0x3000
CASE_SIZE = 24 + 64 + 64
SLOTS = 51
CPSR_MASK = 0xF80F0200

SKIP = {
    "SRS_A1": "privileged (UNDEFINED in user mode); tests/v6k.rs",
    "RFE_A1": "privileged (UNDEFINED in user mode); tests/v6k.rs",
    "MCRR_A1": "CP15 64-bit registers are not readable in user mode; tests/v6k.rs",
    "MRRC_A1": "CP15 64-bit registers are not readable in user mode; tests/v6k.rs",
    "MCR_A1": "CP15; tests/v5.rs",
    "MRC_A1": "CP15; tests/v5.rs",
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

V6 = set("""LDREX_A1 STREX_A1 LDREXB_A1 STREXB_A1 LDREXH_A1 STREXH_A1 LDREXD_A1 STREXD_A1 CLREX_A1
REV_A1 REV16_A1 REVSH_A1 SEL_A1 PKH_A1 SSAT_A1 USAT_A1 SSAT16_A1 USAT16_A1
SXTB_A1 SXTH_A1 SXTB16_A1 SXTAB_A1 SXTAH_A1 SXTAB16_A1 UXTB_A1 UXTH_A1 UXTB16_A1 UXTAB_A1 UXTAH_A1 UXTAB16_A1
SADD16_A1 SSUB16_A1 SASX_A1 SSAX_A1 SADD8_A1 SSUB8_A1 QADD16_A1 QSUB16_A1 QASX_A1 QSAX_A1 QADD8_A1 QSUB8_A1
SHADD16_A1 SHSUB16_A1 SHASX_A1 SHSAX_A1 SHADD8_A1 SHSUB8_A1 UADD16_A1 USUB16_A1 UASX_A1 USAX_A1 UADD8_A1 USUB8_A1
UQADD16_A1 UQSUB16_A1 UQASX_A1 UQSAX_A1 UQADD8_A1 UQSUB8_A1 UHADD16_A1 UHSUB16_A1 UHASX_A1 UHSAX_A1 UHADD8_A1 UHSUB8_A1
USAD8_A1 USADA8_A1 SMLAD_A1 SMLSD_A1 SMLALD_A1 SMLSLD_A1 SMUAD_A1 SMUSD_A1 SMMUL_A1 SMMLA_A1 SMMLS_A1 UMAAL_A1
CPS_A1 SETEND_A1 MSR_i_A1 MSR_r_A1 MRS_A1 BXJ_A1
CPS_T1 SETEND_T1 REV_T1 REV16_T1 REVSH_T1 SXTB_T1 SXTH_T1 UXTB_T1 UXTH_T1""".split())

UNALIGNED = {
    "LDR_i_A1", "LDR_r_A1", "STR_i_A1", "STR_r_A1",
    "LDRH_i_A1", "LDRH_r_A1", "STRH_i_A1", "STRH_r_A1", "LDRSH_i_A1", "LDRSH_r_A1",
    "LDR_i_T1", "LDR_r_T1", "STR_i_T1", "STR_r_T1",
    "LDRH_i_T1", "LDRH_r_T1", "STRH_i_T1", "STRH_r_T1", "LDRSH_r_T1",
}


BRANCH_OR_MEMORY = re.compile(r"^(LD|ST|SWP|PLD|POP|PUSH|B_|BL|BX|BLX|ADR|SVC|BKPT|MCR|MRC)|_SP_")


def selected(name):
    if name in SKIP:
        return False
    return name in V6 or name in UNALIGNED or not BRANCH_OR_MEMORY.search(name)


def forms():
    text = (CRATE / "src/decode/generated.rs").read_text()
    body = text.split("pub(crate) static V6K_FORMS")[1].split("];")[0]
    out = {}
    for m in re.finditer(r"Encoding::(\w+),\s*(0x[0-9a-f]+),\s*(0x[0-9a-f]+),\s*(true|false)", body):
        out[m.group(1)] = (int(m.group(2), 16), int(m.group(3), 16), m.group(4) == "true")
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


def excl_case(name, c, mask, rng):
    w = c.word
    size = {"B": 1, "H": 2, "D": 8}.get(name[5] if name[5] in "BHD" else "", 4)
    n = rng.randrange(15)
    w = setnib(w, 16, n)
    t = rng.randrange(0, 14, 2) if size == 8 else rng.randrange(15)
    if name.startswith("LDREX"):
        while t == n or (size == 8 and t + 1 == n):
            t = rng.randrange(0, 14, 2) if size == 8 else rng.randrange(15)
        w = setnib(w, 12, t)
    else:
        while t == n or (size == 8 and t + 1 == n):
            t = rng.randrange(0, 14, 2) if size == 8 else rng.randrange(15)
        d = rng.randrange(15)
        while d in (n, t) or (size == 8 and d == t + 1):
            d = rng.randrange(15)
        w = setnib(setnib(w, 0, t), 12, d)
    addr = SCRATCH + rng.randrange(0, 56 // max(size, 4)) * max(size, 4)
    if size < 4:
        addr += rng.randrange(0, 4, size)
    c.regs[n] = addr
    if name.startswith("STREX") and rng.random() < 0.7:
        c.excl = (addr, size)
    c.word = w


def unaligned_case(name, c, rng):
    w = c.word
    if c.thumb:
        n = (w >> 3) & 7
        if "_i_" in name:
            w = (w & ~(0x1F << 6)) | (rng.randrange(4) << 6)
        c.regs[n] = SCRATCH + 16 + rng.randrange(16)
        if "_r_" in name:
            m = (w >> 6) & 7
            if m == n:
                m = (n + 1) & 7
                w = (w & ~(7 << 6)) | (m << 6)
            c.regs[m] = rng.randrange(16)
        c.word = w
        return
    n = rng.randrange(15)
    t = rng.randrange(15)
    while t == n:
        t = rng.randrange(15)
    w = setnib(setnib(w, 16, n), 12, t)
    half = "H" in name.split("_")[0]
    if "_i_" in name:
        if half:
            w = (w & ~0xF0F) | rng.randrange(16)
        else:
            w = (w & ~0xFFF) | rng.randrange(16)
    else:
        m = rng.randrange(15)
        while m in (n, t):
            m = rng.randrange(15)
        w = (w & ~(0xF0F if half else 0xFFF)) | m
        c.regs[m] = rng.randrange(16)
    c.regs[n] = SCRATCH + 24 + rng.randrange(16)
    c.word = w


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


def make_case(name, form, rng):
    mask, value, thumb = form
    if thumb:
        w = (rng.getrandbits(16) & ~mask) | (value & mask)
        c = Case(name, True, w, rng)
    else:
        w = arm_word(mask, value, rng)
        w = canonical(name, free_regs(mask, w, rng))
        c = Case(name, False, w, rng)
    if name.startswith(("LDREX", "STREX")):
        excl_case(name, c, mask, rng)
    elif name in UNALIGNED:
        unaligned_case(name, c, rng)
    elif name in ("ADD_r_T2", "MOV_r_T1", "CMP_r_T2"):
        while (c.word >> 4 & 8 | c.word & 7) == 15 or (c.word >> 3 & 15) == 15:
            c.word = (c.word & ~0xFF) | rng.getrandbits(7)
    elif name in ("SMLALD_A1", "SMLSLD_A1", "UMAAL_A1", "SMLALBB_A1", "SMULL_A1", "UMULL_A1", "SMLAL_A1", "UMLAL_A1"):
        while nib(c.word, 12) == nib(c.word, 16):
            c.word = setnib(c.word, 12, rng.randrange(15))
    elif name == "BXJ_A1":
        m = nib(c.word, 0) % 15
        c.word = setnib(c.word, 0, m)
        c.regs[m] = ARM_NEXT
    elif name == "MSR_i_A1":
        if rng.random() < 0.5:
            c.word = (c.word & 0xF000_0000) | 0x0320F000 | rng.choice([0, 1, 2, 4])
        else:
            c.word = (c.word & ~(0xF << 16) & ~(1 << 22)) | (rng.choice([4, 8, 12]) << 16)
    elif name == "MSR_r_A1":
        c.word = (c.word & ~(0xF << 16) & ~(1 << 22)) | (rng.choice([2, 4, 8, 12, 14]) << 16)
    elif name == "MRS_A1":
        c.word &= ~(1 << 22)
        if rng.random() < 0.3:
            c.flags |= 0x200
            c.e = 1
    return c


def negative(c):
    if c.thumb:
        return c.word ^ (1 << 6 | 1 << 12)
    return c.word ^ (1 << 5 | 1 << 22)


def assemble(cases, work):
    tc = Path(os.environ.get("DEVKITARM", "/opt/devkitpro/devkitARM")) / "bin"
    data = bytearray()
    for c in cases:
        entry = (THUMB_INSN | 1) if c.thumb else SLOT
        regs = c.regs + [entry]
        excl_addr, excl_size = c.excl or (0, 0)
        data += struct.pack("<6I", int(c.thumb), c.word, c.e, c.flags, excl_addr, excl_size)
        data += struct.pack("<16I", *regs) + c.scratch
    (work / "cases.bin").write_bytes(bytes(data))
    asm = DRIVER.format(
        base=BASE, scratch=SCRATCH, pool=POOL, save=SAVE, slot=SLOT, cases=CASES, n=len(cases), size=CASE_SIZE,
        armi=ARM_INSN, thi=THUMB_INSN,
    )
    (work / "drv.s").write_text(asm)
    subprocess.run([tc / "arm-none-eabi-as", "-mcpu=mpcore", "-o", "drv.o", "drv.s"], check=True, cwd=work)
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
    strhne r1, [r2]
    ldr r0, [r4, #8]
    cmp r0, #0
    ldreq r1, =0xe1a00000
    ldrne r1, =0xf1010200
    ldr r2, ={slot}
    str r1, [r2]
    add r0, r4, #88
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
    add r0, r4, #24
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
        ["qemu-arm", "-cpu", "arm11mpcore", "drv.elf"],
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
        pc = THUMB_INSN if c.thumb else ARM_INSN
        parts = [f"{int(c.thumb):x}", f"{word:x}", "0", f"{pc:x}", f"{SCRATCH:x}", f"{POOL:x}"]
        parts += [f"{v:x}" for v in slots]
        parts += [c.scratch.hex(), pool.hex()]
        if c.excl:
            parts.append(f"excl={c.excl[0]:x},{c.excl[1]:x}")
        lines.append(" ".join(parts))
    return lines


def run_step(lines):
    env = dict(os.environ)
    p = subprocess.run(
        ["cargo", "run", "-q", "--locked", "-p", "relift-cpu-arm32", "--example", "step", "--", "--v6k"],
        input="\n".join(lines) + "\n",
        stdout=subprocess.PIPE,
        text=True,
        cwd=ROOT,
        env=env,
        check=True,
    )
    return p.stdout.splitlines()


def compare(c, q, s):
    if q is None:
        return "qemu did not reach the dump"
    if not s.startswith("ok "):
        return s
    t = s.split()
    nxt = int(t[1], 16)
    vals = [int(x, 16) for x in t[2 : 2 + SLOTS]]
    scratch = bytes.fromhex(t[2 + SLOTS])
    want_next = THUMB_NEXT if c.thumb else ARM_NEXT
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
    names = [n for n in fs if selected(n) and (only is None or n in only)]
    cases = []
    for n in names:
        rng = random.Random(f"v6k:{n}")
        cases += [make_case(n, fs[n], rng) for _ in range(a.cases)]
    pool = bytes(random.Random("v6k:pool").getrandbits(8) for _ in range(192))
    work = Path(a.keep) if a.keep else Path(tempfile.mkdtemp(prefix="v6k-qemu-"))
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
    step = run_step(step_lines([c for c, _ in done], pool, a.negative))
    for (c, q), s in zip(done, step):
        r = results.setdefault(c.name, [0, 0, []])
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
    print(f"total\t{sum(r[0] for r in results.values())}\t{total}")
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