#!/usr/bin/env python3
"""Stage the browser Launcher and explicitly selected unpacked releases locally (POSIX)."""
import argparse
import hashlib
import json
import re
import runpy
import shutil
import subprocess
from pathlib import Path

from serve import open_regular


WEB = Path(__file__).absolute().parent
SHARED = {'input.js': WEB.parents[1] / 'runtime/host/wasm/input.js'}
SHARED.update({name: WEB.parents[1] / name for name in ('assets/fonts/NotoSans-Bold.ttf', 'assets/fonts/LICENSE-NotoSans.txt')})
N64_TRANSFER_PAK = 'runtime-n64-transfer-pak'
OPTIONAL_CONSOLES = ('gba', 'n64', 'sms', 'genesis', 'supervision')
ASSETS = ('manifest.webmanifest', 'audio.js', 'bridge.js', 'build.js', 'data.js',
          'events.js', 'input.js', 'git.js', 'git-pack.js', 'n64-transfer-picker.css', 'n64-transfer-picker.js', 'notice-link.js', 'notices.js', 'pads.js', 'preflight.js', 'run-worker.js', 'save-worker.js',
          'shared.js', 'slice-worker.js', 'wasi-host.js', 'worker.js',
          'assets/fonts/NotoSans-Bold.ttf', 'assets/fonts/LICENSE-NotoSans.txt')


def copy(source, dest):
    stream, _ = open_regular(source.absolute())
    with stream:
        dest.parent.mkdir(parents=True, exist_ok=True)
        with dest.open('xb') as out:
            shutil.copyfileobj(stream, out)


def verify_wasm(path):
    with path.open('rb') as stream:
        if stream.read(8) != b'\0asm\1\0\0\0':
            raise ValueError(f'{path}: expected a Wasm module header')


def check_path(path):
    # worker.js appends these names directly to the pack URL.
    if not isinstance(path, str) or any(
        part in ('.', '..') or not re.fullmatch(r'[\w.+-]+', part) for part in path.split('/')
    ):
        raise ValueError(f'invalid pack path: {path!r}')


def verify_pack(root, manifest, guest):
    version = manifest.get('version')
    if manifest.get('target') != 'wasm32-wasip1' or not isinstance(version, str) or not version:
        raise ValueError(f'{root}: expected a versioned wasm32-wasip1 pack')
    files = manifest['files']
    if not isinstance(files, list) or not files:
        raise ValueError(f'{root}: missing pack file list')
    paths = set()
    for entry in files:
        path = entry['path']
        check_path(path)
        if path in paths or path == 'manifest.json':
            raise ValueError(f'{root}: duplicate or reserved path {path}')
        paths.add(path)
        file = root / path
        digest = hashlib.sha256()
        with file.open('rb') as stream:
            for chunk in iter(lambda: stream.read(1024 * 1024), b''):
                digest.update(chunk)
        if (type(entry['size']) is not int or file.stat().st_size != entry['size']
                or digest.hexdigest() != entry['sha256']):
            raise ValueError(f'{file}: size or SHA-256 mismatch')

    if guest:
        if manifest.get('guest') != guest or manifest.get('include') != 'include':
            raise ValueError(f'{root}: expected a {guest} runtime pack')
        dirs = manifest['include_dirs']
        if not isinstance(manifest['defines'], list) or not isinstance(dirs, list) or not dirs:
            raise ValueError(f'{root}: invalid compiler options')
        for directory in dirs:
            check_path(directory)
            if not any(p.startswith(f'include/{directory}/') and p.endswith('.h') for p in paths):
                raise ValueError(f'{root}: missing headers for {directory}')
        required = ['licenses/runtime-NOTICES']
        if guest == 'library':
            if 'runtime' in manifest or '-DRL_EMBED_HEADER="core/embed/checked.h"' not in manifest['defines']:
                raise ValueError(f'{root}: expected checked, header-only library runtime')
            required.extend(['include/core/embed/checked.h', 'include/core/embed/module.h',
                             'include/cpus/arm64/embed/call.h', 'include/guests/linux/embed/hooks.h'])
        else:
            if manifest['runtime'] != 'lib/librelift_runtime.a':
                raise ValueError(f'{root}: invalid runtime archive path')
            required.append(manifest['runtime'])
        n64_cart = guest == 'n64' and '-DRL_N64_GB_CART' in manifest['defines']
        if guest == 'gb' or n64_cart:
            if manifest.get('devices') != 'lib/librelift_gb_devices.a':
                raise ValueError(f'{root}: invalid GB devices archive path')
            required.append(manifest['devices'])
        elif 'devices' in manifest:
            raise ValueError(f'{root}: unexpected devices archive for {guest}')
    else:
        for name, path in (('clang', 'bin/clang.wasm'), ('wasm_ld', 'bin/wasm-ld.wasm'),
                           ('sysroot', 'sysroot'), ('resource_dir', 'resource')):
            if manifest.get(name) != path:
                raise ValueError(f'{root}: expected {name} at {path}')
        required = [manifest['clang'], manifest['wasm_ld'], 'sysroot/lib/wasm32-wasip1/crt1-command.o',
                    'resource/lib/wasm32-unknown-wasip1/libclang_rt.builtins.a', 'LICENSE-LLVM.TXT']
        # Older packs at the same version omitted the entire wasi-libc notice tree.
        generator = WEB.parents[1] / 'scripts/toolchain/llvm-wasm/wasi-notices.py'
        required.extend('sysroot/licenses/wasi-libc/' + name
                        for name in runpy.run_path(str(generator))['PACK_NOTICES'])
    for path in required:
        if path not in paths or not (root / path).stat().st_size:
            raise ValueError(f'{root}: missing or empty required file: {path}')
        if path.endswith('.wasm'):
            verify_wasm(root / path)


