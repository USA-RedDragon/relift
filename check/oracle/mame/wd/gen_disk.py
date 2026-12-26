"""Write the synthetic test disks of the WD oracle as MAME MFI and RLFLOPPY.

Both files hold the same flux cells, so MAME's floppy_image_device and
relift's drive see the same track. usage: gen_disk.py OUTDIR

A cell's flux sits SHIFT positions after the cell's centre, so no
transition of the oracle scripts falls exactly on an instant the WD1772's
digital separator samples (every 125 ns from a whole-nanosecond command
time). MAME's drive places position p p ns after the start of a revolution
of 200,000,002.98 ns; with the centres at odd multiples of 1 us (MFM) or
2 us (FM), whole multiples of 125 ns, many transitions landed on a sample
instant, which MAME resolves through the double-precision rounding of its
flux times and relift exactly, so the two disagreed on which slot held them.
"""

import struct
import sys
import zlib

ROT = 200000000
SHIFT = 62
MG_F, MG_N, MG_E = 0x0, 0x1, 0x3
CYLS = 40


def crc16(data, crc=0xFFFF):
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) if crc & 0x8000 else crc << 1
            crc &= 0xFFFF
    return crc


def pattern(c, r, n):
    return bytes(((c * 59) + (r * 37) + i * 13 + 1) & 0xFF for i in range(n))


