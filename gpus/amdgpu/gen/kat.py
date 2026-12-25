#!/usr/bin/env python3
"""Known answers from LLVM's AMDGPU disassembler for every table row.

    kat.py <table.tsv> <mcpu> <out.tsv> [llvm-mc]

For each opcode of each encoding in the table, builds instruction words with
every operand field at a representative value (a second word set exercises
the modifier and flag fields), disassembles them with
`llvm-mc -triple=amdgcn -mcpu=<mcpu> --disassemble -show-encoding` and writes
one row per word set: encoding, opcode, name, the words in hex, and LLVM's
text (`<invalid>` when LLVM rejects the words). The cargo tests compare the
crate's disassembly with this file, so they run where llvm-mc is missing.
"""
import concurrent.futures
import importlib.util
import os
import re
import subprocess
import sys

spec = importlib.util.spec_from_file_location("table", os.path.join(os.path.dirname(os.path.abspath(__file__)), "table.py"))
table = importlib.util.module_from_spec(spec)
spec.loader.exec_module(table)

VGPR = {
    "VDST": 10, "VDATA": 10, "ADDR": 20, "VADDR": 20, "DATA": 30, "DATA0": 30, "DATA1": 40,
    "VSRC": 7, "VSRC0": 1, "VSRC1": 7, "VSRC2": 3, "VSRC3": 4,
}
SGPR = {"SDST": 16, "SDATA": 16, "SSRC0": 8, "SSRC1": 12, "SADDR": 24, "SOFFSET": 20}
SRC9 = {"SRC0": 256 + 2, "SRC1": 4, "SRC2": 256 + 6}
LITERAL = 0x12345678


def put(word, spans, value):
    shift = 0
    for lo, width in spans:
        word |= ((value >> shift) & ((1 << width) - 1)) << lo
        shift += width
    return word


def operand_value(op, field, plain):
    """A representative value for one operand field."""
    kind = op.kind
    name = op.field
    if kind in ("OPR_SIMM16", "OPR_SIMM32"):
        return 0x1234 if kind == "OPR_SIMM16" else LITERAL
    if kind == "OPR_LABEL":
        return 0x10
    if kind == "OPR_HWREG":
        return 1 | (2 << 6) | (2 << 11)
    if kind == "OPR_SENDMSG":
        return 1
    if kind == "OPR_WAITCNT":
        return 0x3f70 if plain else 0x0102
    if kind == "OPR_WAITCNT_DEPCTR":
        return 0xfffe
    if kind == "OPR_VERSION":
        return 4
    if kind == "OPR_CLAUSE":
        return 3
    if kind == "OPR_TGT":
        return 0
    if kind == "OPR_ATTR":
        return 1
    if kind == "OPR_PARAM":
        return 2
    if name in ("SBASE",):
        return 2
    if name == "SRSRC":
        return 2
    if name == "SSAMP":
        return 3
    if field is not None and sum(w for _, w in field) == 9:
        if kind in ("OPR_VGPR_OR_LDS", "OPR_SRC_VGPR"):
            return 256 + {"SRC0": 2, "SRC1": 5, "SRC2": 6}.get(name, 2)
        if kind in ("OPR_SSRC", "OPR_SSRC_LANESEL", "OPR_SSRC_NOLDS", "OPR_SREG"):
            return {"SRC0": 2, "SRC1": 4, "SRC2": 6}.get(name, 2)
        return SRC9.get(name, 256 + 9)
    if name == "SOFFSET" and sum(w for _, w in field) == 7:
        return 125 if plain else 21
    if kind == "OPR_VGPR" or name in VGPR:
        return VGPR.get(name, 9)
    return SGPR.get(name, 16)


