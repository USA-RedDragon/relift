"""Fetch pinned AppImage stubs and check the matching public source offer."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tarfile
import tempfile

ROOT = Path(__file__).resolve().parents[2]
NOTICES = ROOT / 'relift/licenses/appimage-runtime'
PINS = ROOT / 'scripts/toolchain/appimage-runtime/SHA256SUMS'
MANIFEST = json.loads((NOTICES / 'manifest.json').read_bytes())
TAG = MANIFEST['release_tag']
RELEASES = 'https://github.com/USA-RedDragon/relift/releases/download'
PUBLIC = f'{RELEASES}/{TAG}'
LEGACY_TAG = MANIFEST['upstream_revision']
UPSTREAM = next(item for item in MANIFEST['archives'] if item['component'] == 'type2-runtime')
SOURCE = UPSTREAM['file']
KIT = 'appimage-runtime-20251108-relink.tar.gz'
NOTICE = 'appimage-runtime-NOTICES.txt'
ARCHES = ('x86_64', 'aarch64')
RUNTIMES = {f'runtime-{arch}' for arch in ARCHES}
PAYLOADS = RUNTIMES | {SOURCE, KIT, NOTICE}


def digest(path):
    with path.open('rb') as file:
        return hashlib.file_digest(file, 'sha256').hexdigest()


def rendered_notice():
    result = bytearray((NOTICES / 'OFFER.txt').read_bytes())
    for item in MANIFEST['licenses']:
        path = NOTICES / item['file']
        data = path.read_bytes()
        if hashlib.sha256(data).hexdigest() != item['sha256']:
            raise ValueError(f'license differs from upstream: {path.name}')
        result.extend(f'\n===== {item["component"]} {item["version"]}: {path.name} =====\n\n'.encode())
        result.extend(data)
        if not data.endswith(b'\n'):
            result.extend(b'\n')
    return bytes(result)


def read_sums(path, names):
    sums = {}
    for line in path.read_text(encoding='ascii').splitlines():
        match = re.fullmatch(r'([0-9a-f]{64})  ([A-Za-z0-9._-]+)', line)
        if not match or match[2] in sums:
            raise ValueError(f'{path}: malformed or duplicated checksum: {line!r}')
        sums[match[2]] = match[1]
    if sums.keys() != names:
        raise ValueError(f'{path}: expected exactly {", ".join(sorted(names))}')
    return sums


def download(url, path):
    subprocess.run(['curl', '--disable', '--fail', '--silent', '--show-error', '--location',
                    '--proto', '=https', '--proto-redir', '=https',
                    '--retry', '2', '--retry-max-time', '90', '--connect-timeout', '15',
                    '--max-time', '90', '--output', str(path), url], check=True)


def fetch_runtime(dest, name, expected, mirror, fetch=download):
    if dest.is_file() and digest(dest) == expected:
        return
    dest.parent.mkdir(parents=True, exist_ok=True)
    urls = [f'{PUBLIC}/{name}']
    if mirror:
        if not re.fullmatch(r'https://[^\s/]+(?:/[^\s]*)?', mirror):
            raise ValueError('MIRROR_BASE must be an HTTPS URL')
        urls.append(f'{mirror.rstrip("/")}/{TAG}/{name}')
    urls.append(f'{RELEASES}/{LEGACY_TAG}/{name}')
    if mirror:
        urls.append(f'{mirror.rstrip("/")}/{LEGACY_TAG}/{name}')
    with tempfile.NamedTemporaryFile(dir=dest.parent, prefix='.appimage-part-', delete=False) as file:
        part = Path(file.name)
    try:
        for url in urls:
            try:
                fetch(url, part)
                if digest(part) == expected:
                    part.chmod(0o755)
                    part.replace(dest)
                    return
                print(f'{url}: does not match the pinned SHA-256', file=sys.stderr)
            except subprocess.CalledProcessError:
                pass
    finally:
        part.unlink(missing_ok=True)
    raise ValueError(f'cannot fetch {name} with pinned SHA-256 {expected} from {", ".join(urls)}')


def verify_asset_sums(out, pins):
    sums = read_sums(out / 'SHA256SUMS', PAYLOADS)
    for name, expected in pins.items():
        if sums[name] != expected:
            raise ValueError(f'checksum pin mismatch: {name}')
    return sums


def verify_relink_kit(path):
    with tarfile.open(path, 'r:gz') as archive:
        members = {}
        for entry in archive.getmembers():
            name = entry.name.removeprefix('./')
            if name in members or '..' in Path(name).parts or name.startswith('/'):
                raise ValueError(f'{path.name}: invalid or duplicate member: {entry.name}')
            members[name] = entry

        def checked(name):
            entry = members.get(name)
            if entry is None or not entry.isfile() or entry.size == 0:
                raise ValueError(f'{path.name}: missing link input: {name}')
            return archive.extractfile(entry)

        fuse_objects = ('fuse', 'fuse_loop', 'fuse_loop_mt', 'fuse_lowlevel', 'fuse_opt',
                        'fuse_signals', 'buffer', 'cuse_lowlevel', 'helper', 'subdir',
                        'mount_util', 'fuse_log', 'compat', 'mount', 'iconv')
        for arch, machine in (('x86_64', 62), ('aarch64', 183)):
            prefix = f'objects/{arch}'
            for obj in [f'libfuse-objects/{name}.o' for name in fuse_objects] + ['runtime.o']:
                name = f'{prefix}/{obj}'
                with checked(name) as file:
                    header = file.read(20)
                if (header[:6] != b'\x7fELF\x02\x01' or header[16:18] != b'\x01\x00'
                        or int.from_bytes(header[18:20], 'little') != machine):
                    raise ValueError(f'{path.name}: invalid link object: {name}')
            libs = ['lib/libfuse3.a', 'lib/libsquashfuse.a', 'lib/libmimalloc.a',
                    'lib/libz.a', 'lib/libzstd.a', 'musl/libc.a']
            if arch == 'aarch64':
                libs.append('lib/libzig-compiler-rt.a')
            for lib in libs:
                with checked(f'{prefix}/{lib}') as file:
                    if file.read(8) != b'!<arch>\n':
                        raise ValueError(f'{path.name}: invalid archive: {prefix}/{lib}')
            for part in ('musl/rcrt1.o', 'musl/crti.o', 'musl/crtn.o', 'data_sections.ld'):
                checked(f'{prefix}/{part}').close()
        for name in ('RELINK.md', 'recipe/link.sh', 'recipe/relink.sh', 'recipe/apks.lock',
                     'recipe/build-in-container.sh', 'source/libfuse-AppImage-mount.c',
                     'source/zig/LICENSE', 'source/zig/compiler_rt.zig'):
            checked(name).close()
        apk_lock = (PINS.parent / 'apks.lock').read_bytes()
        with checked('recipe/apks.lock') as file:
            if file.read() != apk_lock:
                raise ValueError(f'{path.name}: APK lock differs from the build recipe')
        for row in apk_lock.decode('ascii').splitlines():
            if not row or row.startswith('#'):
                continue
            role, arch, name, expected, _ = row.split()
            if role == 'target' and name.startswith('mimalloc2-dev-'):
                with checked(f'apks/{arch}/{name}') as file:
                    if hashlib.file_digest(file, 'sha256').hexdigest() != expected:
                        raise ValueError(f'{path.name}: APK checksum mismatch: {arch}/{name}')
        with checked('source/zig/LICENSE') as file:
            if file.read() != (NOTICES / 'zig-LICENSE').read_bytes():
                raise ValueError(f'{path.name}: Zig compiler runtime license mismatch')
        for item in MANIFEST['archives'] + MANIFEST['alpine_sources']:
            with checked(f"source/{item['file']}") as file:
                if hashlib.file_digest(file, 'sha256').hexdigest() != item['sha256']:
                    raise ValueError(f"{path.name}: source checksum mismatch: {item['file']}")
        with checked(NOTICE) as file:
            if file.read() != (NOTICES / NOTICE).read_bytes():
                raise ValueError(f'{path.name}: {NOTICE} differs from the shipped notice')


def verify_assets(out, pins):
    sums = verify_asset_sums(out, pins)
    for name, expected in sums.items():
        if digest(out / name) != expected:
            raise ValueError(f'checksum mismatch: {name}')
    if sums[SOURCE] != UPSTREAM['sha256']:
        raise ValueError(f'upstream source pin mismatch: {SOURCE}')
    if (out / NOTICE).read_bytes() != (NOTICES / NOTICE).read_bytes():
        raise ValueError(f'{NOTICE} differs from the notice embedded in AppImages')
    verify_relink_kit(out / KIT)


def check_offer(pins, staged):
    # No token and no mirror: recipients need the public offer, not just Actions access.
    with tempfile.TemporaryDirectory(dir=os.environ.get('RUNNER_TEMP', Path.cwd())) as temp:
        out = Path(temp)
        download(f'{PUBLIC}/SHA256SUMS', out / 'SHA256SUMS')
        if staged:
            for name in ('manifest.json', 'manifest.json.sig', 'SHA256SUMS'):
                if name != 'SHA256SUMS':
                    download(f'{PUBLIC}/{name}', out / name)
                if (staged / name).read_bytes() != (out / name).read_bytes():
                    raise ValueError(f'public {name} differs from the verified release stage')
        for name in sorted(verify_asset_sums(out, pins)):
            download(f'{PUBLIC}/{name}', out / name)
        verify_assets(out, pins)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument('--write-notice', action='store_true')
    mode.add_argument('--check-offer', nargs='?', type=Path, const=True, metavar='STAGED_DIR')
    mode.add_argument('--check-stage', type=Path, metavar='DIR')
    mode.add_argument('--fetch-runtime', nargs=2, metavar=('ARCH', 'DEST'))
    mode.add_argument('--runtime-digest', choices=ARCHES, metavar='ARCH')
    mode.add_argument('--release-tag', action='store_true')
    mode.add_argument('--upstream-revision', action='store_true')
    args = parser.parse_args()
    try:
        if args.write_notice:
            (NOTICES / NOTICE).write_bytes(rendered_notice())
            return 0
        if args.release_tag or args.upstream_revision:
            print(TAG if args.release_tag else LEGACY_TAG)
            return 0
        pins = read_sums(PINS, RUNTIMES)
        if args.runtime_digest:
            print(pins[f'runtime-{args.runtime_digest}'])
        elif args.fetch_runtime:
            arch, dest = args.fetch_runtime
            name = f'runtime-{arch}'
            if name not in pins:
                raise ValueError(f'no pinned runtime for {arch}')
            fetch_runtime(Path(dest), name, pins[name], os.environ.get('MIRROR_BASE', ''))
        elif args.check_stage:
            verify_assets(args.check_stage, pins)
        elif args.check_offer:
            check_offer(pins, None if args.check_offer is True else args.check_offer)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print(f'AppImage runtime assets: {error}', file=sys.stderr)
        if args.check_offer:
            print(f'Publish the verified AppImage source offer first: {PUBLIC}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