class Track:
    def __init__(self, mfm):
        self.mfm = mfm
        self.cells = []
        self.last = 0
        self.zones = []

    def raw(self, byte, clock=None):
        for i in range(7, -1, -1):
            d = (byte >> i) & 1
            if self.mfm:
                if clock is None:
                    c = 0 if (d or self.last) else 1
                else:
                    c = (clock >> i) & 1
                self.cells += [c, d]
            else:
                c = 1 if clock is None else (clock >> i) & 1
                self.cells += [c, d]
            self.last = d

    def bytes_(self, data):
        for b in data:
            self.raw(b)

    def fill(self, b, n):
        self.bytes_([b] * n)

    def mark(self, kind):
        if self.mfm:
            if kind == "iam":
                for _ in range(3):
                    self.raw(0xC2, 0x14)
                self.raw(0xFC)
            else:
                for _ in range(3):
                    self.raw(0xA1, 0x0A)
                self.raw(kind)
        else:
            if kind == "iam":
                self.raw(0xFC, 0xD7)
            else:
                self.raw(kind, 0xC7)

    def crc_start(self, mark):
        return crc16(([0xA1] * 3 if self.mfm else []) + [mark])

    def sector(self, c, h, r, n, data, dam=0xFB, id_crc_bad=False, data_crc_bad=False, no_dam=False, weak=None, g3=None):
        sync = 12 if self.mfm else 6
        g2 = 22 if self.mfm else 11
        if g3 is None:
            g3 = 54 if self.mfm else 27
        gap = 0x4E if self.mfm else 0xFF
        self.fill(0x00, sync)
        self.mark(0xFE)
        idf = [c, h, r, n]
        crc = crc16(idf, self.crc_start(0xFE))
        if id_crc_bad:
            crc ^= 0x5A5A
        self.bytes_(idf + [crc >> 8, crc & 0xFF])
        self.fill(gap, g2)
        if not no_dam:
            self.fill(0x00, sync)
            self.mark(dam)
            start = len(self.cells)
            crc = crc16(data, self.crc_start(dam))
            if data_crc_bad:
                crc ^= 0x1234
            self.bytes_(list(data) + [crc >> 8, crc & 0xFF])
            if weak is not None:
                a, b = weak
                self.zones.append((start + a * 16, start + b * 16))
        self.fill(gap, g3)

    def preamble(self):
        if self.mfm:
            self.fill(0x4E, 80)
            self.fill(0x00, 12)
            self.mark("iam")
            self.fill(0x4E, 50)
        else:
            self.fill(0xFF, 40)
            self.fill(0x00, 6)
            self.mark("iam")
            self.fill(0xFF, 26)

    def finish(self):
        total = 100000 if self.mfm else 50000
        gap = 0x4E if self.mfm else 0xFF
        while len(self.cells) < total:
            self.raw(gap)
        assert len(self.cells) <= total + 16, len(self.cells)
        self.cells = self.cells[:total]
        unit = ROT // total
        out = []
        zi = 0
        zones = sorted(self.zones)
        i = 0
        while i < total:
            if zi < len(zones) and i == zones[zi][0]:
                out.append((MG_N << 28) | (i * unit))
                out.append((MG_E << 28) | (zones[zi][1] * unit - 1))
                i = zones[zi][1]
                zi += 1
                continue
            if self.cells[i]:
                out.append((MG_F << 28) | (i * unit + unit // 2 + SHIFT))
            i += 1
        return out


def mfm_track(c):
    t = Track(True)
    t.preamble()
    if c == 2:
        t.sector(c, 0, 1, 0, pattern(c, 1, 128))
        t.sector(c, 0, 2, 1, pattern(c, 2, 256))
        t.sector(c, 0, 3, 3, pattern(c, 3, 1024))
        t.sector(c, 0, 4, 2, pattern(c, 4, 512), dam=0xF8)
        t.sector(c, 0, 5, 2, pattern(c, 5, 512), data_crc_bad=True)
        t.sector(c, 0, 6, 2, pattern(c, 6, 512), id_crc_bad=True)
        t.sector(c, 0, 7, 2, b"", no_dam=True)
        t.sector(0x22, 0, 8, 2, pattern(c, 8, 512))
        t.sector(c, 1, 9, 1, pattern(c, 9, 256))
    elif c == 3:
        for r in range(1, 10):
            t.sector(c, 0, r, 2, pattern(c, r, 512), weak=(100, 140) if r == 5 else None)
    else:
        for r in range(1, 10):
            t.sector(c, 0, r, 2, pattern(c, r, 512))
    return t.finish()


def fm_track(c):
    t = Track(False)
    t.preamble()
    if c == 2:
        t.sector(c, 0, 1, 0, pattern(c, 1, 128))
        t.sector(c, 0, 2, 1, pattern(c, 2, 256), dam=0xF8)
        t.sector(c, 0, 3, 1, pattern(c, 3, 256), dam=0xFA)
        t.sector(c, 0, 4, 1, pattern(c, 4, 256), dam=0xF9)
        t.sector(c, 0, 5, 1, pattern(c, 5, 256), data_crc_bad=True)
        t.sector(c, 0, 6, 1, pattern(c, 6, 256), id_crc_bad=True)
        t.sector(c, 0, 7, 1, b"", no_dam=True)
        t.sector(0x22, 0, 8, 1, pattern(c, 8, 256))
    elif c == 3:
        for r in range(1, 9):
            t.sector(c, 0, r, 1, pattern(c, r, 256), weak=(60, 90) if r == 5 else None)
    else:
        for r in range(1, 9):
            t.sector(c, 0, r, 1, pattern(c, r, 256))
    return t.finish()


def write_mfi(path, tracks, variant):
    hdr = b"MAMEFLOPPYIMAGE\0" + struct.pack("<IIII", CYLS, 1, 0x20353235, variant)
    blobs = []
    for cells in tracks:
        prev = 0
        delta = []
        for c in cells:
            pos = c & 0x0FFFFFFF
            delta.append((c & 0xF0000000) | (pos - prev))
            prev = pos
        raw = struct.pack("<%dI" % len(delta), *delta)
        blobs.append((zlib.compress(raw), len(raw)))
    off = len(hdr) + 16 * CYLS
    ent = b""
    for comp, size in blobs:
        ent += struct.pack("<IIII", off, len(comp), size, 0)
        off += len(comp)
    with open(path, "wb") as f:
        f.write(hdr + ent + b"".join(c for c, _ in blobs))


def write_rlfloppy(path, tracks):
    head = b"RLFLOPPY" + struct.pack("<IHBBIIH6x", 1, CYLS, 1, 1, 0, 32, 300)
    table_len = 32 * CYLS
    off = 32 + table_len
    table = b""
    body = b""
    for cells in tracks:
        table += struct.pack("<BBHIIII4xH2xB3x", 1, 0, 0, 0, off + len(body), len(cells), 0, 0, 0)
        body += struct.pack("<%dI" % len(cells), *cells)
    assert len(table) == table_len
    with open(path, "wb") as f:
        f.write(head + table + body)


def main():
    out = sys.argv[1]
    if len(sys.argv) > 2 and sys.argv[2] == "hatari":
        tracks = []
        for c in range(CYLS):
            t = Track(True)
            t.fill(0x4E, 60)
            for r in range(1, 10):
                t.sector(c, 0, r, 2, bytes(((c * 59) + (r * 37) + i * 13 + 1) & 0xFF for i in range(512)), g3=40)
            tracks.append(t.finish())
        write_rlfloppy(out + "/hatari.rlfloppy", tracks)
        return
    mfm = [mfm_track(c) for c in range(CYLS)]
    fm = [fm_track(c) for c in range(CYLS)]
    write_mfi(out + "/mfm.mfi", mfm, 0x44445353)
    write_rlfloppy(out + "/mfm.rlfloppy", mfm)
    write_mfi(out + "/fm.mfi", fm, 0x44535353)
    write_rlfloppy(out + "/fm.rlfloppy", fm)


if __name__ == "__main__":
    main()
