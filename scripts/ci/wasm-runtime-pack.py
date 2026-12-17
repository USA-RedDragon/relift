"""Precompile one guest's runtime for wasm32-wasip1 so a browser only compiles the lifted C.

Usage: wasm-runtime-pack.py GUEST RUNTIME_DIR DEVICES_A OUT_DIR VERSION [ZIG]
Writes OUT_DIR/relift-runtime-GUEST-wasm32/ with include/ (the headers the lifted C
includes), lib/librelift_runtime.a, lib/<devices>.a and manifest.json
(guest, version, target, path, size, sha256 per file), then OUT_DIR/relift-runtime-GUEST-wasm32.tar.zst.
Only the gb guest is described so far; others add a row to GUESTS.
"""
import hashlib
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

GUESTS = {
    'gb': {
        'defines': ['-DRL_GB_LIFTED_ONLY'],
        'include': ['core', 'core/include', 'cpus/sm83', 'cpus/sm83/include', 'guests/gb', 'guests/gb/exact', 'guests/gb/exact/include'],
        'sources': ['core/desc.c', 'core/dispatch.c', 'core/crash.c', 'core/finish.c', 'core/thread.c', 'cpus/sm83/sm83.c', 'guests/gb/exact/exact.c',
                    'host/wasm/channel.c', 'host/wasm/gb.c', 'host/wasm/support.c'],
        'include_extra': ['host/wasm'],
    },
}

guest, runtime, devices, out, version = sys.argv[1:6]
zig = sys.argv[6] if len(sys.argv) > 6 else 'zig'
spec = GUESTS[guest]
runtime, devices, out = Path(runtime).resolve(), Path(devices).resolve(), Path(out).resolve()
name = f'relift-runtime-{guest}-wasm32'
root = out / name
shutil.rmtree(root, ignore_errors=True)
(root / 'lib').mkdir(parents=True)

for inc in spec['include'] + spec['include_extra']:
    for h in (runtime / inc).rglob('*.h'):
        dest = root / 'include' / h.relative_to(runtime)
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(h, dest)

flags = ['-target', 'wasm32-wasi', '-mtail-call', '-std=gnu11', '-O2', '-ffp-contract=off', *spec['defines']]
flags += ['-I' + str(runtime / i) for i in spec['include'] + spec['include_extra']]
with tempfile.TemporaryDirectory() as tmp:
    objects = []
    for i, src in enumerate(spec['sources']):
        obj = Path(tmp) / f'{i:02d}-{Path(src).stem}.o'
        subprocess.run([zig, 'cc', *flags, '-c', str(runtime / src), '-o', str(obj)], check=True)
        objects.append(str(obj))
    subprocess.run([zig, 'ar', 'rcs', str(root / 'lib/librelift_runtime.a'), *objects], check=True)
shutil.copyfile(devices, root / 'lib' / devices.name)
stager = Path(__file__).resolve().parents[1] / 'stage-runtime-notices.sh'
subprocess.run(['bash', str(stager), str(root / 'licenses')], check=True)

files = []
for p in sorted(root.rglob('*')):
    if p.is_file():
        data = p.read_bytes()
        files.append({'path': str(p.relative_to(root)), 'size': len(data), 'sha256': hashlib.sha256(data).hexdigest()})
(root / 'manifest.json').write_text(json.dumps({
    'guest': guest, 'version': version, 'target': 'wasm32-wasip1',
    'include': 'include', 'include_dirs': spec['include'] + spec['include_extra'], 'runtime': 'lib/librelift_runtime.a', 'devices': 'lib/' + devices.name,
    'defines': spec['defines'], 'files': files}, indent=1) + '\n')
subprocess.run(f'tar --sort=name --mtime=@0 --owner=0 --group=0 -cf - -C {out} {name} | zstd -q -f -T2 -3 -o {out}/{name}.tar.zst', shell=True, check=True)
print(out / f'{name}.tar.zst', (out / f'{name}.tar.zst').stat().st_size)
