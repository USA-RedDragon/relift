"""Check a lifted cartridge's wasm32-wasip1 frames against the same cartridge built natively.

Usage: wasm-frames.py RELIFT WORKDIR ROM GUEST WIDTH HEIGHT FRAMES PRESS_FROM PRESS_TO KEYBIT

The program is imported once, built for this host and for wasm32-wasip1. The
native build runs headless and writes one PNG per frame with the first key held
over frames PRESS_FROM to PRESS_TO (1-based); the wasm build reads one key-mask
byte per frame on stdin in Wasmtime. Every frame must match byte for byte, and
the held frames must differ from the idle ones.
"""
from pathlib import Path
import os
import struct
import subprocess
import sys
import zlib

relift, work, rom, guest, width, height, frames, first, last, bit = sys.argv[1:11]
relift = str(Path(relift).resolve())
rom = str(Path(rom).resolve())
work = Path(work).resolve()
width, height, frames, first, last, bit = map(int, (width, height, frames, first, last, bit))
work.mkdir(parents=True, exist_ok=True)
cache = str(work / 'cache')


def run(*args, **kw):
    return subprocess.run(args, cwd=work, check=True, **kw)


def read_png(path):
    data = Path(path).read_bytes()
    assert data[:8] == b'\x89PNG\r\n\x1a\n', path
    pos, idat, w = 8, b'', None
    while pos < len(data):
        n, kind = struct.unpack('>I4s', data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + n]
        if kind == b'IHDR':
            w, h, depth, colour = struct.unpack('>IIBB', body[:10])
            assert (w, h, depth, colour) == (width, height, 8, 2), (w, h, depth, colour)
        if kind == b'IDAT':
            idat += body
        pos += 12 + n
    raw = zlib.decompress(idat)
    row = 1 + width * 3
    assert len(raw) == row * height
    assert all(raw[y * row] == 0 for y in range(height)), 'filtered rows'
    return b''.join(raw[y * row + 1:(y + 1) * row] for y in range(height))


run(relift, '--cache-dir', cache, 'import', rom)
built = run(relift, '--cache-dir', cache, 'build', '--dev', '--package.appimage', 'never',
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True).stdout
native = next(line.split('output: ', 1)[1].strip() for line in built.splitlines() if 'output: ' in line)
shots = work / 'shots'
shots.mkdir(exist_ok=True)
for old in shots.glob('*.png'):
    old.unlink()
env = dict(os.environ, RELIFT_INPUT_SCRIPT='%d+%d:p1.%s' % (first - 1, last - first + 1, sys.argv[11] if len(sys.argv) > 11 else 'a'))
run(str(native), '--headless', '--frames', str(frames), '--png-dir', str(shots), '--no-save', env=env,
    stdout=subprocess.DEVNULL)
run(relift, '--cache-dir', cache, 'build', '--target', 'wasm32-wasip1')
pad = bytes((1 << bit) if first <= i <= last else 0 for i in range(1, frames + 1))
chan = work / 'channel'
chan.mkdir(exist_ok=True)
(chan / 'in').write_bytes(b''.join(b'K\0\0\0\4\0\0\0' + struct.pack('<I', m) for m in pad))
(chan / 'out').write_bytes(b'')
subprocess.run(['wasmtime', '--dir', '%s::/relift' % chan, str(work / 'program.wasm')], cwd=work,
               stdin=subprocess.DEVNULL, check=True)
size = width * height * 3
data = (chan / 'out').read_bytes()
out, pos = b'', 0
for i in range(frames):
    kind, n = data[pos:pos + 1], struct.unpack('<I', data[pos + 4:pos + 8])[0]
    assert kind == b'V' and n == 4 + size, (kind, n)
    assert struct.unpack('<HH', data[pos + 8:pos + 12]) == (width, height)
    out += data[pos + 12:pos + 8 + n]
    pos += 8 + n
assert len(data) - pos <= 8 + 4 + size, 'extra output'
for i in range(frames):
    expected = read_png(shots / ('frame%06d.png' % (i + 1)))
    if out[i * size:(i + 1) * size] != expected:
        raise SystemExit('frame %d differs from the native build' % (i + 1))
    (work / ('wasm-%02d.rgb' % (i + 1))).write_bytes(out[i * size:(i + 1) * size])
idle = out[(first - 2) * size:(first - 1) * size]
held = out[last * size - size:last * size]
assert idle != held, 'the key changed nothing'
print('%s: %d frames match native; key frames differ from idle' % (guest, frames))
