#!/usr/bin/env bash
set -euo pipefail
repo=$(cd -- "$(dirname -- "$0")/../../.." && pwd)
cli=${1:?pass the absolute path of a built relift CLI}
mode=${2:-green}
case $mode in red|green) ;; *) exit 2 ;; esac
test -x "$cli"
t=$(mktemp -d "${TMPDIR:-/tmp}/ska.XXXXXX")
export TMPDIR=$t XDG_DATA_HOME=$t/data XDG_CONFIG_HOME=$t/conf XDG_CACHE_HOME=$t/xdg
xvfb=
trap 'if [ -n "$xvfb" ]; then kill "$xvfb" 2>/dev/null || true; wait "$xvfb" 2>/dev/null || true; fi; rm -rf -- "$t"' EXIT
options=()
if [ "$mode" = red ]; then options+=(--ignore-caps); fi
python3 -B "$repo/runtime/host/wasm/tests/genesis-keyboard-ascii.py" "$t/cart.bin" "${options[@]}"
python3 -B - "$t" <<'PY'
from pathlib import Path
from struct import pack_into, unpack_from
import sys

root = Path(sys.argv[1])
cart = (root / 'cart.bin').read_bytes()
assert len(cart) == 0x8000 and unpack_from('>I', cart, 4) == (0x400,)
bios = bytearray(cart.ljust(0x20000, b'\0'))
pack_into('>I', bios, 4, 0x200)
main = [0x13fc, 2, 0x00a1, 0x2001]
for dest, value in ((0, 0x2000), (4, 0x200), (0x200, 0x60fe0000)):
    main.extend((0x23fc, value >> 16, value & 0xffff, 2, dest))
main.extend((0x13fc, 1, 0x00a1, 0x2001, 0x4ef9, 0, 0x0400))
pack_into(f'>{len(main)}H', bios, 0x200, *main)
(root / 'authored-bios.bin').write_bytes(bios)
disc = bytearray(32 * 2048)
disc[:16] = b'SEGADISCSYSTEM  '
disc[0x10:0x1b] = b'ASCII TRACE'
disc[0x1f0] = ord('U')
(root / 'disc.bin').write_bytes(disc)
(root / 'input.cue').write_text('FILE "disc.bin" BINARY\n TRACK 01 MODE1/2048\n INDEX 01 00:00:00\n')
PY
mkdir "$t/sample"
cd "$t/sample"
"$cli" --runtime-dir "$repo/runtime" --cache-dir "$t/cache" import --guest segacd "$t/input.cue"
python3 -B - "$t/authored-bios.bin" <<'PY'
from pathlib import Path
import json
import sys

p = Path('relift.toml')
text = p.read_text()
assert 'guest = "segacd"' in text
p.write_text(text + '\nbios = ' + json.dumps(sys.argv[1]) + '\n')
PY
"$cli" --runtime-dir "$repo/runtime" --cache-dir "$t/cache" -j4 build --package.appimage never
exe=$t/cache/projects/sample/build/host/sample
"$exe" --headless --no-audio --no-save --frames 10 --dump-ram "$t/idle" --relift-set genesis.p2.device=keyboard
cc -fPIC -shared $(pkg-config --cflags sdl3) "$repo/runtime/host/tests/segacd-keyboard-ascii-sdl.c" -ldl -o "$t/keyboard.so"
mkfifo "$t/display"
Xvfb -displayfd 3 -screen 0 1024x768x24 -noreset -nolisten tcp 3>"$t/display" >"$t/x.log" 2>&1 & xvfb=$!
read -t 15 -r display < "$t/display"
DISPLAY=":$display" SDL_VIDEO_DRIVER=x11 LD_PRELOAD="$t/keyboard.so" RELIFT_VIDEO=sdl3 \
    "$exe" --no-save --no-audio --frames 180 --dump-ram "$t/live" --relift-set genesis.p2.device=keyboard
rc=0
python3 -B - "$t" > "$t/result" 2>&1 <<'PY' || rc=$?
from pathlib import Path
import sys

root = Path(sys.argv[1])
tag = bytes.fromhex('9bc6f35ae94dc8d4')

def trace(name, count):
    raw = (root / name).read_bytes()
    assert raw[0x100:0x108] == tag, 'authored keyboard guest did not start'
    data = raw[0x108:0x108 + 2 * count + 1]
    assert data[-1] == 0xff, 'guest logged the exact number of key makes'
    return data[:-1:2], data[1:-1:2]

assert trace('idle', 0) == (b'', b'')
scans, ascii_codes = trace('live', 8)
assert scans == bytes((0x1c, 0x1c, 0x16, 0x58, 0x1c, 0x1c, 0x16, 0x83)), scans.hex()
assert ascii_codes == b'aA!\0Aa!\0', f'guest Caps Lock ASCII mismatch: {ascii_codes!r}'
print('Sega CD keyboard: exact native key scancodes and ASCII')
PY
cat "$t/result"
if [ "$mode" = red ]; then
    test "$rc" -eq 1
    rg -q 'AssertionError: guest Caps Lock ASCII mismatch' "$t/result"
else
    test "$rc" -eq 0
fi
printf 'SEGACD_KEYBOARD_%s=%s\n' "$mode" "$rc"