def stage_pack(root, dest, guest=None):
    copy(root / 'manifest.json', dest / 'manifest.json')
    manifest = json.loads((dest / 'manifest.json').read_bytes())
    if not isinstance(manifest, dict):
        raise ValueError(f'{root}: invalid manifest')
    for entry in manifest['files']:
        path = entry['path']
        check_path(path)
        copy(root / path, dest / path)
    verify_pack(dest, manifest, guest)
    return manifest


def stage_index(site, n64_transfer_pak=False):
    stream, _ = open_regular(WEB / 'index.html')
    with stream:
        template = stream.read()
    marker = b'__COMPILER_SHA256__'
    if template.count(marker) != 1:
        raise ValueError('expected one compiler SHA-256 marker in index.html')
    with (site / 'packs/relift.wasm').open('rb') as compiler:
        digest = hashlib.file_digest(compiler, 'sha256').hexdigest()
    if n64_transfer_pak:
        assignment = b'window.RELIFT_PACKS = {\n'
        if template.count(assignment) != 1:
            raise ValueError('expected one pack configuration in index.html')
        option = f'  n64TransferPak: "./packs/{N64_TRANSFER_PAK}",\n'.encode('ascii')
        template = template.replace(assignment, assignment + option)
    with (site / 'index.html').open('xb') as page:
        page.write(template.replace(marker, digest.encode('ascii')))


def stage_worker(site):
    # A new worker must claim a fresh cache even for package-only updates.
    stream, _ = open_regular(WEB / 'sw.js')
    with stream:
        template = stream.read()
    marker = b'__SHELL_REVISION__'
    if template.count(marker) != 1:
        raise ValueError('expected one shell revision marker in sw.js')
    revision = hashlib.sha256(template)
    files = [site / name for name in (*ASSETS, 'index.html')]
    files.extend(p for p in (site / 'pkg').rglob('*') if p.is_file())
    for path in sorted(files):
        revision.update(path.relative_to(site).as_posix().encode() + b'\0')
        digest = hashlib.sha256()
        with path.open('rb') as source:
            for chunk in iter(lambda: source.read(1024 * 1024), b''):
                digest.update(chunk)
        revision.update(digest.digest())
    with (site / 'sw.js').open('xb') as worker:
        worker.write(template.replace(marker, revision.hexdigest().encode()))


