"""Differential test of the RISC-V templates against qemu-riscv64 and qemu-riscv32.

Every encoding of a profile's rows in `FORMS` (src/decode/generated.rs) in
the classes `int`, `mul`, `ldst`, `branch` (the B-type branches, with their
offset fixed to 8) and `system` (the fences) gets random cases, seeded by
its name: the free bits of the form, random registers (with the edge values
0, 1, -1 and the most negative value mixed in), and 128 bytes of scratch
memory. Register fields never name x31, which holds the case table pointer;
a load or store gets a base register pointing into scratch. AUIPC, JAL and
JALR (whose results are addresses), ECALL, EBREAK, the CSR instructions and
the privileged ones are pinned by known answers in `tests/lift.rs` instead.

All cases of a run go into one static program (assembled and linked with
`zig cc -nostdlib`) that, per case, copies the scratch bytes, loads x1 to x30,
runs the word, and writes x1 to x30, a taken flag and the scratch bytes to
stdout. The unmodified installed qemu-riscv64 or qemu-riscv32 runs it, and
`cargo run --example step -- PROFILE` runs the same cases on the lifted IR.
Diffs are counted per encoding.

Usage: rv.py --profile rv64i_m|rv32i_m [--cases N] [--only NAME,...]
             [--negative] [--keep DIR] [--qemu-cap BYTES]

`--negative` runs the negative control: the IR side gets each word with bit
30 or 12 flipped (an operation bit of most classes), so encodings must show
diffs. Every subprocess runs under prlimit with the given address-space cap
(by default 2 GiB, 6 GiB for qemu-riscv32, which reserves the whole 4 GiB
guest space).
"""

import argparse
import os
import random
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[4]
CRATE = ROOT / "cpus/riscv"
CLASSES = {"int", "mul", "ldst", "branch", "system"}
SKIP = {"auipc", "jal", "jalr", "ecall", "ebreak"}
SCRATCH = 128
PC = 0x10000


def forms(profile):
    bit = {"rv64i_m": 1, "rv32i_m": 2}[profile]
    text = (CRATE / "src/decode/generated.rs").read_text()
    names = re.findall(r'^    "([^"]+)",$', text, re.M)
    enc = re.findall(r"^    /// `([^`]+)`\.\n    (\w+),", text, re.M)
    by_rust = {r: m for m, r in enc}
    rows = []
    for name, mask, value, ps, cls in re.findall(
        r"\(Encoding::(\w+), (0x[0-9a-f]+), (0x[0-9a-f]+), (\d+), \"(\w+)\"\)", text
    ):
        if int(ps) & bit:
            rows.append((by_rust[name], int(mask, 16), int(value, 16), cls))
    assert names, "no NAMES"
    return rows


def decode(rows, w):
    for m, mask, value, _ in rows:
        if w & mask == value:
            return m
    return None


def edge(rng, xlen):
    full = (1 << xlen) - 1
    return rng.choice([0, 1, full, 1 << (xlen - 1), (1 << (xlen - 1)) - 1, rng.getrandbits(xlen), rng.getrandbits(xlen), rng.getrandbits(xlen)])


def fix_regs(w, rng, fields):
    for lo in fields:
        if (w >> lo) & 31 == 31:
            w = (w & ~(31 << lo)) | (rng.randrange(31) << lo)
    return w


def make_case(rows, m, mask, value, cls, rng, xlen):
    for _ in range(1000):
        w = (rng.getrandbits(32) & ~mask) | value
        w = fix_regs(w, rng, (7, 15, 20))
        if cls == "branch":
            w &= ~(0xFE000F80)
            w |= 4 << 8
        if cls == "ldst":
            if (w >> 15) & 31 == 0:
                w |= rng.randrange(1, 31) << 15
        if decode(rows, w) == m:
            break
    else:
        raise SystemExit(f"{m}: no word decodes to it")
    regs = [0] + [edge(rng, xlen) for _ in range(31)]
    regs[31] = 0
    imm = 0
    if cls == "ldst":
        if w & 0x7F == 0x23:
            imm = ((w >> 25) << 5) | ((w >> 7) & 31)
        else:
            imm = w >> 20
        if imm & 0x800:
            imm -= 0x1000
        w2 = w
        return w2, regs, (w >> 15) & 31, 48 + rng.randrange(0, 32) - imm
    return w, regs, None, None


