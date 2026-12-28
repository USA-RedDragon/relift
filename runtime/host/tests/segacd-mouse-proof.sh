#!/usr/bin/env bash
set -euo pipefail
repo=$(cd -- "$(dirname -- "$0")/../../.." && pwd)
cli=${1:?pass the absolute path of a built relift CLI}
test -x "$cli"
t=$(mktemp -d "${TMPDIR:-/tmp}/scm.XXXXXX")
export TMPDIR=$t XDG_DATA_HOME=$t/data XDG_CONFIG_HOME=$t/conf XDG_CACHE_HOME=$t/xdg
trap 'rm -rf -- "$t"' EXIT
python3 -B "$repo/runtime/host/wasm/tests/genesis-mouse.py" direct "$t/source.bin"
python3 - "$t" <<'PY'
from pathlib import Path
import sys
p = Path(sys.argv[1]); bios = (p / 'source.bin').read_bytes()
assert len(bios) == 0x8000
import struct
bios = bytearray(bios.ljust(0x20000, b'\0'))
struct.pack_into('>I', bios, 4, 0x200)
main = [0x13fc, 2, 0x00a1, 0x2001]
for dest, val in [(0, 0x00002000), (4, 0x00000200), (0x200, 0x60fe0000)]:
    main.extend((0x23fc, val >> 16, val & 0xffff, 2, dest))
main.extend((0x13fc, 1, 0x00a1, 0x2001, 0x4ef9, 0, 0x0400))
struct.pack_into(f'>{len(main)}H', bios, 0x200, *main)
(p / 'own-bios.bin').write_bytes(bios)
disc = bytearray(32 * 2048)
disc[:16] = b'SEGADISCSYSTEM  '
disc[0x10:0x1b] = b'RELIFT PROB'
disc[0x1f0] = ord('U')
(p / 'data.bin').write_bytes(disc)
(p / 'input.cue').write_text('FILE "data.bin" BINARY\n TRACK 01 MODE1/2048\n INDEX 01 00:00:00\n')
PY
mkdir "$t/sample"
cd "$t/sample"
"$cli" --runtime-dir "$repo/runtime" --cache-dir "$t/cache" import --guest segacd "$t/input.cue"
python3 - "$t/own-bios.bin" <<'PY'
from pathlib import Path
import json, sys
p = Path('relift.toml'); text = p.read_text()
assert 'guest = "segacd"' in text
p.write_text(text + '\nbios = ' + json.dumps(sys.argv[1]) + '\n')
PY
"$cli" --runtime-dir "$repo/runtime" --cache-dir "$t/cache" -j4 build --package.appimage never
exe=$t/cache/projects/sample/build/host/sample
"$exe" --headless --no-audio --no-save --frames 10 --dump-ram "$t/ram" --relift-set genesis.p1.device=mouse
python3 - "$t/ram" <<'PY'
from pathlib import Path
import struct, sys
raw = Path(sys.argv[1]).read_bytes()
mark, ticks, bad, x, y, seen, held, moves = struct.unpack_from('>8H', raw)
print('Sega CD authored main CPU mouse loop', hex(mark), ticks, bad, x, y, seen, held, moves)
assert mark == 0x4d53 and ticks >= 8
assert (bad, x, y, seen, held, moves) == (0, 120, 88, 0, 0, 0)
PY
cc -fPIC -shared $(pkg-config --cflags sdl3) "$repo/runtime/host/tests/segacd-mouse-proof-sdl.c" -ldl -o "$t/pointer.so"
xvfb=
trap 'if [ -n "$xvfb" ]; then kill "$xvfb" 2>/dev/null || true; wait "$xvfb" 2>/dev/null || true; fi; rm -rf -- "$t"' EXIT
mkfifo "$t/display"
Xvfb -displayfd 3 -screen 0 1024x768x24 -noreset -nolisten tcp 3>"$t/display" >"$t/x.log" 2>&1 & xvfb=$!
read -t 15 -r display < "$t/display"
DISPLAY=":$display" SDL_VIDEO_DRIVER=x11 LD_PRELOAD="$t/pointer.so" RELIFT_VIDEO=sdl3 \
    "$exe" --no-save --no-audio --frames 270 --dump-ram "$t/live-ram" --relift-set genesis.p1.device=mouse --relift-set input.mouse.capture=false
python3 - "$t/live-ram" <<'PY'
from pathlib import Path
import struct, sys
raw = Path(sys.argv[1]).read_bytes()
def words(offset, n):
    return struct.unpack_from(f'>{n}H', raw, offset)
print('Mouse main', words(0, 8), 'RH', words(0x10, 4), 'LH', words(0x1a, 4), 'motion', words(0x40, 6), 'clicks', words(0x80, 6), words(0xc0, 6))
assert words(4, 1) == (0,), 'Sega CD mouse packets are valid'
assert words(0x40, 6) == (143, 77, 108, 94, 114, 103), 'Sega CD cursor trajectory'
assert words(0x4c, 8) == (0, 0, 180, 175, 319, 223, 316, 219), 'Sega CD guest cursor clips both bounds and moves away'
assert words(6, 5) == (316, 219, 7, 0, 7), 'Sega CD cursor/motion/buttons'
assert words(0x80, 6) == (143, 77, 1, 108, 94, 2), 'right-handed primary clicks'
assert words(0x8c, 9) == (316, 219, 1, 316, 219, 1, 316, 219, 2), 'Sega CD expired click is single; next quick click doubles'
assert words(0x10, 4) == (5, 2, 5, 2), 'independent click and double-click state'
assert words(0x1a, 4) == (2, 5, 2, 1), 'independent left-handed click and double-click state'
assert words(0xc0, 6) == (114, 103, 1, 114, 103, 2), 'left-handed primary clicks'
PY
