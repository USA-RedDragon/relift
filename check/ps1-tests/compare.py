#!/usr/bin/env python3 -I
import argparse
from pathlib import Path
import re
import struct
import sys
import zlib


STATUSES = {"pass", "known-fail", "nocap", "skip"}


def read_png(path):
    data = path.read_bytes()
    if not data.startswith(b"\x89PNG\r\n\x1a\n"):
        raise ValueError(f"not a PNG: {path}")
    pos, idat, palette = 8, [], b""
    while pos + 12 <= len(data):
        length, kind = struct.unpack_from(">I4s", data, pos)
        body = data[pos + 8:pos + 8 + length]
        pos += 12 + length
        if kind == b"IHDR":
            w, h, depth, color, comp, filt, interlace = struct.unpack(">2I5B", body)
            if (w, h) != (1024, 512) or comp or filt or interlace or color not in (0, 2, 3, 4, 6):
                raise ValueError(f"unsupported VRAM PNG: {path}")
            if depth != 8 and not (color == 3 and depth in (1, 2, 4)):
                raise ValueError(f"unsupported PNG depth: {path}")
        elif kind == b"PLTE":
            palette = body
        elif kind == b"IDAT":
            idat.append(body)
        elif kind == b"IEND":
            break
    channels = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[color]
    stride, bpp = (w * channels * depth + 7) // 8, max(1, channels * depth // 8)
    raw = zlib.decompress(b"".join(idat))
    if len(raw) != h * (stride + 1):
        raise ValueError(f"incorrect PNG payload length: {path}")
    prev = bytearray(stride)
    for y in range(h):
        offset = y * (stride + 1)
        mode, row = raw[offset], bytearray(raw[offset + 1:offset + 1 + stride])
        if mode not in range(5):
            raise ValueError(f"unsupported PNG filter {mode}: {path}")
        if mode:
            for j in range(stride):
                a = row[j - bpp] if j >= bpp else 0
                b = prev[j]
                c = prev[j - bpp] if j >= bpp else 0
                if mode == 1:
                    predictor = a
                elif mode == 2:
                    predictor = b
                elif mode == 3:
                    predictor = (a + b) // 2
                else:
                    p = a + b - c
                    predictor = min((a, b, c), key=lambda n: abs(p - n))
                row[j] = (row[j] + predictor) & 255
        if color == 3:
            mask = (1 << depth) - 1
            indices = [(row[x * depth // 8] >> (8 - depth - x * depth % 8)) & mask for x in range(w)]
            yield b"".join(palette[3 * i:3 * i + 3] for i in indices), 3
        elif color in (0, 4):
            yield b"".join(bytes((g, g, g)) for g in row[::channels]), 3
        else:
            yield row, channels
        prev = row


def vram_differs(vram, png):
    count = 0
    for y, (row, channels) in enumerate(read_png(png)):
        for x, v in enumerate(struct.unpack_from("<1024H", vram, y * 2048)):
            o = x * channels
            if (abs(((v & 31) << 3) - row[o]) > 7
                    or abs((((v >> 5) & 31) << 3) - row[o + 1]) > 7
                    or abs((((v >> 10) & 31) << 3) - row[o + 2]) > 7):
                count += 1
    return count


def tty(text, console=False):
    return [x.rstrip() for x in text.replace("\r", "").split("\n")
            if x.strip() and not x.startswith(("exit ", "ResetGraph", "[relift"))
            and not (console and x.startswith("%"))]


def grade(release, out, name):
    stem = name.replace("/", "_")
    err = out / (stem + ".err")
    if not err.exists():
        return "norun", "missing stderr"
    log = err.read_text(errors="replace")
    if log.startswith("skipped: "):
        return "skip", log.strip().removeprefix("skipped: ")
    status = re.search(r"^exit (\d+)\n?\Z", log, re.M)
    if status is None or int(status[1]) in (124, 125, 126, 127, 137):
        return "norun", "no completed run"
    stop = re.search(r"\[relift error stop\]\s*(.*)", log)
    stdout = out / (stem + ".out")
    if not stdout.is_file() or not re.search(r"^frames: \d+$", stdout.read_text(errors="replace"), re.M):
        return "norun", f"no harness report (exit {status[1]})"
    if int(status[1]) and not stop:
        return "norun", f"unexpected exit {status[1]}"
    if stop:
        return "known-fail", stop[1].partition("; report written")[0]
    folder = (release / name).parent
    captures, failures = [], []
    expected = folder / "psx.log"
    if expected.exists():
        a, b = tty(expected.read_text(errors="replace"), console=True), tty(log)
        if a == b[:len(a)]:
            captures.append("text ok")
        else:
            n = next((i for i, (want, got) in enumerate(zip(a, b)) if want != got), min(len(a), len(b)))
            failures.append(f"text line {n + 1}: want {(a + ['<end>'])[n]!r}, got {(b + ['<end>'])[n]!r}")
    bit_mode = re.search(r"-(15|24)bit(?:-dma)?$", name)
    images = [folder / "vram.png"]
    if bit_mode:
        images.append(folder / f"vram-{bit_mode[1]}bit.png")
    for image in images:
        if not image.is_file():
            continue
        path = out / (stem + ".vram")
        if not path.is_file() or path.stat().st_size != 1024 * 1024:
            return "norun", "missing or short VRAM dump"
        diff = vram_differs(path.read_bytes(), image)
        if diff:
            failures.append(f"{image.name}: {diff} pixels differ")
        else:
            captures.append(f"{image.name} ok")
    if failures:
        return "known-fail", "; ".join(failures + captures)
    return ("pass", "; ".join(captures)) if captures else ("nocap", "completed without a capture")


def read_expected(path):
    rows = {}
    for i, line in enumerate(path.read_text().splitlines(), 1):
        if not line or line.startswith("#"):
            continue
        fields = line.split("\t", 2)
        if len(fields) < 2 or fields[0] in rows or fields[1] not in STATUSES:
            raise ValueError(f"invalid expected outcome: {path}:{i}")
        rows[fields[0]] = fields[1]
    return rows


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("release", type=Path)
    parser.add_argument("out", type=Path, nargs="?")
    parser.add_argument("expected", type=Path, nargs="?")
    parser.add_argument("--part", default="1/1")
    parser.add_argument("--list", action="store_true")
    parser.add_argument("--write-expected", type=Path)
    args = parser.parse_args()
    names = sorted(p.relative_to(args.release).with_suffix("").as_posix()
                   for p in args.release.rglob("*.exe") if "tools" not in p.relative_to(args.release).parts)
    if len({n.replace("/", "_") for n in names}) != len(names):
        parser.error("colliding executable paths")
    part = re.fullmatch(r"([1-9]\d*)/([1-9]\d*)", args.part)
    if not part or not 1 <= int(part[1]) <= int(part[2]) <= len(names):
        parser.error("part must be I/N, with 1 <= I <= N <= number of programs")
    selected = names[int(part[1]) - 1::int(part[2])]
    if args.list:
        print(",".join(n.replace("/", "_") for n in selected))
        return 0
    if args.out is None:
        parser.error("missing output directory")
    expected = read_expected(args.expected) if args.expected else None
    stale = sorted(expected.keys() - set(names)) if expected is not None else []
    for name in stale:
        print(f"{name:45} STALE")
    bad = bool(stale)
    rows = []
    for name in selected:
        status, note = grade(args.release, args.out, name)
        want = expected.get(name) if expected is not None else status
        verdict = status
        if status == "norun":
            verdict = "NORUN"
        elif want is None:
            verdict = "UNLISTED"
        elif status != want:
            verdict = "NEW-PASS" if status == "pass" else "REGRESSION"
        bad |= verdict.isupper()
        print(f"{name:45} {verdict:10} {note[:200]}")
        rows.append(f"{name}\t{status}\t{note[:160]}\n")
    if not bad and args.write_expected:
        args.write_expected.write_text("".join(rows))
    return int(bad)


if __name__ == "__main__":
    sys.exit(main())
