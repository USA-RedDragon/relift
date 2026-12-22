#!/usr/bin/env python3
"""Fetch only SHA-256-locked inputs and stage the minimal offline APK sysroots."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tarfile

RECIPE = Path(__file__).resolve().parent
MANIFEST = RECIPE.parents[2] / 'relift/licenses/appimage-runtime/manifest.json'


def verify(path, expected):
    with path.open('rb') as stream:
        actual = hashlib.file_digest(stream, 'sha256').hexdigest()
    if actual != expected:
        raise ValueError(f'{path}: SHA-256 {actual}, expected {expected}')


def fetch(path, checksum, url, seed=None):
    path.parent.mkdir(parents=True, exist_ok=True)
    if not path.exists():
        initial = path.with_suffix(path.suffix + '.part')
        try:
            if seed and seed.is_file():
                verify(seed, checksum)
                # A path on the same filesystem can cheaply share the input.
                try:
                    os.link(seed, initial)
                except OSError:
                    initial.write_bytes(seed.read_bytes())
            else:
                subprocess.run(['curl', '--disable', '--fail', '--location', '--silent', '--show-error',
                                '--proto', '=https', '--proto-redir', '=https', '--retry', '2',
                                '--connect-timeout', '15', '--max-time', '160',
                                '--output', initial, url], check=True)
            verify(initial, checksum)
            initial.replace(path)
        finally:
            initial.unlink(missing_ok=True)
    else:
        verify(path, checksum)
    return path


def extract_apk(archive, dest, prefixes):
    dest.mkdir(parents=True, exist_ok=True)
    # An APK v2 has multiple concatenated gzip streams, each with its own tar EOF.
    with tarfile.open(archive, 'r:gz', ignore_zeros=True) as apk:
        for member in apk:
            name = member.name.removeprefix('./')
            if any(name == prefix or name.startswith(prefix + '/') for prefix in prefixes):
                apk.extract(member, path=dest, filter='data')


def main():
    inputs = Path(sys.argv[1])
    zig_version, zig_sha = sys.argv[2:]
    seed = Path(os.environ.get('APPIMAGE_INPUT_SEED', '/dev/null'))
    manifest = json.loads(MANIFEST.read_bytes())
    for source in manifest['archives'] + manifest['alpine_sources']:
        name = source['file']
        fetch(inputs / 'source' / name, source['sha256'], source['url'], seed / 'source' / name)
    for line in (RECIPE / 'apks.lock').read_text().splitlines():
        if not line or line.startswith('#'):
            continue
        role, arch, name, sha, url = line.split()
        item = fetch(inputs / 'apks' / arch / name, sha, url, seed / 'apks' / arch / name)
        if role == 'host':
            extract_apk(item, inputs / 'apk' / 'host', ('usr/bin', 'usr/lib'))
        elif role == 'target':
            extract_apk(item, inputs / 'apk' / arch, ('usr/include', 'usr/lib/libmimalloc-secure.a'))
        else:
            raise ValueError(f'unknown APK role {role}')
    zig = f'zig-x86_64-linux-{zig_version}'
    archive = fetch(inputs / f'{zig}.tar.xz', zig_sha,
                    f'https://ziglang.org/download/{zig_version}/{zig}.tar.xz', seed / f'{zig}.tar.xz')
    with tarfile.open(archive, 'r:xz') as stream:
        stream.extractall(inputs, filter='data')


if __name__ == '__main__':
    main()
