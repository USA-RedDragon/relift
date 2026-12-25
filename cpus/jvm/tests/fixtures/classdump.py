"""Writes the methods (by class file path without .class) and constant pools of class files as tab-separated rows.

M file name descriptor access max_stack max_locals code-hex handler-pcs
P file index kind fields...

Pool kinds: I value, F bits, J value, D bits, S, C class, f/m/i class name
descriptor (Fieldref, Methodref, InterfaceMethodref). Part of relift, MIT.
"""

import struct
import sys


def u1(b, o):
    return b[o], o + 1


def u2(b, o):
    return struct.unpack_from(">H", b, o)[0], o + 2


def u4(b, o):
    return struct.unpack_from(">I", b, o)[0], o + 4


def dump(path, out):
    b = open(path, "rb").read()
    o = 8
    n, o = u2(b, o)
    cp = [None] * n
    i = 1
    while i < n:
        tag, o = u1(b, o)
        if tag == 1:
            ln, o = u2(b, o)
            cp[i] = ("utf8", b[o:o + ln].decode("utf-8", "replace"))
            o += ln
        elif tag in (3, 4):
            v, o = u4(b, o)
            cp[i] = ("int" if tag == 3 else "float", v)
        elif tag in (5, 6):
            hi, o = u4(b, o)
            lo, o = u4(b, o)
            cp[i] = ("long" if tag == 5 else "double", hi << 32 | lo)
            i += 1
        elif tag in (7, 8):
            x, o = u2(b, o)
            cp[i] = ("class" if tag == 7 else "string", x)
        elif tag in (9, 10, 11, 12):
            x, o = u2(b, o)
            y, o = u2(b, o)
            cp[i] = ({9: "f", 10: "m", 11: "i", 12: "nat"}[tag], x, y)
        else:
            raise SystemExit("%s: constant tag %d" % (path, tag))
        i += 1

    def utf(k):
        return cp[k][1]

    o += 2
    this, o = u2(b, o)
    cls = path[2:] if path.startswith("./") else path
    cls = cls[:-6] if cls.endswith(".class") else cls
    o += 2
    ni, o = u2(b, o)
    o += 2 * ni
    for k, e in enumerate(cp):
        if e is None:
            continue
        t = e[0]
        if t == "int":
            v = e[1] - (1 << 32) if e[1] >= 1 << 31 else e[1]
            out.append("P\t%s\t%d\tI\t%d" % (cls, k, v))
        elif t == "float":
            out.append("P\t%s\t%d\tF\t%08x" % (cls, k, e[1]))
        elif t == "long":
            v = e[1] - (1 << 64) if e[1] >= 1 << 63 else e[1]
            out.append("P\t%s\t%d\tJ\t%d" % (cls, k, v))
        elif t == "double":
            out.append("P\t%s\t%d\tD\t%016x" % (cls, k, e[1]))
        elif t == "string":
            out.append("P\t%s\t%d\tS" % (cls, k))
        elif t == "class":
            out.append("P\t%s\t%d\tC\t%s" % (cls, k, utf(e[1])))
        elif t in ("f", "m", "i"):
            owner = utf(cp[e[1]][1])
            nat = cp[e[2]]
            out.append("P\t%s\t%d\t%s\t%s\t%s\t%s" % (cls, k, t, owner, utf(nat[1]), utf(nat[2])))
    for _ in range(2):
        cnt, o = u2(b, o)
        for _ in range(cnt):
            acc, o = u2(b, o)
            name, o = u2(b, o)
            desc, o = u2(b, o)
            na, o = u2(b, o)
            for _ in range(na):
                an, o = u2(b, o)
                al, o = u4(b, o)
                body = b[o:o + al]
                o += al
                if utf(an) != "Code":
                    continue
                ms, mx, cl = struct.unpack_from(">HHI", body, 0)
                code = body[8:8 + cl]
                q = 8 + cl
                ne = struct.unpack_from(">H", body, q)[0]
                hs = sorted({struct.unpack_from(">H", body, q + 2 + 8 * j + 4)[0] for j in range(ne)})
                out.append("M\t%s\t%s\t%s\t%d\t%d\t%d\t%s\t%s" % (
                    cls, utf(name), utf(desc), acc, ms, mx, code.hex(), ",".join(map(str, hs)) or "-"))


rows = []
for p in sys.argv[1:]:
    dump(p, rows)
print("\n".join(rows))
