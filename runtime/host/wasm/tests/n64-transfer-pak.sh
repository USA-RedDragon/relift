#!/usr/bin/env bash
set -euo pipefail
export RELIFT_CI=1 RUSTUP_AUTO_INSTALL=0
src=$PWD
t=$(mktemp -d /tmp/ptk.XXXXXX)
trap 'rm -rf -- "$t"' EXIT
export TMPDIR=$t ZIG_LOCAL_CACHE_DIR=$t/zig
files=runtime/host/wasm/tests
sha256sum "$files"/n64-transfer-pak.{c,mjs} scripts/ci/wasm-runtime-pack.py
python3 scripts/ci/wasm-runtime-pack.py n64 runtime "${1:?expected the wasm32-wasip1 devices archive}" "$t/pack" fixture
pack=$t/pack/relift-runtime-n64-wasm32
python3 - "$src" "$pack" <<'PY'
import json
from pathlib import Path
import sys

source, pack = map(Path, sys.argv[1:])
sys.path.insert(0, str(source / 'launcher/web'))
from stage import verify_pack

manifest = json.loads((pack / 'manifest.json').read_text())
verify_pack(pack, manifest, 'n64')
legacy = dict(manifest)
legacy.pop('devices')
try:
    verify_pack(pack, legacy, 'n64')
except ValueError as exc:
    assert 'invalid GB devices archive path' in str(exc), exc
else:
    raise AssertionError('N64 cartridge-enabled pack without devices was accepted')
legacy['defines'] = [flag for flag in manifest['defines'] if flag != '-DRL_N64_GB_CART']
verify_pack(pack, legacy, 'n64')
PY
mapfile -t flags < <(python3 -c 'import json,sys; from pathlib import Path; p=Path(sys.argv[1]); m=json.loads((p/"manifest.json").read_text()); print(*m["defines"], *("-I"+str(p/"include"/s) for s in m["include_dirs"]), *("-l"+s for s in m["link_libs"]), sep="\n")' "$pack")
cd "$t"
archives=("$pack/lib/librelift_runtime.a")
if [ -f "$pack/lib/librelift_gb_devices.a" ]; then archives+=("$pack/lib/librelift_gb_devices.a"); fi
zig cc -target wasm32-wasi -mcpu=generic -mtail-call -std=gnu11 -O2 -ffp-contract=off -Wl,-z,stack-size=1048576 "${flags[@]}" -UNDEBUG "$src/$files/n64-transfer-pak.c" "${archives[@]}" -o pak.wasm
node "$src/$files/n64-transfer-pak.mjs" pak.wasm
