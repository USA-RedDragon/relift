"""Precompile one guest's runtime for wasm32-wasip1 so a browser only compiles the lifted C.

Usage: wasm-runtime-pack.py GUEST RUNTIME_DIR DEVICES_A OUT_DIR VERSION [ZIG]
Writes OUT_DIR/relift-runtime-GUEST-wasm32/ with include/ (the headers the lifted C
includes), lib/librelift_runtime.a, optional lib/<devices>.a and manifest.json
(guest, version, target, path, size, sha256 per file), then OUT_DIR/relift-runtime-GUEST-wasm32.tar.zst.
GB requires DEVICES_A; N64 enables Transfer Pak cartridge support when supplied.
Use - for DEVICES_A otherwise.
"""
import hashlib
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

CONSOLE = {
    'roster': ['console-sources.txt'],
    'defines': ['-D_GNU_SOURCE', '-D_WASI_EMULATED_MMAN', '-D_WASI_EMULATED_SIGNAL', '-D_WASI_EMULATED_GETPID'],
    'link_libs': ['wasi-emulated-getpid', 'wasi-emulated-mman', 'wasi-emulated-signal'],
    'include_extra': [],
}
CONSOLE_HOST_SOURCES = ['host/wasm/support.c', 'host/wasm/fiber.c', 'host/wasm/channel.c']
CONSOLE_SOURCES = [
    *CONSOLE_HOST_SOURCES,
    'core/desc.c', 'core/dispatch.c', 'core/crash.c', 'core/sched.c',
    'core/sync.c', 'core/finish.c', 'core/thread.c',
]

GUESTS = {
    # Embedded Linux/AArch64 products compile their runtime into bridge.c.
    'library': {
        'defines': ['-DRL_EMBED_HEADER="core/embed/checked.h"', '-fno-strict-aliasing'],
        'include': ['core/include', 'cpus/arm64/include'],
        'include_extra': ['core/embed', 'cpus/arm64/embed', 'guests/linux/embed'],
    },
    'gb': {
        'roster': ['console-sources.txt', 'console-gb-sources.txt'],
        'defines': ['-D_GNU_SOURCE', '-D_WASI_EMULATED_MMAN', '-D_WASI_EMULATED_GETPID', '-D_WASI_EMULATED_SIGNAL', '-D_WASI_EMULATED_PROCESS_CLOCKS'],
        'link_libs': ['wasi-emulated-mman', 'wasi-emulated-getpid', 'wasi-emulated-signal', 'wasi-emulated-process-clocks'],
        'include': ['core', 'core/include', 'cpus/sm83', 'cpus/sm83/include', 'guests/gb', 'guests/gb/exact', 'guests/gb/exact/include'],
        'include_extra': ['host/wasm'],
    },
    'gba': {
        **CONSOLE,
        'include': ['core', 'core/include', 'cpus/arm32', 'cpus/arm32/include',
                    'guests/gba', 'guests/gba/ppu', 'guests/gba/run', 'guests/gba/run/include'],
        'sources': [*CONSOLE_SOURCES, 'cpus/arm32/arm32.c', 'cpus/arm32/cp15.c',
                    'guests/gba/run/cpu.c', 'host/wasm/gba.c'],
        'globs': ['guests/gba/*.c', 'guests/gba/ppu/*.c', 'guests/gba/bios/*.c'],
    },
    'genesis': {
        'defines': ['-DRL_WASM_JSPI'],
        'link_libs': ['wasi-emulated-getpid'],
        'include': ['core/include', 'core', 'cpus/m68k/include', 'cpus/m68k',
                    'cpus/z80/include', 'cpus/z80', 'guests/genesis', 'guests/genesis/run', 'guests/sms'],
        'include_extra': [],
        'roster': ['genesis-sources.txt'],
        'globs': ['guests/genesis/*.c'],
    },
    'sms': {
        **CONSOLE,
        'include': ['core', 'core/include', 'cpus/z80', 'cpus/z80/include',
                    'guests/sms', 'guests/sms/run', 'guests/sms/run/include', 'third_party/emu2149'],
        'sources': CONSOLE_HOST_SOURCES,
        'source_roster': 'sms-sources.txt',
        'globs': ['guests/sms/*.c'],
    },
    'supervision': {
        **CONSOLE,
        'include': ['core/include', 'core', 'cpus/mos6502/include', 'cpus/mos6502',
                    'guests/supervision', 'guests/supervision/run', 'host/wasm'],
        'sources': [*CONSOLE_HOST_SOURCES, 'core/desc.c', 'core/dispatch.c', 'core/ramcode.c',
                    'core/crash.c', 'core/sched.c', 'core/sync.c', 'core/finish.c', 'core/input_record.c',
                    'core/thread.c', 'cpus/mos6502/mos6502.c', 'guests/supervision/run/svmain.c'],
        'globs': ['guests/supervision/*.c'],
    },
    'n64': {
        **CONSOLE,
        'include': ['core', 'core/include', 'cpus/mips', 'cpus/mips/include',
                    'cpus/rsp', 'cpus/rsp/include', 'guests/n64', 'guests/n64/run', 'guests/n64/run/include'],
        'sources': [*CONSOLE_SOURCES, 'cpus/mips/mips.c', 'cpus/mips/cache.c', 'cpus/mips/fpu.c',
                    'cpus/mips/guard.c', 'cpus/mips/softfloat.c', 'cpus/mips/tlb.c',
                    'cpus/rsp/pipe.c', 'cpus/rsp/rsp.c', 'guests/n64/run/cpu.c', 'host/wasm/n64.c'],
        'globs': ['guests/n64/*.c'],
    },
    # Checked against relift/src/{wasm_c,nds}.rs in test_wasm_runtime_release.py.
    'nds': {
        'defines': ['-DRL_WASM_JSPI'],
        'link_libs': ['wasi-emulated-getpid'],
        'include': ['core/include', 'core', 'cpus/arm32/include', 'cpus/arm32',
                    'guests/nds', 'guests/nds/run', 'guests/nds/run/include',
                    'guests/nds/mbedtls_cfg', 'third_party/mbedtls/include'],
        'include_extra': [],
        'roster': ['nds-sources.txt'],
        'globs': ['guests/nds/*.c'],
    },
}