def asm(cases, xlen):
    ld, sd, n = ("ld", "sd", 8) if xlen == 64 else ("lw", "sw", 4)
    out = [".text", ".globl _start", "_start:", "    la x31, cases"]
    inb = 32 * n + SCRATCH
    outb = 32 * n + SCRATCH
    for i, (w, regs, base_reg, off) in enumerate(cases):
        out.append(f"    la x31, cases+{i * inb}")
        out.append(f"    la x30, scratch")
        for k in range(0, SCRATCH, 4):
            out.append(f"    lw x1, {32 * n + k}(x31)")
            out.append(f"    sw x1, {k}(x30)")
        out.append(f"    la x30, out+{i * outb}")
        out.append(f"    li x1, 1")
        out.append(f"    {sd} x1, {31 * n}(x30)")
        for r in range(1, 31):
            out.append(f"    {ld} x{r}, {r * n}(x31)")
        if base_reg:
            out.append(f"    la x{base_reg}, scratch")
            out.append(f"    li x31, {off}")
            out.append(f"    add x{base_reg}, x{base_reg}, x31")
        out.append(f"    la x31, out+{i * outb}")
        out.append(f"    .word {w:#010x}")
        out.append(f"    {sd} x0, {31 * n}(x31)")
        for r in range(1, 31):
            out.append(f"    {sd} x{r}, {r * n}(x31)")
        out.append(f"    la x30, scratch")
        for k in range(0, SCRATCH, 4):
            out.append(f"    lw x1, {k}(x30)")
            out.append(f"    sw x1, {32 * n + k}(x31)")
    out += [
        "    li a7, 64",
        "    li a0, 1",
        "    la a1, scratch",
        f"    {sd} a1, 0(a1)",
        "    li a2, 8",
        "    ecall",
        "    li a7, 64",
        "    li a0, 1",
        "    la a1, out",
        f"    li a2, {len(cases) * outb}",
        "    ecall",
        "    li a7, 93",
        "    li a0, 0",
        "    ecall",
        ".data",
        ".balign 16",
        "scratch:",
        f"    .zero {SCRATCH}",
        "cases:",
    ]
    for w, regs, base_reg, off in cases:
        data = b"".join(r.to_bytes(n, "little") for r in regs) + cases_scratch[id(regs)]
        out.append("    .byte " + ",".join(str(b) for b in data))
    out += ["out:", f"    .zero {len(cases) * outb}"]
    return "\n".join(out) + "\n"


cases_scratch = {}


