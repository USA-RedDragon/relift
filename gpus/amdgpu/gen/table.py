"""Reader for the neutral AMD GPU ISA table (format in gpus/amdgpu/README.md).

Both the Rust back end (table2rs.py) and the known-answer builder (kat.py)
read tables through this module, so a table from any front end works with
both.
"""
import re


class Encoding:
    def __init__(self, name, bits, mask, value):
        self.name = name
        self.bits = bits
        self.mask = mask
        self.value = value
        self.fields = {}


class Op:
    def __init__(self, encoding, opcode, name, when, flags, operands):
        self.encoding = encoding
        self.opcode = opcode
        self.name = name
        self.when = when
        self.flags = flags
        self.operands = operands


class Operand:
    def __init__(self, field, kind, bits, io, format):
        self.format = format
        self.field = field
        self.kind = kind
        self.bits = bits
        self.input = "i" in io
        self.output = "o" in io


class Table:
    def __init__(self):
        self.isa = None
        self.arch = None
        self.source = None
        self.sha256 = None
        self.schema = None
        self.license = None
        self.encodings = []
        self.by_name = {}
        self.kinds = {}
        self.values = {}
        self.subfields = {}
        self.ops = []


def spans(text):
    return [tuple(int(x) for x in part.split(":")) for part in text.split("+")]


PATTERN = re.compile(r"^(.*)\{(-?\d+)(?:,(-?\d+))?\}$")


def run(lo, hi, text):
    """A value run as (lo, hi, prefix, start, step); step 0 is one name."""
    m = PATTERN.match(text)
    if not m:
        if lo != hi:
            raise ValueError(f"run {lo}..{hi} without a number: {text}")
        return (lo, hi, text, 0, 0)
    return (lo, hi, m[1], int(m[2]), int(m[3]) if m[3] else 1)


def when(text):
    if text == "-":
        return []
    alts = []
    for alt in text.split("|"):
        tests = []
        for term in alt.split("&"):
            field, values = term.split("=")
            tests.append((field, [int(v) for v in values.split(",")]))
        alts.append(tests)
    return alts


def read(path):
    t = Table()
    with open(path) as f:
        rows = [line.rstrip("\n").split("\t") for line in f if line.strip()]
    if rows[0] != ["relift-amdgpu-table", "1"]:
        raise ValueError(f"{path}: not a version 1 relift-amdgpu-table")
    for row in rows[1:]:
        kind = row[0]
        if kind == "isa":
            t.isa, t.arch, t.source, t.sha256, t.schema, t.license = row[1:7]
        elif kind == "enc":
            e = Encoding(row[1], int(row[2]), int(row[3], 16), int(row[4], 16))
            t.by_name[e.name] = e
            t.encodings.append(e)
        elif kind == "field":
            t.by_name[row[1]].fields[row[2]] = spans(row[3])
        elif kind == "opr":
            t.kinds[row[1]] = row[2]
            t.values.setdefault(row[1], [])
        elif kind == "val":
            t.values[row[1]].append(run(int(row[2]), int(row[3]), row[4]))
        elif kind == "sub":
            t.subfields.setdefault(row[1], {})[row[2]] = (spans(row[3]), [])
        elif kind == "subval":
            t.subfields[row[1]][row[2]][1].append(run(int(row[3]), int(row[4]), row[5]))
        elif kind == "op":
            operands = []
            if row[6] != "-":
                for item in row[6].split(","):
                    field, opr, bits, io, fmt = item.split(":")
                    operands.append(Operand(None if field == "-" else field, opr, int(bits), io, fmt))
                    t.kinds.setdefault(opr, "values")
            t.ops.append(Op(row[1], int(row[2]), row[3], when(row[4]), "" if row[5] == "-" else row[5], operands))
        else:
            raise ValueError(f"{path}: unknown row {kind}")
    return t
