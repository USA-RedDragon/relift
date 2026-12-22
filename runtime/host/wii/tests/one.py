"""Compare one completed Wii cartridge frame against the native runner."""
import pathlib
import re
import sys

native, wii = (pathlib.Path(p).read_text() for p in sys.argv[1:])
for pattern in (
    r"frames 1 crc [0-9a-f]+ ram [0-9a-f]+ vram [0-9a-f]+",
    r"audio frames [0-9]+ peak [0-9]+ hash [0-9a-f]+",
):
    expected = re.findall(pattern, native)
    observed = re.findall(pattern, wii)
    assert len(expected) == 1 and expected == observed, (expected, observed)
assert len(re.findall(r"RGB 1 [0-9a-f]+", wii)) == 1
assert "DMA queued=0 gaps=0 missing_frames=0 dropped_frames=0" in wii
assert "DONE rc=0" in wii
print("One Wii frame matches native video, RAM, VDP and source PCM hashes")