EXTRA_PLAIN = {
    "OFFSET": 0x10, "OFFSET0": 4, "OFFSET1": 8, "DMASK": 0xf, "EN": 0xf, "ATTRCHAN": 2,
    "DPP_CTRL": 0xe4, "ROW_MASK": 0xf, "BANK_MASK": 0xf, "SRC0_SEL": 6, "SRC1_SEL": 6, "DST_SEL": 6,
    "FORMAT": 1, "LITERAL": LITERAL,
}
EXTRA_FLAGS = {
    "OFFSET": 0x7f0, "OFFSET0": 4, "OFFSET1": 8, "DMASK": 0x3, "EN": 0x5, "ATTRCHAN": 1,
    "DPP_CTRL": 0x101, "ROW_MASK": 0x5, "BANK_MASK": 0xa, "SRC0_SEL": 4, "SRC1_SEL": 1, "DST_SEL": 5,
    "FORMAT": 22, "LITERAL": LITERAL, "ABS": 1, "NEG": 2, "CLAMP": 1, "OMOD": 1, "OP_SEL": 3,
    "OP_SEL_HI": 1, "OP_SEL_HI_2": 0, "NEG_HI": 1, "GLC": 1, "SLC": 1, "DLC": 1, "GDS": 0,
    "OFFEN": 1, "IDXEN": 0, "TFE": 0, "LDS": 0, "UNORM": 1, "DIM": 1, "DA": 0, "R128": 0, "A16": 0, "D16": 0,
    "LWE": 0, "DONE": 1, "VM": 1, "COMPR": 0, "FI": 1, "BOUND_CTRL": 1, "SRC0_NEG": 1, "SRC0_ABS": 0,
    "SRC1_ABS": 1, "SRC1_NEG": 0, "SRC0_SEXT": 1, "SRC1_SEXT": 0, "DST_UNUSED": 1,
    "LANE_SEL_0": 7, "LANE_SEL_1": 6, "LANE_SEL_2": 5, "LANE_SEL_3": 4, "LANE_SEL_4": 3,
    "LANE_SEL_5": 2, "LANE_SEL_6": 1, "LANE_SEL_7": 0,
}


UNUSED = {"SADDR": 0x7D}
DROPS = [
    {"OMOD", "CLAMP"},
    {"OP_SEL", "OP_SEL_HI", "NEG_HI"},
    {"DLC"},
    {"SLC"},
    {"GLC"},
    {"ABS", "NEG", "SRC0_NEG", "SRC1_NEG", "SRC0_ABS", "SRC1_ABS", "SRC0_SEXT", "SRC1_SEXT"},
    {"FI", "BOUND_CTRL", "DST_UNUSED"},
    {"OFFEN", "UNORM", "DONE", "VM"},
]


