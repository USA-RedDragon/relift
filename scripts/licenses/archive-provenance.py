#!/usr/bin/env python3
"""Map an archive to exact sources using its pinned Ninja link edge and compile DB."""
import argparse
from collections import defaultdict
from hashlib import file_digest
import json
from pathlib import Path
import tarfile

from link_notices import compilation_records, notice_for, run


def digest(path):
    with path.open('rb') as file:
        return file_digest(file, 'sha256').hexdigest()


def ordered_inputs(build, target):
    query = run('ninja', '-C', build, '-t', 'query', target)
    _, input_marker, inputs = query.partition('  input: ')
    inputs, output_marker, _ = inputs.partition('  outputs:')
    if not input_marker or not output_marker:
        raise ValueError(f'{target}: missing archive edge in the Ninja graph')
    raw = []
    for line in inputs.splitlines()[1:]:
        path = line.strip()
        if not line.startswith('    ') or path.startswith('|'):
            continue
        p = Path(path)
        if p.suffix not in ('.o', '.obj'):
            raise ValueError(f'{target}: non-object input in direct archive edge: {p}')
        raw.append(p)
    if not raw:
        raise ValueError(f'{target}: no direct archive objects')
    return raw


def verify_pinned_sources(root, paths, source_archive, expected):
    if digest(source_archive) != expected:
        raise ValueError(f'{source_archive}: source archive SHA-256 differs from the build pin')
    missing = set(paths)
    with tarfile.open(source_archive, 'r|*') as tar:
        seen = set()
        for item in tar:
            name = item.name.partition('/')[2]
            if name not in paths:
                continue
            if not item.isfile() or name in seen:
                raise ValueError(f'{source_archive}: missing/ambiguous regular source member {name}')
            seen.add(name)
            with tar.extractfile(item) as source:
                expected_file = file_digest(source, 'sha256').hexdigest()
            if digest(root / name) != expected_file:
                raise ValueError(f'{name}: compiled source differs from the verified archive')
            missing.remove(name)
    if missing:
        raise ValueError(f'{source_archive}: missing {len(missing)} compiled source files: {sorted(missing)[:5]}')


def prove(build, target, archive, source_root, profile, source_archive, source_sha256):
    source_root = source_root.resolve()
    inputs = ordered_inputs(build, target)
    planned = [p.name for p in inputs]
    archived = run('llvm-ar', 't', archive).splitlines()
    if planned != archived:
        first = next((i for i, pair in enumerate(zip(planned, archived)) if pair[0] != pair[1]),
                     min(len(planned), len(archived)))
        raise ValueError(f'{archive}: archive order differs from the build ({len(planned)} planned, '
                         f'{len(archived)} archived; first difference at member {first+1})')
    records = defaultdict(set)
    for output, source in compilation_records(build / 'compile_commands.json'):
        records[output].add(source)
    members = []
    for path in inputs:
        options = records.get((build / path).resolve(), set())
        if len(options) != 1:
            raise ValueError(f'{archive}: no unique compile record for {path}')
        source, = options
        if not source.is_relative_to(source_root) or not source.is_file():
            raise ValueError(f'{source}: outside the source tree or missing')
        relative = source.relative_to(source_root).as_posix()
        members.append({'name': path.name, 'source': relative, 'notice': notice_for(profile, relative)})
    if source_archive:
        verify_pinned_sources(source_root, {item['source'] for item in members}, source_archive, source_sha256)
    return {'schema': 1, 'profile': profile, 'archive_sha256': digest(archive),
            'source_archive_sha256': source_sha256, 'members': members}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--archive', type=Path, required=True)
    parser.add_argument('--build', type=Path, required=True)
    parser.add_argument('--target', required=True, help='actual Ninja static archive edge')
    parser.add_argument('--source-root', type=Path, required=True)
    parser.add_argument('--profile', choices=('wasi-libc', 'compiler-rt'), required=True)
    parser.add_argument('--source-archive', type=Path, required=True)
    parser.add_argument('--source-sha256', required=True)
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    try:
        data = prove(args.build, args.target, args.archive, args.source_root, args.profile,
                     args.source_archive, args.source_sha256)
        args.out.write_text(json.dumps(data, indent=2) + '\n')
        print(f"{args.archive}: attributed {len(data['members'])} archive entries from the build graph")
    except (OSError, ValueError, KeyError, tarfile.TarError) as error:
        parser.exit(1, f'archive provenance: {error}\n')


if __name__ == '__main__':
    main()
