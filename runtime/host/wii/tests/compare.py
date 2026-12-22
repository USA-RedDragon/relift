#!/usr/bin/env python3
"""Compare the cartridge fixture, including Dolphin's post-DMA capture."""

import argparse
import re
import wave
import zlib
from pathlib import Path

from PIL import Image, ImageChops


def fnv(data, bits=32):
    h, prime = (
        (2166136261, 16777619) if bits == 32 else (0xCBF29CE484222325, 0x100000001B3)
    )
    mask = (1 << bits) - 1
    for byte in data:
        h = (h ^ byte) * prime & mask
    return f"{h:0{bits // 4}x}"


def stereo(path):
    with wave.open(str(path)) as wav:
        assert wav.getnchannels() == wav.getsampwidth() == 2
        rate = wav.getframerate()
        data = wav.readframes(wav.getnframes())
    return rate, data


def converted(rate, data):
    # Each pair remains in WAV byte order; Dolphin has already decoded R/L BE DMA.
    result = bytearray()
    phase = 0
    for i in range(0, len(data), 4):
        phase += 48000
        while phase >= rate:
            phase -= rate
            result.extend(data[i : i + 4])
    return bytes(result)


def active(data):
    a, b = 0, len(data)
    while a < b and not any(data[a : a + 4]):
        a += 4
    while b > a and not any(data[b - 4 : b]):
        b -= 4
    return data[a:b]


parser = argparse.ArgumentParser()
parser.add_argument("linux", type=Path)
parser.add_argument("dolphin", type=Path)
args = parser.parse_args()
log = (args.dolphin / "Logs/dolphin.log").read_text()
assert "Starting core = Wii mode" in log and "DONE rc=0" in log
frames = sorted(args.linux.glob("frame*.png"))
expected = [
    (str(i + 1), fnv(Image.open(p).convert("RGB").tobytes()))
    for i, p in enumerate(frames)
]
assert len(expected) == 30 and expected == re.findall(r"RGB (\d+) ([0-9a-f]{8})", log)
ram = fnv((args.linux / "ram").read_bytes())
rate, pcm = stereo(args.linux / "pcm.wav")
h = fnv(pcm, 64)
assert "ram " + ram in log and "hash " + h in log
print(f"RGB {len(frames)}/{len(frames)} RAM {ram} PCM {h}")
last = Image.open(frames[-1]).convert("RGB")
words = bytes(
    c
    for r, g, b in zip(*[iter(last.tobytes())] * 3)
    for c in ((r // 85) | ((g // 85) << 2) | ([0, 104, 170, 255].index(b) << 4), 0)
)
assert f"crc {zlib.crc32(words):08x}" in log, (
    "pixel words must be hashed in guest byte order"
)
# Direct VI writes produce one dump, not one per guest picture.
vi = list((args.dolphin / "Dump/Frames").glob("*.png"))
assert vi, "no VI capture"
for path in vi:
    picture = Image.open(path).convert("RGB")
    assert picture.size == (640, 480)
    crop = picture.crop((64, 48, 576, 432))
    errors = []
    for frame in frames:
        image = (
            Image.open(frame).convert("RGB").resize(crop.size, Image.Resampling.NEAREST)
        )
        errors.append(
            max(hi for lo, hi in ImageChops.difference(image, crop).getextrema())
        )
    print(
        f"VI: nearest frame {errors.index(min(errors)) + 1}, maximum channel error {min(errors)}"
    )
    assert min(errors) <= 2
assert "DMA queued=0 gaps=0 missing_frames=0 dropped_frames=0" in log
ref = active(converted(rate, pcm))
dumps = [stereo(p) for p in (args.dolphin / "Dump/Audio").glob("*dspdump*.wav")]
(actual,) = [active(data) for rate, data in dumps if rate == 48000 and any(data)]
print(f"48 kHz DSP: {len(actual) // 4} active-span frames vs {len(ref) // 4} expected")
assert actual == ref and ref, "post-DMA WAV differs (including internal silence)"
