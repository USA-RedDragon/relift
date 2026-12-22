"""Check the launcher-only release plan and seal native packages offline."""
import argparse
from collections import Counter
import hashlib
import os
from pathlib import Path
import plistlib
import re
import stat
import struct
import sys
from xml.parsers.expat import ExpatError
import zipfile
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts/ci'))
from release_manifest import entry, metadata, verify_signature
from release_readback import public_base

WINDOWS_MACHINES = {
    'relift-launcher-windows-x64.exe': 0x8664,
    'relift-launcher-windows-arm64.exe': 0xaa64,
}
MACOS_CPUS = {
    'relift-launcher-macos-arm64.app.zip': 0x0100000c,
    'relift-launcher-macos-x64.app.zip': 0x01000007,
}
ARTIFACTS = (
    'relift-launcher-linux-x64.AppImage',
    'relift-launcher-linux-arm64.AppImage',
    *WINDOWS_MACHINES,
    'relift-launcher-android-arm64.apk',
    *MACOS_CPUS,
)
NOTICE_SIDECARS = tuple(name + '.NOTICES.txt' for name in ARTIFACTS if name.endswith('.AppImage'))
RELEASE_FILES = ARTIFACTS + NOTICE_SIDECARS


def version_code(value):
    major, minor, patch = map(int, value.split('.'))
    if not (0 <= major < 2100 and 0 <= minor < 1000 and 0 <= patch < 1000):
        raise ValueError('Version exceeds the Android update range')
    return 1 + major * 1_000_000 + minor * 1000 + patch


def validate(tag):
    if not re.fullmatch(r'launcher-v(?:0|[1-9][0-9]*)(?:\.(?:0|[1-9][0-9]*)){2}', tag):
        raise ValueError(f'Expected a stable launcher-vX.Y.Z tag, got {tag!r}')
    version = tag.removeprefix('launcher-v')
    version_code(version)
    return version


def check_windows(path, f):
    """Check PE32+ launcher headers, then rewind for the whole-file digest."""
    dos = f.read(64)
    offset = int.from_bytes(dos[60:64], 'little')
    if len(dos) != 64 or not dos.startswith(b'MZ') or offset < 64:
        raise ValueError(f'{path}: invalid DOS header')
    f.seek(offset)
    header = f.read(24)
    if len(header) != 24 or not header.startswith(b'PE\0\0'):
        raise ValueError(f'{path}: invalid PE header')
    machine = int.from_bytes(header[4:6], 'little')
    expected = WINDOWS_MACHINES[path.name]
    if machine != expected:
        raise ValueError(f'{path}: expected PE machine {expected:#06x}, got {machine:#06x}')
    size = int.from_bytes(header[20:22], 'little')
    flags = int.from_bytes(header[22:24], 'little')
    if flags & 0x2002 != 2:  # IMAGE_FILE_EXECUTABLE_IMAGE, not IMAGE_FILE_DLL
        raise ValueError(f'{path}: not a Windows executable')
    optional = f.read(size)
    # PE32+ has 112 fixed bytes before its variable data directory table.
    if size < 112 or len(optional) != size or not optional.startswith(b'\x0b\x02'):
        raise ValueError(f'{path}: invalid PE32+ optional header')
    f.seek(0)


def check_macos_plist(path, data, current):
    expected = dict(CFBundleIdentifier='dev.relift.Launcher', CFBundleName='relift',
                    CFBundleExecutable='relift-launcher', CFBundlePackageType='APPL',
                    CFBundleVersion=current, CFBundleShortVersionString=current)
    try:
        fields = plistlib.loads(data)
    except (plistlib.InvalidFileException, ExpatError, ValueError) as exc:
        raise ValueError(f'{path}: invalid Info.plist') from exc
    if fields != expected:
        raise ValueError(f'{path}: Info.plist does not match launcher {current}')


def check_macos(path, f, version):
    """Each macOS archive ships one thin Mach-O, not a universal binary."""
    contents = 'relift.app/Contents/'
    member = contents + 'MacOS/relift-launcher'
    plist = contents + 'Info.plist'
    prefix = contents + 'Resources/licenses/'
    licenses = Path(__file__).with_name('licenses')
    notices = {prefix + p.relative_to(licenses).as_posix(): p
               for p in licenses.rglob('*') if p.is_file()}
    if prefix + 'manifest.json' not in notices or prefix + 'FONT-NOTICES' not in notices:
        raise ValueError(f'{path}: incomplete source notices in {licenses}')
    try:
        with zipfile.ZipFile(f) as archive:
            names = Counter(archive.namelist())
            for name in (member, plist, *notices):
                if names[name] != 1:
                    raise ValueError(f'{path}: expected exactly one {name}')
                info = archive.getinfo(name)
                mode = info.external_attr >> 16
                required = stat.S_IRUSR | (stat.S_IXUSR if name == member else 0)
                if info.create_system != 3 or not stat.S_ISREG(mode) or mode & required != required:
                    raise ValueError(f'{path}: invalid Unix mode for {name}: {mode:#o}')
            check_macos_plist(path, archive.read(plist), version)
            # Signing can add other resources, but the notice tree must be exact.
            for info in archive.infolist():
                if info.filename.startswith(prefix) and not info.is_dir() and info.filename not in notices:
                    raise ValueError(f'{path}: unexpected notice {info.filename}')
            for name, source in notices.items():
                if (archive.getinfo(name).file_size != source.stat().st_size or
                        archive.read(name) != source.read_bytes()):
                    raise ValueError(f'{path}: {name} differs from {source}')
            with archive.open(member) as image:
                header = image.read(32)  # mach_header_64
            # Header reads alone don't verify the CRC of a real launcher.
            corrupt = archive.testzip()
            if corrupt is not None:
                raise ValueError(f'{path}: invalid macOS ZIP member {corrupt}')
    except (zipfile.BadZipFile, zlib.error, EOFError) as exc:
        raise ValueError(f'{path}: invalid macOS ZIP') from exc
    if len(header) != 32:
        raise ValueError(f'{path}: truncated Mach-O header')
    magic, cpu, _, kind = struct.unpack_from('<4I', header)
    if magic != 0xfeedfacf or kind != 2:  # MH_MAGIC_64, MH_EXECUTE
        raise ValueError(f'{path}: not a thin 64-bit Mach-O executable')
    expected = MACOS_CPUS[path.name]
    if cpu != expected:
        raise ValueError(f'{path}: expected Mach-O CPU {expected:#010x}, got {cpu:#010x}')
    f.seek(0)


