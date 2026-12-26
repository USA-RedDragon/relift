import os
import random
import subprocess
import sys

W, H = 560, 192
HEADER = 8
SCEN = HEADER + 65536 + 65536
MONO, COLOR = W * H, W * H * 4

TEXT, MIXED, PAGE2, HIRES, STORE80, COL80, ALT, DHIRES = 1, 2, 4, 8, 16, 32, 64, 128
MODELS = {0: "II", 1: "II+", 2: "IIe", 3: "IIe enh", 4: "IIc"}


def row_base(line, hires, page2):
    r = line >> 3
    base = (0x4000 if page2 else 0x2000) + ((line & 7) << 10) if hires else (0x800 if page2 else 0x400)
    return base + ((r & 7) << 7) + (r >> 3) * 40


def scenario(model, fa, fb=0, col=0, line=0, flash=0, main=None, aux=None):
    return bytes([model, fa, fb, col, line, flash, 0, 0]) + bytes(main) + bytes(aux)


def random_ram(rng):
    return bytearray(rng.randbytes(65536))


def modes(model):
    e = model >= 2
    out = [("text40", TEXT), ("text40 page2", TEXT | PAGE2), ("lores", 0), ("lores page2", PAGE2),
           ("lores mixed", MIXED), ("hires", HIRES), ("hires page2", HIRES | PAGE2), ("hires mixed", HIRES | MIXED),
           ("hires mixed page2", HIRES | MIXED | PAGE2)]
    if e:
        out += [("text40 alt", TEXT | ALT), ("text80", TEXT | COL80), ("text80 alt", TEXT | COL80 | ALT),
                ("text80 page2", TEXT | COL80 | PAGE2), ("lores 80store page2", PAGE2 | STORE80),
                ("hires 80store page2", HIRES | PAGE2 | STORE80), ("lores mixed alt", MIXED | ALT),
                ("double lores", COL80 | DHIRES), ("double lores mixed", COL80 | DHIRES | MIXED),
                ("double lores page2", COL80 | DHIRES | PAGE2), ("double hires", HIRES | COL80 | DHIRES),
                ("double hires mixed", HIRES | COL80 | DHIRES | MIXED), ("double hires page2", HIRES | COL80 | DHIRES | PAGE2),
                ("hires dhires no 80col", HIRES | DHIRES), ("lores dhires no 80col", DHIRES)]
    return out


