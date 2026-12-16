"""Run two Game Boy programs for wasm32-wasip1 through the frame channel in Wasmtime
and require every frame to match byte for byte.
Usage: frames-compare.py REFERENCE.wasm CANDIDATE.wasm WORKDIR [FRAMES [FIRST LAST BIT]]
"""
import struct
import subprocess
import sys
from pathlib import Path

ref, cand, work = (Path(p).resolve() for p in sys.argv[1:4])
frames, first, last, bit = (int(x) for x in (sys.argv[4:8] + ['40', '10', '24', '0'][len(sys.argv[4:8]):]))
work.mkdir(parents=True, exist_ok=True)


def run(wasm, name):
    chan = work / name
    chan.mkdir(exist_ok=True)
    pad = bytes((1 << bit) if first <= i <= last else 0 for i in range(1, frames + 1))
    (chan / 'in').write_bytes(b''.join(b'K\0\0\0\4\0\0\0' + struct.pack('<I', m) for m in pad))
    (chan / 'out').write_bytes(b'')
    subprocess.run(['wasmtime', '--dir', '%s::/relift' % chan, str(wasm)], stdin=subprocess.DEVNULL, check=True)
    data = (chan / 'out').read_bytes()
    out, pos = [], 0
    while pos + 12 <= len(data):
        n = struct.unpack('<I', data[pos + 4:pos + 8])[0]
        if pos + 8 + n > len(data):
            break
        assert data[pos:pos + 1] == b'V'
        out.append(data[pos + 8:pos + 8 + n])
        pos += 8 + n
    return out


a, b = run(ref, 'ref'), run(cand, 'cand')
assert len(a) >= frames and len(b) >= frames, (len(a), len(b))
for i in range(frames):
    if a[i] != b[i]:
        raise SystemExit('frame %d differs' % (i + 1))
assert a[first - 2] != a[last - 1], 'the key changed nothing'
print('%d frames byte-identical (%d bytes each); key frames differ from idle' % (frames, len(a[0])))
