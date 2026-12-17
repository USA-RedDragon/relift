#!/usr/bin/env python3
"""Generate/check a runtime notice collection without altering source notices.

This manifest is intentionally scoped, not a complete SBOM or legal clearance.
Run --write after reviewing changes to its inputs; --check is read-only.
"""
import argparse
import json
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[2]
MANIFEST = 'relift/licenses/runtime-notices.json'


def inside(root, relative):
    path = Path(relative)
    if path.is_absolute() or '..' in path.parts:
        raise ValueError(f'not a repository-relative path: {relative}')
    full = (root / path).resolve()
    if not full.is_relative_to(root.resolve()):
        raise ValueError(f'path leaves repository: {relative}')
    return full


def render(root):
    manifest = json.loads((root / MANIFEST).read_text())
    if manifest['version'] != 1 or not manifest['components']:
        raise ValueError('unsupported or empty runtime notice manifest')
    out = bytearray(b'Relift runtime source-component notices\n\n')
    out.extend(manifest['description'].encode() + b'\n\n')
    out.extend(b'This collection may name components not selected in a particular build.\n'
               b'Recompilation does not grant rights to guest code or data.\n'
               b'Upstream notices below are reproduced verbatim, including provenance.\n')
    seen = set()
    for component in manifest['components']:
        path = component['notice']
        if path in seen:
            raise ValueError(f'duplicate notice: {path}')
        seen.add(path)
        data = inside(root, path).read_bytes()
        if not data.strip():
            raise ValueError(f'empty notice: {path}')
        out.extend(f'\n===== {component["name"]} =====\nSource in relift: {path}\n\n'.encode())
        out.extend(data)
        if not data.endswith(b'\n'):
            out.extend(b'\n')
    return inside(root, manifest['output']), bytes(out)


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
