#!/usr/bin/env python3
"""Front end 1: AMD's machine-readable GPU ISA XML to the neutral table.

    xml2table.py <AMD_GPU_MR_ISA_XML_*.zip or amdgpu_isa_*.xml> <member> <isa> <out.tsv>

The XML is AMD's "Machine-Readable GPU ISA" (MIT, Copyright (c) 2026
Advanced Micro Devices, Inc., or its affiliates); `member` names the file
inside the zip (amdgpu_isa_rdna2.xml for gfx10_3). The table format is
described in gpus/amdgpu/README.md; table2rs.py turns it into Rust.
"""
import hashlib
import re
import sys
import xml.etree.ElementTree as ET
import zipfile


def bits(text):
    return int(text.strip(), 2)


def fixed(mask, idents, op):
    """Bits inside the identifier mask, outside the opcode, that every
    identifier agrees on."""
    keep = mask & ((1 << 64) - 1) & ~op
    first = idents[0]
    for ident in idents[1:]:
        keep &= ~(first ^ ident)
    return keep, first & keep


def expr(node):
    """An XML condition as a list of (field, op, values) terms joined by &&."""
    if node.tag == "lit":
        return [] if node.get("val") == "1" else None
    kind = node.get("type")
    kids = [k for k in node if k.tag != "ty"]
    if kind == "&&":
        out = []
        for k in kids:
            t = expr(k)
            if t is None:
                return None
            out.extend(t)
        return out
    if kind in ("==", "!=", ".within", ".notwithin"):
        field = [k for k in kids[0] if k.tag == "id"][-1].get("val")
        if kids[1].tag == "lit":
            values = [int(kids[1].get("val"))]
        else:
            values = [int(v.get("val")) for v in kids[1] if v.tag == "lit"]
        positive = kind in ("==", ".within")
        return [(field, positive, values)]
    raise ValueError(f"condition operator {kind}")


def runs(values):
    """Value names folded into runs: `s{0}` for s0..s105 from 0..105, and
    `{-1,-1}` for -1..-16 from 193..208 (the second number is the step)."""
    out = []
    for value, name in values:
        m = re.fullmatch(r"([A-Za-z_]*)(-?\d+)", name)
        if m and out and out[-1][3] == m[1]:
            lo, hi, text, prefix, start, step = out[-1]
            n = int(m[2])
            if hi + 1 == value and (step is None or start + step * (value - lo) == n) and abs(n - (start + (hi - lo) * (step or 0))) == 1:
                step = n - start if step is None else step
                if start + step * (value - lo) == n:
                    out[-1] = (lo, value, text, prefix, start, step)
                    continue
        if m:
            out.append((value, value, name, m[1], int(m[2]), None))
        else:
            out.append((value, value, name, None, 0, None))
    res = []
    for lo, hi, text, prefix, start, step in out:
        if hi == lo:
            res.append((lo, hi, text))
        elif step == 1:
            res.append((lo, hi, "%s{%d}" % (prefix, start)))
        else:
            res.append((lo, hi, "%s{%d,%d}" % (prefix, start, step)))
    return res