def run(cmd, cap, **kw):
    return subprocess.run(["prlimit", f"--as={cap}", "--"] + cmd, **kw)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--profile", required=True, choices=["rv64i_m", "rv32i_m"])
    ap.add_argument("--cases", type=int, default=20)
    ap.add_argument("--only", default="")
    ap.add_argument("--negative", action="store_true")
    ap.add_argument("--keep")
    ap.add_argument("--qemu-cap", type=int, default=0)
    a = ap.parse_args()
    xlen = 64 if a.profile == "rv64i_m" else 32
    if not a.qemu_cap:
        a.qemu_cap = (2 << 30) if xlen == 64 else (6 << 30)
    n = xlen // 8
    rows = forms(a.profile)
    only = set(filter(None, a.only.split(",")))
    sel = [r for r in rows if r[3] in CLASSES and r[0] not in SKIP and (not only or r[0] in only)]
    cases, owner = [], []
    for m, mask, value, cls in sel:
        rng = random.Random(f"{a.profile}:{m}")
        for _ in range(a.cases):
            c = make_case(rows, m, mask, value, cls, rng, xlen)
            cases_scratch[id(c[1])] = bytes(rng.getrandbits(8) for _ in range(SCRATCH))
            cases.append(c)
            owner.append(m)
    work = Path(a.keep) if a.keep else Path(tempfile.mkdtemp(prefix="rvq", dir=os.environ.get("TMPDIR")))
    work.mkdir(parents=True, exist_ok=True)
    (work / "t.s").write_text(asm(cases, xlen))
    target = "riscv64-linux-musl" if xlen == 64 else "riscv32-linux-musl"
    run(["zig", "cc", "-target", target, "-nostdlib", "-static", "-mno-relax", "-o", str(work / "t"), str(work / "t.s")], 4 << 30, check=True)
    qemu = f"/usr/bin/qemu-riscv{xlen}"
    q = run([qemu, str(work / "t")], a.qemu_cap, capture_output=True, check=True).stdout
    base = int.from_bytes(q[:8], "little") & ((1 << xlen) - 1)
    q = q[8:]
    outb = 32 * n + SCRATCH
    assert len(q) == len(cases) * outb, (len(q), len(cases) * outb)
    lines, expect = [], []
    for i, (w, regs, base_reg, off) in enumerate(cases):
        regs = list(regs)
        if base_reg:
            regs[base_reg] = (base + off) & ((1 << xlen) - 1)
        ww = w
        if a.negative:
            ww = w ^ (1 << 30 if (w >> 25) & 0x7F in (0, 0x20) and w & 0x7F in (0x33, 0x3B) else 1 << 12)
        sc = cases_scratch[id(cases[i][1])]
        lines.append(" ".join([f"{ww:x}", f"{PC:x}", f"{base:x}"] + [f"{r:x}" for r in regs] + [sc.hex()]))
        blk = q[i * outb:(i + 1) * outb]
        got = [int.from_bytes(blk[r * n:(r + 1) * n], "little") for r in range(32)]
        taken = got[31]
        got[0], got[31] = 0, 0
        expect.append((got, taken, blk[32 * n:].hex()))
    env = dict(os.environ)
    step = run(
        ["cargo", "run", "-q", "-p", "relift-cpu-riscv", "--example", "step", "--", a.profile],
        8 << 30,
        input="\n".join(lines) + "\n",
        capture_output=True,
        text=True,
        cwd=ROOT,
        env=env,
    )
    if step.returncode != 0:
        sys.stderr.write(step.stderr)
        raise SystemExit("step failed")
    res = step.stdout.splitlines()
    assert len(res) == len(cases)
    diffs, ran = {}, {}
    for i, r in enumerate(res):
        m = owner[i]
        ran[m] = ran.get(m, 0) + 1
        got, taken, sc = expect[i]
        f = r.split()
        ok = f[0] == "ok"
        if ok:
            regs = [int(x, 16) for x in f[2:34]]
            regs[31] = 0
            nxt = int(f[1], 16)
            ok = regs == got and f[34] == sc
            want = PC + 8 if taken else PC + 4
            ok = ok and nxt == want
        if not ok:
            diffs.setdefault(m, []).append((lines[i], r))
    total = len(cases)
    bad = sum(len(v) for v in diffs.values())
    for m, _, _, cls in sel:
        d = len(diffs.get(m, []))
        print(f"{a.profile}\t{cls}\t{m}\t{ran.get(m, 0)}\t{d}")
    print(f"# {a.profile}{' negative' if a.negative else ''}: {total} cases, {len(sel)} encodings, {bad} diffs in {len(diffs)} encodings")
    if a.negative:
        clean = [m for m, *_ in sel if m not in diffs]
        print(f"# encodings without a diff under the negative control: {clean}")
        sys.exit(0)
    for m, v in list(diffs.items())[:5]:
        print(f"## {m}: {v[0][0]}\n## got {v[0][1]}", file=sys.stderr)
    sys.exit(1 if diffs else 0)


if __name__ == "__main__":
    main()
