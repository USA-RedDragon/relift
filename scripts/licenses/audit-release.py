#!/usr/bin/env python3
"""Audit actual release artifacts described by a packaging receipt.

The receipt selects files, not attribution rules. Unknowns and missing or
stale staged text are fatal; publish only after the audit succeeds.
"""
import argparse
from hashlib import sha256
import tomllib
from contextlib import ExitStack, contextmanager
import json
from pathlib import Path
import re
import struct
import sys
import tempfile
import zipfile

from link_notices import audit, run
import runpy

ROOT = Path(__file__).resolve().parents[2]
REQUIRED = ('appimage', 'apk', 'macos')


def contained(root, value):
    path = (root / value).resolve()
    if Path(value).is_absolute() or not path.is_relative_to(root) or not path.exists():
        raise ValueError(f'bad receipt path {value!r}')
    return path


def expected_notice_path(kind, name):
    if kind == 'apk':
        return name == 'assets/licenses/runtime-NOTICES'
    if kind == 'macos':
        return re.fullmatch(r'(?:[^/]+\.app/)?Contents/Resources/licenses/runtime-NOTICES', name)
    if kind == 'appimage':
        return re.fullmatch(r'usr/share/licenses/[^/]+/runtime-NOTICES', name)
    raise ValueError(f'unknown package kind: {kind}')


@contextmanager
def appimage_dir(path):
    if path.is_dir():
        yield path
        return
    with path.open('rb') as f:
        header = f.read(64)
        if (len(header) != 64 or header[:4] != b'\x7fELF' or header[8:11] != b'AI\x02'
                or header[4] not in (1, 2) or header[5] not in (1, 2)):
            raise ValueError(f'{path}: not a supported Type 2 AppImage')
        order = '<' if header[5] == 1 else '>'
        is_64 = header[4] == 2
        offset, = struct.unpack_from(order + ('Q' if is_64 else 'I'), header, 40 if is_64 else 32)
        size, count = struct.unpack_from(order + 'HH', header, 58 if is_64 else 46)
        if offset < (64 if is_64 else 52) or not size or not count:
            raise ValueError(f'{path}: unsupported extended or missing ELF section table')
        offset += size * count
        f.seek(offset)
        if f.read(4) != b'hsqs':
            raise ValueError(f'{path}: no SquashFS at its ELF end')
    with tempfile.TemporaryDirectory(prefix='relift-appimage-audit-') as work:
        dest = Path(work) / 'AppDir'
        run('unsquashfs', '-quiet', '-no-progress', '-processors', '1', '-o', str(offset), '-d', dest, path)
        yield dest


def verify_staging(kind, path, expected):
    if path.is_dir():
        def names():
            return (p.relative_to(path).as_posix() for p in path.rglob('runtime-NOTICES')
                    if p.is_file() and p.resolve().is_relative_to(path))
        files = [name for name in names() if expected_notice_path(kind, name)]
        data = [(path / name).read_bytes() for name in files]
    else:
        with zipfile.ZipFile(path) as zip:
            files = [member for member in zip.infolist() if expected_notice_path(kind, member.filename)]
            data = [zip.read(member) for member in files]
    if data != [expected]:
        raise ValueError(f'{path}: {kind} package lacks one byte-exact canonical notice')


def runtime_inventory():
    generator = runpy.run_path(str(ROOT / 'scripts/ci/package_notices.py'))
    generator['check'](ROOT)
    manifest = json.loads((ROOT / generator['MANIFEST']).read_bytes())
    return (ROOT / manifest['output']).read_bytes(), {c['name'] for c in manifest['components']}


def ps4_inventory(lock):
    raw = lock.read_bytes()
    if raw != (ROOT / 'gpus/flipperc/Cargo.lock').read_bytes():
        raise ValueError('stale PS4 flipperc Cargo.lock')
    required = {'hashbrown', 'relift-gpu-flipper', 'relift-gpu-flipperc', 'relift-gpu-nv'}
    packages = tomllib.loads(raw.decode())['package']
    candidates = {name: sorted(p['version'] for p in packages if p['name'] == name)
                  for name in sorted(required)}
    if not all(candidates.values()):
        raise ValueError('incomplete PS4 Rust inventory')
    return {'lock_sha256': sha256(raw).hexdigest(), 'candidates': candidates,
            'qualification': 'Locked dependencies only; not evidence of linker retention or grant coverage.'}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('artifact_dir', type=Path)
    parser.add_argument('--out', type=Path)
    args = parser.parse_args()
    try:
        artifact_root = args.artifact_dir.resolve()
        receipt = json.loads((artifact_root / 'receipt.json').read_text())
        page, ids = runtime_inventory()
        packages = [contained(artifact_root, receipt['packages'][key]) for key in REQUIRED]
        rules = json.loads((ROOT / 'scripts/licenses/link-rules.json').read_text())
        archives = [contained(artifact_root, file) for file in receipt['archives']]
        wasi = contained(artifact_root, receipt['wasi_sysroot'])
        sysroot_archives = sorted(wasi.rglob('*.a'))
        if not archives or not sysroot_archives:
            raise ValueError('expected runtime and WASI sysroot archive inputs')
        binaries = [contained(artifact_root, file) for file in receipt['executables']]
        compile_dbs = [(entry['archive'], contained(artifact_root, entry['file'])) if isinstance(entry, dict)
                       else contained(artifact_root, entry) for entry in receipt['compile_databases']]
        maps = [contained(artifact_root, file) for file in receipt['link_maps']]
        if not binaries or not compile_dbs or not maps:
            raise ValueError('expected final executables, compilation databases and link maps')
        repo = Path(receipt['compilation_source_root'])
        if not repo.is_absolute():
            raise ValueError('compilation_source_root must be the build checkout’s absolute root')
        with ExitStack() as stack:
            if packages[0].is_file():
                binaries.append(packages[0])
            raw_provenance = receipt.get('archive_provenance', [])
            provenance = {str(contained(artifact_root, item['archive'])): contained(artifact_root, item['file'])
                          for item in raw_provenance}
            if len(provenance) != len(raw_provenance):
                raise ValueError('duplicate archive provenance path')
            pins = dict(line.split('=', 1) for line in (ROOT / 'scripts/toolchain/llvm-wasm/pins.env')
                        .read_text().splitlines() if line and not line.startswith('#'))
            for proof in provenance.values():
                record = json.loads(proof.read_bytes())
                key = {'wasi-libc': 'WASI_LIBC_SHA256', 'compiler-rt': 'LLVM_SHA256'}[record['profile']]
                if record['source_archive_sha256'] != pins[key]:
                    raise ValueError(f'{proof}: source archive differs from {key}')
            packages[0] = stack.enter_context(appimage_dir(packages[0]))
            for key, package in zip(REQUIRED, packages):
                verify_staging(key, package, page)
            result = audit(repo, compile_dbs, archives + sysroot_archives, binaries, packages, maps, rules, ids,
                           provenance=provenance)
        if 'ps4_flipper_lock' in receipt:
            result['ps4_flipper'] = ps4_inventory(contained(artifact_root, receipt['ps4_flipper_lock']))
        if args.out:
            with args.out.open('w', encoding='utf-8') as out:
                json.dump(result, out, indent=2)
                out.write('\n')
        else:
            print(json.dumps(result, indent=2))
        for unknown in result['unknown']:
            print(unknown, file=sys.stderr)
        return int(bool(result['unknown']))
    except (OSError, ValueError, TypeError, KeyError, zipfile.BadZipFile) as error:
        parser.exit(2, f'audit release: {error}\n')


if __name__ == '__main__':
    raise SystemExit(main())