def hand_patterns(model):
    out = []
    e = model >= 2
    zero = bytearray(65536)
    for name, hi in (("bit7 clear", 0x00), ("bit7 set", 0x80)):
        m = bytearray(65536)
        for line in range(192):
            b = row_base(line, True, False)
            for c in range(40):
                m[b + c] = hi | ((0x2A, 0x55, 0x7F, 0x03, 0x60, 0x7E, 0x01, 0x40)[(c >> 1) & 7] if (line >> 3) & 1 else 0x7F if (c & 1) else 0x00)
        out.append(("hires bars " + name, HIRES, m, zero))
    for name, hi in (("bit7 clear", 0), ("bit7 set", 0x80)):
        m = bytearray(65536)
        for line in range(192):
            b = row_base(line, True, False)
            for c in range(40):
                m[b + c] = hi | (1 << ((c + line) % 7))
        out.append(("hires single dots " + name, HIRES, m, zero))
    m = bytearray(65536)
    for line in range(192):
        b = row_base(line, True, False)
        for c in range(40):
            m[b + c] = 0x7F if line % 8 < 2 else (0x01 if c % 2 else 0x40)
    out.append(("hires lines", HIRES, m, zero))
    if e:
        for name, flags in (("double lores nibbles", COL80 | DHIRES), ("double lores mixed nibbles", COL80 | DHIRES | MIXED)):
            m = bytearray(65536)
            a = bytearray(65536)
            for r in range(24):
                b = row_base(r * 8, False, False)
                for c in range(40):
                    m[b + c] = ((r + c) * 17) & 0xFF
                    a[b + c] = ((r * 5 + c * 3) * 17 + 0x31) & 0xFF
            out.append((name, flags, m, a))
        m = bytearray(65536)
        a = bytearray(65536)
        for line in range(192):
            b = row_base(line, True, False)
            for c in range(40):
                m[b + c] = (0x55 >> (c & 1)) & 0x7F
                a[b + c] = (0x2A << (c & 1)) & 0x7F
        out.append(("double hires pattern", HIRES | COL80 | DHIRES, m, a))
        m = bytearray(65536)
        a = bytearray(65536)
        for line in range(192):
            b = row_base(line, True, False)
            for c in range(40):
                nib = (line // 12 + c // 3) & 15
                v = [(nib >> k) & 1 for k in range(4)]
                bits = [v[(i) & 3] for i in range(28)]
                av = sum(bits[i] << i for i in range(7))
                mv = sum(bits[7 + i] << i for i in range(7))
                bv = [v[(i + 14 * c) & 3] for i in range(14)]
                a[b + c] = sum(bv[i] << i for i in range(7))
                m[b + c] = sum(bv[7 + i] << i for i in range(7))
        out.append(("double hires colour bars", HIRES | COL80 | DHIRES, m, a))
    return out


MID_COLUMNS = (1, 5, 12, 20, 27, 33, 39)


def midline_pairs(model):
    out = [("midline text to hires", TEXT, HIRES), ("midline lores to hires", 0, HIRES),
           ("midline hires to text", HIRES, TEXT), ("midline lores to text", 0, TEXT),
           ("midline text to lores", TEXT, 0), ("midline hires to lores", HIRES, 0),
           ("midline lores page2 toggle", 0, PAGE2), ("midline hires page2 toggle", HIRES, HIRES | PAGE2),
           ("midline text page2 toggle", TEXT, TEXT | PAGE2), ("midline mixed toggle", HIRES, HIRES | MIXED)]
    if model >= 2:
        out += [("midline text40 to text80", TEXT, TEXT | COL80), ("midline text80 to text40", TEXT | COL80, TEXT),
                ("midline lores to double lores", 0, COL80 | DHIRES),
                ("midline hires to double hires", HIRES, HIRES | COL80 | DHIRES),
                ("midline double hires to hires", HIRES | COL80 | DHIRES, HIRES),
                ("midline hires 80col toggle", HIRES, HIRES | COL80),
                ("midline hires dhires toggle", HIRES, HIRES | DHIRES),
                ("midline double lores to text80", COL80 | DHIRES, TEXT | COL80),
                ("midline 80store hires page2", HIRES | PAGE2, HIRES | PAGE2 | STORE80)]
    return out


def build(seed, per):
    rng = random.Random(seed)
    items = []
    for model in (0, 2, 3):
        for name, flags in modes(model):
            for k in range(per):
                for flash in (0, 1):
                    items.append((model, name, "random f%d" % flash,
                                  scenario(model, flags, flash=flash, main=random_ram(rng), aux=random_ram(rng))))
        for name, flags, m, a in hand_patterns(model):
            items.append((model, name, "hand", scenario(model, flags, main=m, aux=a)))
        for name, fa, fb in midline_pairs(model):
            for col in MID_COLUMNS:
                items.append((model, name, "mid", scenario(model, fa, fb, col, 90, 0, main=random_ram(rng), aux=random_ram(rng))))
    return items


def run(binpath, items, tmp):
    inp = os.path.join(tmp, "in.bin")
    rom = os.path.join(tmp, "rom.bin")
    subprocess.run([os.path.join(binpath, "apple2video-ours-step"), "rom", rom], check=True)
    results = []
    for start in range(0, len(items), 24):
        chunk = items[start:start + 24]
        with open(inp, "wb") as f:
            for it in chunk:
                f.write(it[3])
        subprocess.run([os.path.join(binpath, "apple2video-mame-step"), inp, rom, os.path.join(tmp, "mame.bin")], check=True)
        subprocess.run([os.path.join(binpath, "apple2video-ours-step"), "run", inp, os.path.join(tmp, "ours.bin")], check=True)
        with open(os.path.join(tmp, "mame.bin"), "rb") as fm, open(os.path.join(tmp, "ours.bin"), "rb") as fo:
            for it in chunk:
                mm = fm.read(MONO + 2 * COLOR)
                oo = fo.read(MONO + 2 * COLOR)
                results.append((it, mm, oo))
    return results


SATHER_7M = "documented deviation from MAME: Sather, Understanding the Apple IIe, p. 8-23 (7M LORES)"
SATHER_EDGE = "documented deviation from MAME: Sather, Understanding the Apple IIe, p. 8-25 (right edge dot)"


def lores7m_model(main):
    out = bytearray(MONO)
    for line in range(192):
        r = line >> 3
        base = 0x400 + ((r & 7) << 7) + (r >> 3) * 40
        for c in range(40):
            b = main[base + c]
            n = (b >> 4) if line & 4 else (b & 15)
            reg = n | (n << 4)
            for k in range(7):
                bit = (reg >> ((k + 2 * (c & 1)) & 7)) & 1
                out[line * W + c * 14 + 2 * k] = bit
                out[line * W + c * 14 + 2 * k + 1] = bit
    return bytes(out)


def edge_model(model, flags, main):
    out = bytearray(192)
    if model >= 2 or flags & TEXT or not flags & HIRES:
        return bytes(out)
    for line in range(192):
        if flags & MIXED and line >= 160:
            continue
        v = 256 + line + 1
        a = ((40 * ((v >> 6) & 3) - 0x58) & 0x7F) + (((v >> 3) & 7) << 7)
        if flags & MIXED and v & 0x20 and v & 0x80:
            addr = (0x800 if flags & PAGE2 else 0x400) + a
        else:
            addr = (0x4000 if flags & PAGE2 else 0x2000) + ((v & 7) << 10) + a
        last = main[row_base(line, True, bool(flags & PAGE2)) + 39]
        out[line] = 1 if (last & 0x80 and last & 0x40 and main[addr] & 0x80) else 0
    return bytes(out)


def run_edge(binpath, items, tmp):
    sel = [it for it in items if it[0] < 2 and it[2] != "mid" and "hires" in it[1]]
    inp = os.path.join(tmp, "edge-in.bin")
    outp = os.path.join(tmp, "edge-out.bin")
    with open(inp, "wb") as f:
        for it in sel:
            f.write(it[3])
    subprocess.run([os.path.join(binpath, "apple2video-ours-step"), "edge", inp, outp], check=True)
    rows = {}
    with open(outp, "rb") as f:
        for it in sel:
            got = f.read(192)
            if len(got) != 192:
                raise ValueError("missing or truncated edge output")
            sc = it[3]
            want = edge_model(sc[0], sc[1], sc[HEADER:HEADER + 65536])
            lit = sum(got)
            r = rows.setdefault((MODELS[sc[0]], it[1] + " right edge dot"), [0, 0, 0, 0])
            r[0] += 1
            r[1] += 192
            r[2] += lit
            r[3] += sum(1 for x, y in zip(got, want) if x != y)
        if f.read(1):
            raise ValueError("trailing edge output")
    return rows


def channel_stats(a, b):
    diff = 0
    worst = 0
    sumsq = 0
    for i in range(0, len(a), 4):
        if a[i:i + 3] != b[i:i + 3]:
            diff += 1
            for k in range(3):
                d = abs(a[i + k] - b[i + k])
                worst = max(worst, d)
    return diff, worst


def solid_stats(mame_ideal, ours, dots):
    diff = 0
    worst = 0
    total = 0
    for y in range(H):
        base = y * W
        row = dots[base:base + W]
        for x in range(7, W - 7):
            if not all(row[x + k] == row[x + k + 4] for k in range(-3, 0)):
                continue
            total += 1
            i = 4 * (base + x)
            c = mame_ideal[i:i + 3]
            o = ours[i:i + 3]
            if o != c:
                diff += 1
                worst = max(worst, max(abs(o[k] - c[k]) for k in range(3)))
    return total, diff, worst


def main():
    binpath = sys.argv[1]
    tmp = sys.argv[2]
    out = sys.argv[3]
    per = int(sys.argv[4]) if len(sys.argv) > 4 else 3
    items = build(1234, per)
    res = run(binpath, items, tmp)
    agg = {}
    for (model, name, kind, _), mm, oo in res:
        key = (MODELS[model], name)
        mono_m, mono_o = mm[:MONO], oo[:MONO]
        mism = sum(1 for x, y in zip(mono_m, mono_o) if x != y)
        ideal = channel_stats(mm[MONO:MONO + COLOR], oo[MONO:MONO + COLOR])
        ntsc = channel_stats(mm[MONO + COLOR:], oo[MONO + COLOR + COLOR:] if False else oo[MONO + COLOR:])
        a = agg.setdefault(key, [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0])
        a[0] += 1
        a[1] += MONO
        a[2] += mism
        a[3] += ideal[0]
        a[4] = max(a[4], ideal[1])
        a[5] += ntsc[0]
        a[6] = max(a[6], ntsc[1])
        a[7] += W * H
        if kind != "mid":
            st = solid_stats(mm[MONO:MONO + COLOR], oo[MONO + COLOR:], mm[:MONO])
            a[8] += st[0]
            a[9] += st[1]
            a[10] = max(a[10], st[2])
    dev = {}
    for (model, name, kind, sc), mm, oo in res:
        if model >= 2 and name == "lores dhires no 80col" and kind != "mid":
            ok = oo[:MONO] == lores7m_model(sc[HEADER:HEADER + 65536])
            dev.setdefault((MODELS[model], name), []).append(ok)
    edge = run_edge(binpath, items, tmp)
    bad = 0
    with open(out, "w") as f:
        f.write("model\tmode\tscreens\tdots\tmono_mismatch\tideal_diff_px\tideal_max_err\tntsc_diff_px\tntsc_max_err\tsolid_px\tsolid_diff_px\tsolid_max_err\tstatus\n")
        for (model, name), a in sorted(agg.items()):
            if (model, name) in dev:
                status = SATHER_7M if all(dev[(model, name)]) else "FAIL: ours differs from the Sather model"
            else:
                status = "match" if a[2] == 0 else "FAIL: mono mismatch"
            if status.startswith("FAIL"):
                bad += 1
            f.write("%s\t%s\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%s\n" % (model, name, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[8], a[9], a[10], status))
        for (model, name), a in sorted(edge.items()):
            if a[3]:
                status = "FAIL: ours differs from the Sather model"
                bad += 1
            else:
                status = "%s; edge dot lit on %d of %d lines" % (SATHER_EDGE, a[2], a[1])
            f.write("%s\t%s\t%d\t%d\t0\t0\t0\t0\t0\t0\t0\t0\t%s\n" % (model, name, a[0], a[1], status))
    print(open(out).read())
    if bad:
        sys.exit(1)


if __name__ == "__main__":
    main()