def seal(root, version, names=RELEASE_FILES):
    files = sorted(root.iterdir())
    if [p.name for p in files] != sorted(names):
        raise ValueError(f'Expected only {names}; found {[p.name for p in files]}')
    lines = []
    for path in files:
        if path.is_symlink() or not path.is_file() or not path.stat().st_size:
            raise ValueError(f'Not a regular, nonempty file: {path}')
        with path.open('rb') as f:
            if path.name in WINDOWS_MACHINES:
                check_windows(path, f)
            elif path.name in MACOS_CPUS:
                check_macos(path, f, version)
            digest = hashlib.file_digest(f, 'sha256').hexdigest()
        if path.name in NOTICE_SIDECARS:
            notice = (Path(__file__).resolve().parents[1] /
                      'relift/licenses/appimage-runtime/appimage-runtime-NOTICES.txt')
            if digest != hashlib.sha256(notice.read_bytes()).hexdigest():
                raise ValueError(f'{path}: AppImage notice differs from {notice}')
        lines.append(f'{digest}  {path.name}\n')
    with (root / 'SHA256SUMS').open('x', newline='\n') as f:
        f.writelines(lines)
    print(''.join(lines), end='')


def manifest_bytes(tag, root, github_base, mirror_base, *, signed):
    version = validate(tag)
    metadata_names = ('manifest.json', 'manifest.json.sig', 'SHA256SUMS') if signed else ('SHA256SUMS',)
    names = sorted(RELEASE_FILES + metadata_names)
    files = sorted(root.iterdir())
    if (root.is_symlink() or [p.name for p in files] != names
            or any(p.is_symlink() or not p.is_file() for p in files)):
        raise ValueError(f'Expected only {names} in {root}')
    github_base, mirror_base = public_base(github_base), public_base(mirror_base)
    assets = []
    for name in sorted(RELEASE_FILES):
        asset = entry(root / name)
        asset['urls'] = [f'{base}/{tag}/{name}' for base in (github_base, mirror_base)]
        assets.append(asset)
    result = metadata({'schema': 1, 'component': 'launcher', 'tag': tag, 'version': version, 'assets': assets})
    if (root / 'SHA256SUMS').read_bytes() != result['SHA256SUMS']:
        raise ValueError('SHA256SUMS does not match the sealed launcher packages')
    return result['manifest.json']


def write_manifest(tag, root, github_base, mirror_base):
    data = manifest_bytes(tag, root, github_base, mirror_base, signed=False)
    with (root / 'manifest.json').open('xb') as file:
        file.write(data)


def verify_manifest(tag, root, github_base, mirror_base, public_key_hex):
    expected = manifest_bytes(tag, root, github_base, mirror_base, signed=True)
    manifest = root / 'manifest.json'
    if manifest.read_bytes() != expected:
        raise ValueError('manifest.json does not match the sealed launcher packages and tag')
    verify_signature(manifest, root / 'manifest.json.sig', public_key_hex)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('tag')
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument('--seal', type=Path, help='require the full native package set')
    modes.add_argument('--manifest', type=Path, help='write the native package manifest')
    modes.add_argument('--verify-manifest', type=Path, help='verify the native package manifest and signature')
    parser.add_argument('--local', choices=ARTIFACTS, help='dry run one host only')
    args = parser.parse_args()
    try:
        if args.manifest or args.verify_manifest:
            github_base = f'https://github.com/{os.environ["GITHUB_REPOSITORY"]}/releases/download'
            mirror_base = os.environ['MIRROR_BASE']
            if args.manifest:
                write_manifest(args.tag, args.manifest, github_base, mirror_base)
            else:
                verify_manifest(args.tag, args.verify_manifest, github_base, mirror_base,
                                os.environ['MANIFEST_PUBLIC_KEY_HEX'])
            return
    except (OSError, ValueError, KeyError) as error:
        parser.exit(1, f'launcher release: {error}\n')
    version = validate(args.tag)
    print(f'relift launcher {version} ({args.tag})')
    print('Offline only: no tag, upload, release or publish.')
    print('Draft assets: ' + ', '.join(RELEASE_FILES) + ', SHA256SUMS')
    if args.seal:
        local = (args.local,) if args.local else RELEASE_FILES
        if args.local and args.local.endswith('.AppImage'):
            local += (args.local + '.NOTICES.txt',)
        seal(args.seal, version, local)


if __name__ == '__main__':
    main()