def main():
    src, member, isa, out = sys.argv[1:5]
    if src.endswith(".zip"):
        with zipfile.ZipFile(src) as z:
            data = z.read(member)
    else:
        data = open(src, "rb").read()
    sha = hashlib.sha256(data).hexdigest()
    root = ET.fromstring(data)
    doc = root.find("Document")
    if doc.findtext("License").strip() != "MIT":
        raise SystemExit("the ISA XML is not MIT licensed")
    spec = root.find("ISA")
    arch = spec.findtext("Architecture/ArchitectureName").strip()

    lines = ["relift-amdgpu-table\t1"]
    lines.append(
        "isa\t%s\t%s\t%s\t%s\t%s\t%s"
        % (isa, arch, member, sha, doc.findtext("SchemaVersion").strip(), doc.findtext("License").strip())
    )
    conditions = {}
    encodings = []
    for e in sorted(spec.find("Encodings"), key=lambda e: int(e.get("Order"))):
        name = e.findtext("EncodingName").strip()
        width = int(e.findtext("BitCount"))
        mask = bits(e.findtext("EncodingIdentifierMask"))
        idents = [bits(i.text) for i in e.find("EncodingIdentifiers")]
        fields = []
        op = 0
        for f in e.find("MicrocodeFormat/BitMap"):
            ranges = sorted(f.find("BitLayout"), key=lambda r: int(r.get("Order")))
            spans = "+".join("%d:%d" % (int(r.findtext("BitOffset")), int(r.findtext("BitCount"))) for r in ranges)
            first = int(ranges[0].findtext("BitOffset"))
            fname = f.findtext("FieldName").strip()
            fields.append((first, fname, spans))
            if fname == "OP":
                for r in ranges:
                    op |= ((1 << int(r.findtext("BitCount"))) - 1) << int(r.findtext("BitOffset"))
        keep, value = fixed(mask, idents, op)
        encodings.append(name)
        lines.append("enc\t%s\t%d\t%#x\t%#x" % (name, width, keep, value))
        for _, fname, spans in sorted(fields):
            lines.append("field\t%s\t%s\t%s" % (name, fname, spans))
        for c in e.find("EncodingConditions"):
            x = c.find("CondtionExpression")
            terms = [] if x is None else expr([k for k in x][0])
            conditions[(name, c.findtext("ConditionName").strip())] = terms

    for t in spec.find("OperandTypes"):
        tname = t.findtext("OperandTypeName").strip()
        if t.get("IsPartitioned") == "true":
            lines.append("opr\t%s\tpartitioned" % tname)
            subs = []
            for f in t.find("MicrocodeFormat/BitMap"):
                ranges = sorted(f.find("BitLayout"), key=lambda r: int(r.get("Order")))
                spans = "+".join("%d:%d" % (int(r.findtext("BitOffset")), int(r.findtext("BitCount"))) for r in ranges)
                subs.append((int(ranges[0].findtext("BitOffset")), f.findtext("FieldName").strip(), spans, f))
            for _, fname, spans, f in sorted(subs, key=lambda x: x[:2]):
                lines.append("sub\t%s\t%s\t%s" % (tname, fname, spans))
                values = sorted({int(v.findtext("Value")): v.findtext("Name").strip() for v in f.iter("PredefinedValue")}.items())
                for lo, hi, text in runs(values):
                    lines.append("subval\t%s\t%s\t%d\t%d\t%s" % (tname, fname, lo, hi, text))
            continue
        lines.append("opr\t%s\tvalues" % tname)
        values = sorted({int(v.findtext("Value")): v.findtext("Name").strip() for v in t.iter("PredefinedValue")}.items())
        for lo, hi, text in runs(values):
            lines.append("val\t%s\t%d\t%d\t%s" % (tname, lo, hi, text))

    rows = []
    for ins in spec.find("Instructions"):
        iname = ins.findtext("InstructionName").strip()
        flags = ins.find("InstructionFlags")
        flag = "".join(
            letter
            for letter, tag in (
                ("b", "IsBranch"),
                ("c", "IsConditionalBranch"),
                ("i", "IsIndirectBranch"),
                ("t", "IsProgramTerminator"),
                ("x", "IsImmediatelyExecuted"),
            )
            if flags.findtext(tag).strip() == "TRUE"
        ) or "-"
        grouped = {}
        for ie in ins.find("InstructionEncodings"):
            enc = ie.findtext("EncodingName").strip()
            opcode = int(ie.findtext("Opcode"), int(ie.find("Opcode").get("Radix")))
            cond = ie.findtext("EncodingCondition").strip()
            ops = []
            for o in sorted(ie.find("Operands"), key=lambda o: int(o.get("Order"))):
                if o.get("IsImplicit") == "true":
                    continue
                io = ("i" if o.get("Input") == "true" else "") + ("o" if o.get("Output") == "true" else "")
                fmt = (o.findtext("DataFormatName") or "FMT_ANY").strip()
                fmt = fmt[len("FMT_"):] if fmt.startswith("FMT_") else fmt
                ops.append([(o.findtext("FieldName") or "-").strip(), o.findtext("OperandType").strip(), int(o.findtext("OperandSize")), io, fmt])
            grouped.setdefault((enc, opcode), []).append((cond, ops))
        for (enc, opcode), variants in grouped.items():
            alts = []
            for cond, _ in variants:
                terms = conditions.get((enc, cond), [])
                alts.append(tuple(sorted((f, tuple(v)) for f, pos, v in terms if pos)))
            alts = sorted(set(alts), key=lambda a: (len(a), a))
            alts = [a for a in alts if not any(set(b) < set(a) for b in alts)]
            when = "-" if () in alts else "|".join(
                "&".join("%s=%s" % (f, ",".join(str(x) for x in v)) for f, v in a) for a in alts
            )

            def literals(variant):
                return sum(1 for op in variant[1] if op[0] == "LITERAL" and not op[1].startswith("OPR_SIMM"))

            cond, ops = min(variants, key=literals)
            targets = [f for f, pos, v in conditions.get((enc, cond), []) if pos and v == [255]]
            for op in ops:
                if op[0] == "LITERAL" and not op[1].startswith("OPR_SIMM"):
                    if not targets:
                        raise SystemExit(f"{iname} {enc} {cond}: a literal operand with no field")
                    op[0] = targets.pop(0)
            operands = ",".join("%s:%s:%d:%s:%s" % tuple(op) for op in ops) or "-"
            rows.append((encodings.index(enc), opcode, iname, "op\t%s\t%d\t%s\t%s\t%s\t%s" % (enc, opcode, iname, when, flag, operands)))
    for _, _, _, line in sorted(rows):
        lines.append(line)
    with open(out, "w") as f:
        f.write("\n".join(lines) + "\n")


if __name__ == "__main__":
    main()
