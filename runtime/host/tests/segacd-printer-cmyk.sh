#!/usr/bin/env bash
set -euo pipefail
repo=$(cd -- "$(dirname -- "$0")/../../.." && pwd)
cli=${1:?pass the absolute path of a built relift CLI}
mode=${2:-rom}
case $mode in rom|red-rom) ;; *) exit 2 ;; esac
test -x "$cli"
t=$(mktemp -d "${TMPDIR:-/tmp}/scc.XXXXXX")
export TMPDIR=$t XDG_DATA_HOME=$t/data XDG_CONFIG_HOME=$t/config XDG_CACHE_HOME=$t/xdg
trap 'rm -rf -- "$t"' EXIT
oracle=$repo/runtime/host/wasm/tests/genesis-printer-cmyk.py
python3 -B "$oracle" "$mode" "$t/cmyk.bin"
python3 - "$t" <<'PY'
from pathlib import Path
import struct
import sys

p = Path(sys.argv[1])
source = (p / 'cmyk.bin').read_bytes()
assert len(source) == 0x8000 and struct.unpack_from('>I', source, 4) == (0x400,)
bios = bytearray(source.ljust(0x20000, b'\0'))
struct.pack_into('>I', bios, 4, 0x200)
main = [0x13fc, 2, 0x00a1, 0x2001]
for dest, value in ((0, 0x2000), (4, 0x200), (0x200, 0x60fe0000)):
    main.extend((0x23fc, value >> 16, value & 0xffff, 2, dest))
main.extend((0x13fc, 1, 0x00a1, 0x2001, 0x4ef9, 0, 0x0400))
struct.pack_into(f'>{len(main)}H', bios, 0x200, *main)
(p / 'authored-bios.bin').write_bytes(bios)
disc = bytearray(32 * 2048)
disc[:16] = b'SEGADISCSYSTEM  '
disc[0x10:0x1b] = b'CMYK TRACE '
disc[0x1f0] = ord('U')
(p / 'disc.bin').write_bytes(disc)
(p / 'input.cue').write_text('FILE "disc.bin" BINARY\n TRACK 01 MODE1/2048\n INDEX 01 00:00:00\n')
PY
mkdir "$t/sample"
cd "$t/sample"
"$cli" --runtime-dir "$repo/runtime" --cache-dir "$t/cache" import --guest segacd "$t/input.cue"
python3 - "$t/authored-bios.bin" <<'PY'
from pathlib import Path
import json
import sys

p = Path('relift.toml')
text = p.read_text()
assert 'guest = "segacd"' in text
p.write_text(text + '\nbios = ' + json.dumps(sys.argv[1]) + '\n')
PY
"$cli" --runtime-dir "$repo/runtime" --cache-dir "$t/cache" -j4 build --package.appimage never
"$t/cache/projects/sample/build/host/sample" --headless --no-audio --frames 8 --dump-ram "$t/ram.bin" --relift-set genesis.p2.device=printer
shopt -s nullglob
paper=("$XDG_DATA_HOME"/relift/games/*/printer.ppm)
test "${#paper[@]}" -eq 1
if [ "$mode" = red-rom ]; then
    python3 -B "$oracle" red-ram "$t/ram.bin"
    rc=0
    python3 -B "$oracle" ppm "${paper[0]}" > "$t/red.log" 2>&1 || rc=$?
    cat "$t/red.log"
    test "$rc" -eq 1
    rg -q 'AssertionError: unexpected printer pixels:' "$t/red.log"
    printf 'SEGACD_CMYK_RED=1\n'
else
    python3 -B "$oracle" ram "$t/ram.bin"
    python3 -B "$oracle" ppm "${paper[0]}"
    printf 'SEGACD_CMYK_GREEN=0\n'
fi
