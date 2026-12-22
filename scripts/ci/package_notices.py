#!/usr/bin/env python3
"""Generate/check a runtime notice collection without altering source notices.

This manifest is intentionally scoped, not a complete SBOM or legal clearance.
Run --write after reviewing changes to its inputs; --check is read-only.
"""
import argparse
import json
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[2]
MANIFEST = 'relift/licenses/runtime-notices.json'
FORMAT = b'Relift runtime source-component notices\nRuntime notice format: 1\n'
END = b'---- End of relift runtime notices ----\n'


def inside(root, relative):
    path = Path(relative)
    if path.is_absolute() or '..' in path.parts:
        raise ValueError(f'not a repository-relative path: {relative}')
    full = (root / path).resolve()
    if not full.is_relative_to(root.resolve()):
        raise ValueError(f'path leaves repository: {relative}')
    return full


def field(value):
    if not isinstance(value, str) or not value or re.search(r'[\x00-\x1f\x7f]', value):
        raise ValueError(f'invalid notice metadata: {value!r}')
    return value


def render(root):
    manifest = json.loads((root / MANIFEST).read_text())
    if manifest['version'] != 1 or not manifest['components']:
        raise ValueError('unsupported or empty runtime notice manifest')
    out = bytearray(FORMAT + b'\n')
    out.extend(manifest['description'].encode() + b'\n\n')
    out.extend(b'This collection may name components not selected in a particular build.\n'
               b'Recompilation does not grant rights to guest code or data.\n'
               b'Upstream notices below are reproduced verbatim, including provenance.\n')
    seen = set()
    for component in manifest['components']:
        name = field(component['name'])
        out.extend(f'\n===== {name} =====\n'.encode())
        if 'group' in component:
            out.extend(f'Group: {field(component["group"])}\n'.encode())
        license_label = component.get('license')
        if not isinstance(license_label, str) or not license_label.strip():
            raise ValueError(f'{name}: missing or empty license')
        out.extend(f'License: {field(license_label)}\n'.encode())
        for label, url in component.get('links', []):
            label, url = field(label), field(url)
            if ' | ' in label or not re.fullmatch(r'https://[^/\s\\][^\s\\]*', url):
                raise ValueError(f'invalid HTTPS notice source link: {url!r}')
            out.extend(f'Link: {label} | {url}\n'.encode())
        paths = [component['notice'], *component.get('also', [])]
        for path in paths:
            out.extend(f'Source in relift: {field(path)}\n'.encode())
        out.extend(b'\n')
        for path in paths:
            if path in seen:
                raise ValueError(f'duplicate notice: {path}')
            seen.add(path)
            data = inside(root, path).read_bytes()
            if not data.strip():
                raise ValueError(f'empty notice: {path}')
            data.decode('utf-8')
            if b'\0' in data or END.rstrip() in data or re.search(rb'^===== .+ =====\r?$', data, flags=re.MULTILINE):
                raise ValueError(f'invalid notice bytes or reserved aggregate section header: {path}')
            if path != paths[0]:
                out.extend(b'\n')
            out.extend(data)
            if not data.endswith(b'\n'):
                out.extend(b'\n')
    return inside(root, manifest['output']), bytes(out + b'\n' + END)


def check(root):
    path, expected = render(root)
    if not path.is_file() or path.read_bytes() != expected:
        raise ValueError('runtime-NOTICES is missing or stale; review inputs, then run --write')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument('--check', action='store_true')
    mode.add_argument('--write', action='store_true')
    args = parser.parse_args()
    try:
        if args.write:
            path, expected = render(ROOT)
            path.write_bytes(expected)
        else:
            check(ROOT)
    except (OSError, ValueError, KeyError, TypeError) as error:
        print(f'notice check: {error}', file=sys.stderr)
        return 1
    print('runtime notice collection matches its manifest and source texts')
    return 0


if __name__ == '__main__':
    sys.exit(main())