guest, runtime, devices, out, version = sys.argv[1:6]
zig = sys.argv[6] if len(sys.argv) > 6 else 'zig'
spec = GUESTS[guest]
if (guest == 'gb' and devices == '-') or (guest not in {'gb', 'n64'} and devices != '-'):
    raise SystemExit('DEVICES_A is required for gb, optional for n64 and - for other guests')
if guest == 'n64' and devices != '-':
    if Path(devices).name != 'librelift_gb_devices.a':
        raise SystemExit('N64 DEVICES_A must be named librelift_gb_devices.a')
    spec = {**spec, 'defines': [*spec['defines'], '-DRL_N64_GB_CART']}
runtime, out = Path(runtime).resolve(), Path(out).resolve()
include_dirs = spec['include'] + spec['include_extra']
if guest == 'nds':
    flags = subprocess.check_output(['make', '-s', '--no-print-directory', 'charter-teak-include'],
                                    cwd=runtime, text=True).split()
    if len(flags) != 1 or not flags[0].startswith('-I') or len(flags[0]) == 2:
        raise SystemExit('charter-teak-include did not return one Teak include directory')
    teak = flags[0][2:]
    if not (runtime / teak).is_dir():
        raise SystemExit(f'missing Teak include directory: {teak}')
    include_dirs.insert(include_dirs.index('cpus/arm32'), teak)
devices = None if devices == '-' else Path(devices).resolve()
name = f'relift-runtime-{guest}-wasm32'
root = out / name
shutil.rmtree(root, ignore_errors=True)
(root / 'lib').mkdir(parents=True)

stager = Path(__file__).resolve().parents[1] / 'stage-runtime-notices.sh'
if not stager.is_file():
    raise SystemExit(f'missing {stager}; apply the runtime-notices packaging dependency')
subprocess.run(['bash', str(stager), str(root / 'licenses')], check=True)
notice = root / 'licenses/runtime-NOTICES'
if not notice.is_file() or notice.stat().st_size == 0:
    raise SystemExit(f'missing or empty packaged notice: {notice}')
if devices is not None:
    generator = Path(__file__).with_name('gb-device-notices.py')
    subprocess.run([sys.executable, '-IB', generator, 'wasm32-wasip1', notice, devices], check=True)

for inc in include_dirs:
    for h in (runtime / inc).rglob('*.h'):
        dest = root / 'include' / h.relative_to(runtime)
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(h, dest)

flags = ['-target', 'wasm32-wasi', '-mcpu=generic', '-mtail-call', '-std=gnu11', '-O2', '-ffp-contract=off', *spec['defines']]
# Zig defaults to DWARF, including absolute SDK header paths. Also remap __FILE__.
flags += ['-g0', f'-ffile-prefix-map={runtime}=/relift/src/runtime']
flags += ['-I' + str(runtime / i) for i in include_dirs]
with tempfile.TemporaryDirectory() as tmp:
    objects = []
    wasm_host = Path(__file__).resolve().parents[2] / 'runtime/host/wasm'
    sources = [runtime / src for name in spec.get('roster', [])
               for src in (wasm_host / name).read_text().splitlines()]
    sources.extend(runtime / src for src in spec.get('sources', []))
    if source_roster := spec.get('source_roster'):
        sources.extend(runtime / src for src in (wasm_host / source_roster).read_text().splitlines())
    for pattern in spec.get('globs', []):
        sources.extend(sorted(runtime.glob(pattern)))
    for i, src in enumerate(sources):
        obj = Path(tmp) / f'{i:02d}-{Path(src).stem}.o'
        subprocess.run([zig, 'cc', *flags, '-c', str(src), '-o', str(obj)], check=True)
        objects.append(str(obj))
    if objects:
        subprocess.run([zig, 'ar', 'rcs', str(root / 'lib/librelift_runtime.a'), *objects], check=True)
if devices is not None:
    shutil.copyfile(devices, root / 'lib' / devices.name)

files = []
for p in sorted(root.rglob('*')):
    if p.is_file():
        data = p.read_bytes()
        files.append({'path': str(p.relative_to(root)), 'size': len(data), 'sha256': hashlib.sha256(data).hexdigest()})
(root / 'manifest.json').write_text(json.dumps({
    'guest': guest, 'version': version, 'target': 'wasm32-wasip1',
    'include': 'include', 'include_dirs': include_dirs,
    'link_libs': spec.get('link_libs', []),
    **({'runtime': 'lib/librelift_runtime.a'} if objects else {}),
    **({'devices': 'lib/' + devices.name} if devices is not None else {}),
    'defines': spec['defines'], 'files': files}, indent=1) + '\n')
subprocess.run(f'tar --sort=name --mtime=@0 --owner=0 --group=0 -cf - -C {out} {name} | zstd -q -f -T2 -3 -o {out}/{name}.tar.zst', shell=True, check=True)
print(out / f'{name}.tar.zst', (out / f'{name}.tar.zst').stat().st_size)