def build(e, op, extra, overrides):
    word = e.value
    conditioned = {}
    if op.when:
        for name, values in op.when[0]:
            conditioned[name] = values[0]
    fields_used = {o.field for o in op.operands}
    for name, spans in e.fields.items():
        if name == "OP":
            word = put(word, spans, op.opcode)
            continue
        if name in conditioned:
            word = put(word, spans, conditioned[name])
            continue
        if name in overrides:
            word = put(word, spans, overrides[name])
            continue
        operand = next((o for o in op.operands if o.field == name), None)
        if operand is not None:
            word = put(word, spans, operand_value(operand, spans, extra is EXTRA_PLAIN))
            continue
        if name in UNUSED:
            word = put(word, spans, UNUSED[name])
            continue
        if name.startswith("SRC1_") and not fields_used & {"SRC1", "VSRC1"}:
            continue
        if name.startswith("LANE_SEL_") and extra is EXTRA_PLAIN:
            word = put(word, spans, int(name[-1]))
            continue
        if name.startswith("VADDR") and name != "VADDR":
            word = put(word, spans, 21 + ord(name[-1]) - ord("A"))
            continue
        if name in extra:
            word = put(word, spans, extra[name])
    return [(word >> (32 * i)) & 0xFFFFFFFF for i in range(e.bits // 32)]


def variants(e, op, plain):
    """Word sets to try in order; the first LLVM accepts in full is kept."""
    extras = [EXTRA_PLAIN] if plain else []
    if not plain:
        current = dict(EXTRA_FLAGS)
        extras.append(dict(current))
        for drop in DROPS:
            current = {k: v for k, v in current.items() if k not in drop}
            extras.append(dict(current))
    out = []
    for extra in extras:
        if "DIM" in e.fields:
            for dmask in (extra.get("DMASK", 0xF), 1, 3, 7):
                for dim in range(8):
                    out.append(build(e, op, extra, {"DIM": dim, "DMASK": dmask}))
        else:
            out.append(build(e, op, extra, {}))
    seen = set()
    unique = []
    for words in out:
        if tuple(words) not in seen:
            seen.add(tuple(words))
            unique.append(words)
    return unique


SWEEPS = [
    ("ENC_SOP1", "S_MOV_B32", "SSRC0", range(0, 255)),
    ("ENC_SOP1", "S_MOV_B64", "SSRC0", range(0, 255)),
    ("ENC_SOP1", "S_MOV_B32", "SDST", range(0, 128)),
    ("ENC_VOP1", "V_MOV_B32", "SRC0", [v for v in range(0, 512) if v not in (233, 234, 249, 250, 255)]),
    ("ENC_VOP3", "V_ADD_F64", "SRC0", range(128, 255)),
    ("ENC_VOP2", "V_ADD_F16", "SRC0", range(240, 249)),
    ("ENC_SOPP", "S_WAITCNT", "SIMM16", [0, 0x3F7F, 0xC07F, 0x3F0F, 0x0070, 0xFFFF, 0x1234]),
    ("ENC_SOPK", "S_GETREG_B32", "SIMM16", [i | (s << 6) | (z << 11) for i in range(0, 32) for s, z in ((0, 31), (3, 4))]),
    ("ENC_SOPP", "S_SENDMSG", "SIMM16", [m | (o << 4) | (st << 8) for m in range(16) for o, st in ((0, 0), (1, 0), (2, 1), (3, 2))]),
    ("ENC_MTBUF", "TBUFFER_LOAD_FORMAT_X", "FORMAT", range(0, 128)),
    ("VOP1_VOP_DPP16", "V_MOV_B32", "DPP_CTRL", list(range(0, 0x100, 37)) + list(range(0x100, 0x170))),
    ("ENC_DS", "DS_SWIZZLE_B32", "OFFSET0", range(0, 256, 7)),
    ("ENC_DS", "DS_SWIZZLE_B32", "OFFSET1", list(range(0, 256, 5))),
    ("ENC_EXP", "EXP", "TGT", range(0, 64)),
]


def sweeps(t):
    """Extra rows that walk one field of one instruction over many values."""
    out = []
    for enc, name, field, values in SWEEPS:
        e = t.by_name[enc]
        op = next(o for o in t.ops if o.encoding == enc and o.name == name)
        for v in values:
            out.append((op, "s", [build(e, op, EXTRA_PLAIN, {field: v})]))
    return out


def has_modifiers(e):
    return any(
        f in e.fields
        for f in ("ABS", "NEG", "CLAMP", "OMOD", "OP_SEL", "GLC", "SLC", "DLC", "UNORM", "DONE", "FI", "DST_UNUSED", "LANE_SEL_0", "DPP_CTRL")
    )


def recheck(rows, out, version, ask):
    """Checks the committed answers without searching: the rows must be the
    table's, and LLVM must still print each committed word set the same way.
    Skipped when the installed LLVM's major version differs from the one
    that wrote the file, since spellings change between releases."""
    with open(out) as f:
        lines = f.read().splitlines()
    recorded = lines[0].split("\t")[4].split(" ")[1]
    if recorded.split(".")[0] != version.split(".")[0]:
        print(f"kat.py: {out} is from llvm-mc {recorded}, this is {version}; not checked")
        return 0
    committed = [line.split("\t") for line in lines[1:]]
    keys = [(op.encoding, str(op.opcode), variant) for op, variant, _ in rows]
    if [(c[0], c[1], c[3]) for c in committed] != keys:
        raise SystemExit(f"{out} does not list the table's rows; run gen/regen.sh with kat")
    words = [[int(w, 16) for w in c[4].split(" ")] for c in committed]
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 8) as pool:
        answers = list(pool.map(ask, words))
    stale = [c for c, a in zip(committed, answers) if "\t".join(c[5:]) != a]
    for c in stale[:20]:
        print("stale:", "\t".join(c), file=sys.stderr)
    if stale:
        raise SystemExit(f"{len(stale)} answers in {out} are stale; run gen/regen.sh with kat")
    return 0


def main():
    args = [a for a in sys.argv[1:] if a != "--check"]
    check = len(args) != len(sys.argv) - 1
    path, mcpu, out = args[:3]
    mc = args[3] if len(args) > 3 else "llvm-mc"
    t = table.read(path)
    rows = []
    for op in t.ops:
        e = t.by_name[op.encoding]
        rows.append((op, "a", variants(e, op, True)))
        if has_modifiers(e):
            rows.append((op, "b", variants(e, op, False)))
    rows.extend(sweeps(t))
    version = subprocess.run([mc, "--version"], capture_output=True, text=True, check=True).stdout
    version = re.search(r"LLVM version (\S+)", version)[1]
    command = [mc, "-triple=amdgcn", "-mcpu=" + mcpu, "--disassemble", "-show-encoding"]

    def ask(words):
        data = b"".join(w.to_bytes(4, "little") for w in words)
        text = "[" + ",".join("0x%02x" % b for b in data) + "]\n"
        result = subprocess.run(command, input=text, capture_output=True, text=True)
        if "invalid instruction encoding" in result.stderr.split("\n", 1)[0]:
            return "<invalid>"
        for line in result.stdout.splitlines():
            line = line.strip()
            if not line or line.startswith("."):
                continue
            m = re.match(r"(.*?)\s*; encoding: \[(.*)\]$", line)
            if not m:
                raise SystemExit(f"unparsed llvm-mc line: {line}")
            enc = bytes(int(b, 16) for b in m[2].split(","))
            if len(enc) != len(data):
                return "%s\t<length %d>" % (m[1].strip(), len(enc))
            return m[1].strip()
        return "<invalid>"

    def consistent(op, words, text):
        """Whether LLVM read an image instruction as its fields say: an
        address list that fills the NSA dwords and a data width that follows
        DMASK. LLVM picks another opcode variant for words whose NSA count
        does not fit the dimension; such answers are only kept, marked
        `<variant>`, when no candidate reads consistently."""
        if not op.name.startswith("IMAGE_"):
            return True
        e = t.by_name[op.encoding]
        value = 0
        for i, w in enumerate(words):
            value |= w << (32 * i)
        dmask = (value >> e.fields["DMASK"][0][0]) & 0xF
        d16 = (value >> e.fields["D16"][0][0]) & 1
        want = max(1, bin(dmask).count("1"))
        if d16:
            want = (want + 1) // 2
        nsa = (value >> e.fields["NSA"][0][0]) & 3 if "NSA" in e.fields else 0
        if nsa:
            n = re.search(r"\[(v\d+(?:, v\d+)*)\]", text)
            if not n or (len(n[1].split(", ")) - 1 + 3) // 4 != nsa:
                return False
        if "ATOMIC" in op.name or "GATHER4" in op.name:
            return True
        m = re.match(r"\S+\s+v(?:\[(\d+):(\d+)\]|(\d+))", text)
        if not m:
            return True
        got = int(m[2]) - int(m[1]) + 1 if m[1] else 1
        return got == want

    def first(op, candidates):
        answer = None
        variant = None
        for words in candidates:
            text = ask(words)
            if answer is None:
                answer = (words, text)
            if text == "<invalid>" or "<length" in text:
                continue
            if consistent(op, words, text):
                return words, text
            if variant is None:
                variant = (words, "<variant>\t" + text)
        return variant or answer

    if check:
        return recheck(rows, out, version, ask)
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 8) as pool:
        answers = list(pool.map(lambda r: first(r[0], r[2]), rows))
    lines = [
        "relift-amdgpu-kat\t1\t%s\t%s\tllvm-mc %s\t%s"
        % (t.isa, mcpu, version, " ".join(command[1:]))
    ]
    for (op, variant, _), (words, text) in zip(rows, answers):
        hexwords = " ".join("%08x" % w for w in words)
        lines.append("%s\t%d\t%s\t%s\t%s\t%s" % (op.encoding, op.opcode, op.name, variant, hexwords, text))
    with open(out, "w") as f:
        f.write("\n".join(lines) + "\n")


if __name__ == "__main__":
    sys.exit(main())