def verify_bridge(site):
    # wasm-bindgen emits one-line named and namespace imports of the same snippet.
    glue = site / 'pkg/relift-launcher.js'
    imports = set(re.findall(
        r'''(?m)^[ \t]*import\s+[^;\n]+?\s+from\s+['"]([^'"\n]*/bridge\.js)['"]''',
        glue.read_text(encoding='utf-8')))
    if not imports:
        raise ValueError(f'{glue}: missing bridge.js import; rebuild --pkg')
    expected = (site / 'bridge.js').read_bytes()
    for path in sorted(imports):
        if not re.fullmatch(r'\./snippets/[\w-]+/web/bridge\.js', path):
            raise ValueError(f'{glue}: unexpected bridge.js import: {path!r}')
        snippet = glue.parent / path
        if not snippet.is_file():
            raise ValueError(f'missing {snippet}; rebuild --pkg')
        if snippet.read_bytes() != expected:
            raise ValueError(f'stale {snippet}; rebuild --pkg with the current bridge.js')


def stage(args):
    site = args.site
    site.mkdir()
    for name in ASSETS:
        copy(SHARED.get(name, WEB / name), site / name)
    for name in ('relift-launcher.js', 'relift-launcher_bg.wasm'):
        copy(args.pkg / name, site / 'pkg' / name)
    for snippet in (args.pkg / 'snippets').rglob('*.js'):
        copy(snippet, site / 'pkg' / snippet.relative_to(args.pkg))
    verify_wasm(site / 'pkg/relift-launcher_bg.wasm')
    verify_bridge(site)
    packs = site / 'packs'
    copy(args.cli, packs / 'relift.wasm')
    verify_wasm(packs / 'relift.wasm')
    subprocess.run(['node', WEB / 'tools/preflight.mjs', packs / 'relift.wasm', '--check'], check=True)
    stage_pack(args.runtime_gb, packs / 'runtime', 'gb')
    stage_pack(args.runtime_nds, packs / 'runtime-nds', 'nds')
    stock_n64 = None
    for guest in OPTIONAL_CONSOLES:
        if source := getattr(args, f'runtime_{guest}', None):
            manifest = stage_pack(source, packs / f'runtime-{guest}', guest)
            if guest == 'n64':
                stock_n64 = manifest
    transfer_pak = getattr(args, 'runtime_n64_transfer_pak', None)
    if transfer_pak is not None:
        if stock_n64 is None or '-DRL_N64_GB_CART' in stock_n64['defines']:
            raise ValueError('the Transfer Pak variant needs a stock N64 runtime pack')
        manifest = stage_pack(transfer_pak, packs / N64_TRANSFER_PAK, 'n64')
        if '-DRL_N64_GB_CART' not in manifest['defines']:
            raise ValueError(f'{transfer_pak}: expected an N64 Transfer Pak runtime pack')
        if not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9._+-]{0,127}', manifest['version']):
            raise ValueError(f'{transfer_pak}: invalid Transfer Pak runtime version')
        if manifest['version'] == stock_n64['version']:
            raise ValueError('N64 Transfer Pak and stock runtime packs need distinct versions')
    stage_pack(args.toolchain, packs / 'toolchain')
    if getattr(args, 'runtime_library', None):
        stage_pack(args.runtime_library, packs / 'runtime-library', 'library')
        reactor = 'sysroot/lib/wasm32-wasip1/crt1-reactor.o'
        if not (packs / 'toolchain' / reactor).stat().st_size:
            raise ValueError(f'empty reactor startup object: {reactor}')
    stage_index(site, transfer_pak is not None)
    stage_worker(site)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('site', type=Path, help='new directory in a trusted parent')
    parser.add_argument('--pkg', type=Path, required=True, help='wasm-bindgen web output')
    parser.add_argument('--cli', type=Path, required=True, help='CLI Wasm file')
    parser.add_argument(f'--{N64_TRANSFER_PAK}', type=Path, help='optional N64 Transfer Pak runtime pack')
    parser.add_argument('--runtime-library', type=Path, help='optional Linux AArch64 embed headers pack')
    for guest in OPTIONAL_CONSOLES:
        parser.add_argument(f'--runtime-{guest}', type=Path, help=f'optional {guest.upper()} runtime pack')
    for pack in ('runtime-gb', 'runtime-nds', 'toolchain'):
        parser.add_argument('--' + pack, type=Path, required=True, help='directory with manifest.json')
    try:
        stage(parser.parse_args())
    except (OSError, ValueError, KeyError, TypeError, subprocess.CalledProcessError) as error:
        parser.error(str(error))


if __name__ == '__main__':
    main()
