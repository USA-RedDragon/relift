"""Build the synthetic GB cartridge; verify its P1-driven palette over the host channel in Wasmtime."""

import base64
from pathlib import Path
import runpy
import subprocess
import sys
from urllib.request import urlopen

from check_gb_device_symbols import check_wasm
from wasm_host_packets import key_frames, video_frames

root = Path(__file__).resolve().parents[2]
gen = runpy.run_path(str(root / 'runtime/guests/gb/devtests/gen_roms.py'))
# Draw RL in two tiles, then keep sampling P1 and switch palette on A.
rows = ['11110 10000', '10001 10000', '10001 10000', '11110 10000',
        '10100 10000', '10010 10000', '10001 11111']
tile_map = bytearray(32 * 18)
for y, row in enumerate(rows, 5):
    for x, pixel in enumerate(row, 4):
        tile_map[y * 32 + x] = int(pixel == '1')
tiles = bytes(16) + bytes([255] * 16)
setup = (bytes.fromhex('f3 af e040') + gen['copy'](0x200, 0x8000, len(tiles))
         + gen['copy'](0x300, 0x9800, len(tile_map)) + bytes.fromhex('3e91 e040'))
loop = bytes.fromhex('3e10 e000 f000 e601 2804 3ee4 1802 3e1b e047 c3')
code = setup + loop + (0x150 + len(setup)).to_bytes(2, 'little')
work = Path(sys.argv[2]).resolve()
work.mkdir(parents=True, exist_ok=True)
rom = work / 'pad.gb'
rom.write_bytes(gen['cartridge']([(0x150, code), (0x200, tiles), (0x300, tile_map)]))
relift = str(Path(sys.argv[1]).resolve())
for args in [['import', str(rom)], ['build', '--target', 'wasm32-wasip1']]:
    subprocess.run([relift, '--cache-dir', str(work / 'cache'), *args], cwd=work, check=True)
module = work / 'program.wasm'
check_wasm(module)
viewer = (work / 'index.html').read_bytes()
template = (root / 'runtime/host/wasm/index.html').read_bytes()
identity = b'<p id="game-title">relift</p>'
assert template.count(identity) == 1
inputs = b'\n'.join(line.removeprefix(b'export ') for line in
                    (root / 'runtime/host/wasm/input.js').read_bytes().splitlines())
template = template.replace(b"'RELIFT_BROWSER_INPUT';", inputs)
fonts = root / 'assets/fonts'
template = template.replace(b'RELIFT_MENU_FONT', base64.b64encode((fonts / 'NotoSans-Bold.ttf').read_bytes()))
template = template.replace(b'RELIFT_FONT_LICENSE', base64.b64encode((fonts / 'LICENSE-NotoSans.txt').read_bytes()))
assert viewer == template.replace(identity, b'<p id="game-title">RELIFTCB</p>')
assert (work / 'licenses/runtime-NOTICES').is_file()
with subprocess.Popen([relift, 'serve-web', '--port', '0'], cwd=work, text=True, stdout=subprocess.PIPE) as server:
    try:
        ready = server.stdout.readline().strip()
        assert ready.startswith('Open http://127.0.0.1:'), ready
        with urlopen(ready.removeprefix('Open '), timeout=5) as page:
            assert page.headers['Cross-Origin-Opener-Policy'] == 'same-origin'
            assert page.headers['Cross-Origin-Embedder-Policy'] == 'require-corp'
            assert page.read() == viewer
    finally:
        server.terminate()
size = 160 * 144 * 3
keys = key_frames(12, 5, 8, 27)
chan = work / 'channel'
chan.mkdir(exist_ok=True)
(chan / 'in').write_bytes(keys)
(chan / 'out').write_bytes(b'')
subprocess.run(['wasmtime', '--dir', '%s::/relift' % chan, str(module)], cwd=work, stdin=subprocess.DEVNULL, check=True)
data = (chan / 'out').read_bytes()
frames = video_frames(data, size)
assert len(frames) == 12, len(frames)
for i, label in [(3, 'idle'), (7, 'pressed'), (11, 'released')]:
    rgb = frames[i]
    assert len(set(zip(*[iter(rgb)]*3))) == 2, label
    (work / (label + '.rgb')).write_bytes(rgb)
assert (work/'idle.rgb').read_bytes() == (work/'released.rgb').read_bytes() != (work/'pressed.rgb').read_bytes()
