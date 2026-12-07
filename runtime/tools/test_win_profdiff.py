"""Tests win_profdiff.py on made-up PE images and perf dumps with known answers: a guest function split into a body
and a chained cold part, a second function, a leaf without .pdata, and a lifted image whose host code carries the
procedures of both functions and one runtime helper.

    python3 -I runtime/tools/test_win_profdiff.py
"""
import os
import struct
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import win_profdiff  # noqa: E402


def pe(path, base, sections, exc=(0, 0)):
    """Writes a PE32+ file whose file layout is its memory layout. sections: (name, rva, bytes)."""
    size = max(rva + len(data) for _, rva, data in sections)
    size = (size + 0xFFF) & ~0xFFF
    img = bytearray(size)
    struct.pack_into("<I", img, 0x3C, 0x40)
    img[0x40:0x44] = b"PE\0\0"
    struct.pack_into("<HHIIIHH", img, 0x44, 0x8664, len(sections), 0, 0, 0, 240, 0x22)
    o = 0x58
    struct.pack_into("<H", img, o, 0x20B)
    struct.pack_into("<Q", img, o + 24, base)
    struct.pack_into("<I", img, o + 56, size)
    struct.pack_into("<I", img, o + 108, 16)
    struct.pack_into("<II", img, o + 112 + 3 * 8, *exc)
    s = o + 240
    for i, (name, rva, data) in enumerate(sections):
        h = s + i * 40
        img[h:h + 8] = name.encode().ljust(8, b"\0")
        struct.pack_into("<IIII", img, h + 8, len(data), rva, len(data), rva)
        img[rva:rva + len(data)] = data
    with open(path, "wb") as fh:
        fh.write(img)


def guest_image(path):
    # .pdata at 0x3000: F1 body [0x1000,0x1100), F2 [0x1200,0x1300), F1 cold part [0x2000,0x2080) chained to F1.
    # A leaf function at 0x1400 has no entry.
    xdata = bytearray(0x40)
    xdata[0:4] = bytes([1, 0, 0, 0])  # version 1, no flags, no codes: F1
    xdata[0x10:0x14] = bytes([1, 0, 0, 0])  # F2
    xdata[0x20:0x24] = bytes([1 | (4 << 3), 0, 0, 0])  # UNW_FLAG_CHAININFO, no codes
    struct.pack_into("<III", xdata, 0x24, 0x1000, 0x1100, 0x4000)  # the parent's RUNTIME_FUNCTION
    pdata = struct.pack("<III", 0x1000, 0x1100, 0x4000) + struct.pack("<III", 0x1200, 0x1300, 0x4010) + \
        struct.pack("<III", 0x2000, 0x2080, 0x4020)
    sections = [(".text", 0x1000, b"\xcc" * 0x2000), (".pdata", 0x3000, pdata), (".xdata", 0x4000, bytes(xdata))]
    pe(path, 0x180000000, sections, exc=(0x3000, len(pdata)))


def main():
    with tempfile.TemporaryDirectory() as d:
        g, img, host = (os.path.join(d, n) for n in ("guest.dll", "lifted.dll", "host.dll"))
        guest_image(g)
        # host.dll: .text (runtime helper) at 0x1000, the lifted code (section relift) at 0x2000.
        pe(host, 0x180000000, [(".text", 0x1000, b"\xcc" * 0x100), ("relift", 0x2000, b"\xcc" * 0x400)])
        # The lifted image keeps the guest's layout at the guest's base and carries host.dll whole 0x6000 higher.
        pe(img, 0x140000000, [(".text", 0x1000, b"\xcc" * 0x2000), (".text", 0x7000, b"\xcc" * 0x100),
                              ("relift", 0x8000, b"\xcc" * 0x400)])
        procs = [(2, 0x0, 0x100, "win_000140001000"), (2, 0x100, 0x40, "win_000140002000_part1"),
                 (2, 0x200, 0x80, "win_000140001200"), (2, 0x300, 0x40, "win_000140001400"),
                 (1, 0x0, 0x20, "rl_helper")]
        nb, lb = 0x7F0000000000, 0x140000000
        native = [("t", 100, nb + 0x1010)] * 3 + [("t", 100, nb + 0x2010)] * 2 + [("t", 100, nb + 0x1210)] + \
            [("t", 100, nb + 0x1410)]
        lifted = [("t", 1000, lb + 0x8010)] * 4 + [("t", 1000, lb + 0x8110)] + [("t", 1000, lb + 0x8210)] + \
            [("t", 1000, lb + 0x8310)] + [("t", 1000, lb + 0x83F0)] + [("t", 1000, lb + 0x7008)]
        # read_script on a text dump: the mapping lines and the sample lines as perf script writes them.
        ns = os.path.join(d, "n.script")
        with open(ns, "w") as fh:
            fh.write("embed.exe PERF_RECORD_MMAP2 1/1: [0x%x(0x1000) @ 0 00:25 1 1]: rwxp Z:\\x\\guest.dll\n" % nb)
            for c, p, ip in native:
                fh.write("      %s  1/1  %d  %x (/tmp/perf-1.map)\n" % (c, p, ip))
        base, samples = win_profdiff.read_script(ns, "GUEST.dll")
        assert base == nb and samples == native, (base, samples[:2])
        (nc, ncnt, nnamed, ntot), (lc, lcnt, lnamed, ltot) = win_profdiff.compare(
            win_profdiff.Pe(g), win_profdiff.Pe(img), win_profdiff.Pe(host), procs, (nb, native), (lb, lifted))
        # The cold part's samples count under F1, the function it is a part of.
        assert ncnt[("fn", 0x1000)] == 5, ncnt
        assert ncnt[("fn", 0x2000)] == 0, ncnt
        assert ncnt[("fn", 0x1200)] == 1, ncnt
        assert ncnt[None] == 1 and nnamed == 600 and ntot == 700, (ncnt, nnamed, ntot)
        # Lifted: F1's procedure and its part, F2's, the leaf by its own entry, one sample in no procedure.
        assert lcnt[("fn", 0x1000)] == 5, lcnt
        assert lcnt[("fn", 0x1200)] == 1, lcnt
        assert lcnt[("leaf", 0x1400)] == 1, lcnt
        assert lcnt[("host", "rl_helper")] == 1, lcnt
        assert lcnt[None] == 1 and lnamed == 8000 and ltot == 9000, (lcnt, lnamed, ltot)
        procs_file = os.path.join(d, "procs.txt")
        with open(procs_file, "w") as fh:
            fh.write("".join("%d %d %d %s\n" % p for p in procs))
        assert win_profdiff.read_procs(procs_file) == procs
    print("ok win_profdiff: chained parts, leaves and lifted procedures")
    return 0


if __name__ == "__main__":
    sys.exit(main())
