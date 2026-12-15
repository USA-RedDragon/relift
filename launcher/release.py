"""Check the launcher-only release plan and seal native packages offline."""
import argparse
import hashlib
from pathlib import Path
import re
import tomllib

ARTIFACTS = (
    'relift-launcher-linux-x64.AppImage',
    'relift-launcher-linux-arm64.AppImage',
    'relift-launcher-windows-x64.exe',
    'relift-launcher-windows-arm64.exe',
    'relift-launcher-android-arm64.apk',
    'relift-launcher-macos-arm64.app.zip',
    'relift-launcher-macos-x64.app.zip',
)


def version():
    with Path(__file__).with_name('Cargo.toml').open('rb') as f:
        return tomllib.load(f)['package']['version']


def version_code(value):
    major, minor, patch = map(int, value.split('.'))
    if not (0 <= major < 2100 and 0 <= minor < 1000 and 0 <= patch < 1000):
        raise ValueError('Version exceeds the Android update range')
    return 1 + major * 1_000_000 + minor * 1000 + patch


def validate(tag):
    expected = 'launcher-v' + version()
    if tag != expected or not re.fullmatch(r'launcher-v(?:0|[1-9][0-9]*)(?:\.(?:0|[1-9][0-9]*)){2}', tag):
        raise ValueError(f'Expected the stable launcher tag {expected!r}, got {tag!r}')
    version_code(version())
    return version()


def seal(root, names=ARTIFACTS):
    files = sorted(root.iterdir())
    if [p.name for p in files] != sorted(names):
        raise ValueError(f'Expected only {names}; found {[p.name for p in files]}')
    lines = []
    for path in files:
        if path.is_symlink() or not path.is_file() or not path.stat().st_size:
            raise ValueError(f'Not a regular, nonempty file: {path}')
        with path.open('rb') as f:
            digest = hashlib.file_digest(f, 'sha256').hexdigest()
        lines.append(f'{digest}  {path.name}\n')
    with (root / 'SHA256SUMS').open('x', newline='\n') as f:
        f.writelines(lines)
    print(''.join(lines), end='')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('tag')
    parser.add_argument('--seal', type=Path, help='require the full native package set')
    parser.add_argument('--local', choices=ARTIFACTS, help='dry run one host only')
    args = parser.parse_args()
    print(f'relift launcher {validate(args.tag)} ({args.tag})')
    print('Offline only: no tag, upload, release or publish.')
    print('Draft assets: ' + ', '.join(ARTIFACTS) + ', SHA256SUMS')
    if args.seal:
        seal(args.seal, (args.local,) if args.local else ARTIFACTS)


if __name__ == '__main__':
    main()
