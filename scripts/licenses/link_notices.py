#!/usr/bin/env python3
"""Fail-closed attribution audit for link maps, archives and redistributed native files."""
import argparse
from collections import defaultdict
from hashlib import file_digest
import json
from pathlib import Path, PurePosixPath
import re
import shlex
import subprocess
import tempfile
import zipfile

ARCHIVE_MEMBER = re.compile(r'([^\s()]+\.(?:a|rlib))\(([^()]+)\)')
DIRECT_OBJECT = re.compile(r'(?:^|\s)([^\s():]+\.(?:o|obj)):\(')
DYNAMIC = re.compile(r'(?:\.so(?:\.[0-9.]+)?|\.dylib|\.dll)$', re.I)
MAGIC = {b'\x7fELF', b'\xcf\xfa\xed\xfe', b'\xfe\xed\xfa\xcf', b'\xca\xfe\xba\xbe',
         b'\xbe\xba\xfe\xca', b'\xce\xfa\xed\xfe', b'\xfe\xed\xfa\xce', b'\x00asm'}


def run(*args):
    p = subprocess.run(args, capture_output=True, text=True)
    if p.returncode:
        raise ValueError(f'{args[0]} on {args[-1]}: {p.stderr.strip()}')
    return p.stdout


def needed(path):
    text = run('llvm-readobj', '--needed-libs', path)
    return sorted({dep.strip() for entries in re.findall(r'NeededLibraries \[([^\]]*)\]', text, re.S)
                   for dep in entries.splitlines() if dep.strip()})


def compilation_records(database):
    for row in json.loads(database.read_text()):
        directory = Path(row['directory'])
        source = (directory / row['file']).resolve()
        output = row.get('output')
        if output is None:
            args = row.get('arguments') or shlex.split(row['command'])
            if '-o' not in args:
                raise ValueError(f'{database}: no object output for {source}')
            output = args[args.index('-o') + 1]
        yield (directory / output).resolve(), source


def compilation_sources(root, databases):
    by_object = defaultdict(set)
    by_full_object = defaultdict(set)
    for database in databases:
        for object_path, source in compilation_records(database):
            if source.is_relative_to(root):
                source = source.relative_to(root)
            by_object[object_path.name].add(source.as_posix())
            by_full_object[object_path.as_posix()].add(source.as_posix())
    return by_object, by_full_object


def source_notice(source, prefixes):
    options = [(len(prefix), notice) for prefix, notice in prefixes.items()
               if source == prefix or prefix.endswith('/') and source.startswith(prefix)]
    return max(options)[1] if options else None


def member_source(archive, obj, by_object, by_full_object):
    actual = (archive.parent / obj).resolve().as_posix()
    matches = by_full_object.get(actual) or by_object.get(Path(obj).name) or set()
    return next(iter(matches)) if len(matches) == 1 else None


def archive_rules(rules, archive, member):
    rule = rules.get('archive_members', {}).get(archive.name, {}).get(member, {})
    scope = rule.get('path_part')
    return rule if scope is None or scope in archive.parts else {}


def notice_for(profile, source):
    if profile == 'compiler-rt':
        if not source.startswith('compiler-rt/'):
            raise ValueError(f'non-compiler-rt source in the compiler runtime: {source}')
        return 'compiler-rt'
    groups = {
        'dlmalloc/': 'wasi-dlmalloc',
        'emmalloc/': 'wasi-emmalloc',
        'fts/musl-fts/': 'wasi-musl-fts',
        'libc-bottom-half/cloudlibc/': 'wasi-cloudlibc',
        'libc-top-half/musl/': 'wasi-musl',
    }
    return next((notice for prefix, notice in groups.items() if source.startswith(prefix)),
                'wasi-libc-apache-llvm')


def known_archive(archive, objects, provenance):
    record = json.loads(provenance.read_text())
    with archive.open('rb') as file:
        digest = file_digest(file, 'sha256').hexdigest()
    rows = record['members']
    if (record['schema'] != 1 or record['archive_sha256'] != digest
            or not re.fullmatch(r'[0-9a-f]{64}', record.get('source_archive_sha256') or '')
            or record['profile'] not in ('wasi-libc', 'compiler-rt')
            or [row['name'] for row in rows] != objects):
        raise ValueError(f'{archive}: archive/source provenance does not match the actual inputs')
    for row in rows:
        relative = PurePosixPath(row['source'])
        if (not relative.parts or relative.is_absolute() or '..' in relative.parts
                or relative.as_posix() != row['source'] or row['notice'] != notice_for(record['profile'], row['source'])):
            raise ValueError(f'{archive}: invalid source provenance for {row["name"]}')
        yield f'{record["profile"]}:{relative}', row['notice']


def audit(root, databases, archives, binaries, packages, link_maps, rules, notice_ids, provenance=None):
    root = root.resolve()
    provenance = provenance or {}
    used_provenance = set()
    proven_inputs = defaultdict(lambda: defaultdict(set))
    scoped = defaultdict(list)
    regular = []
    for database in databases:
        if isinstance(database, tuple):
            archive_scope, path = database
            scoped[archive_scope].append(path)
        else:
            regular.append(database)
    general = compilation_sources(root, regular)
    scoped_sources = {scope: compilation_sources(root, items) for scope, items in scoped.items()}
    report = {'archive_members': [], 'linked_archive_members': [], 'linked_objects': [],
              'bundled_libraries': [], 'dynamic_dependencies': [], 'unknown': []}
    unknown = defaultdict(set)

    def require(artifact, label, notice):
        if not notice:
            unknown[artifact].add(f'{label}: unattributed')
        elif notice != '@relift' and notice not in notice_ids:
            unknown[artifact].add(f'{label}: no notice {notice}')

    def member(archive, obj, target, artifact, known=None):
        alternatives = proven_inputs[str(archive)].get(obj, set())
        if known is not None or len(alternatives) == 1:
            source, notice = known if known is not None else next(iter(alternatives))
        elif alternatives:
            source, notice = None, None
        else:
            indexes = scoped_sources.get(str(archive)) or scoped_sources.get(archive.name) or general
            source = member_source(archive, obj, *indexes)
            described = archive_rules(rules, archive, obj)
            if source is None:
                source = described.get('source')
            notice = source_notice(source, rules.get('sources', {})) if source else None
            if notice is None and source == described.get('source'):
                notice = described.get('notice')
            if notice is None and archive.suffix == '.rlib':
                crate = re.fullmatch(r'lib([a-zA-Z0-9_]+)-[0-9a-f]+\.rlib', archive.name)
                if crate:
                    notice = rules.get('rust', {}).get(crate[1])
        report[target].append({'archive': str(archive), 'object': obj, 'source': source, 'notice': notice})
        require(artifact, f'{archive}({obj})', notice)

    for archive in sorted(archives):
        objects = run('llvm-ar', 't', archive).splitlines()
        if not objects:
            raise ValueError(f'{archive}: empty archive')
        archive_key = str(archive)
        if archive_key in provenance:
            used_provenance.add(archive_key)
            for obj, known in zip(objects, known_archive(archive, objects, provenance[archive_key]), strict=True):
                proven_inputs[archive_key][obj].add(known)
                member(archive, obj, 'archive_members', archive_key, known)
        else:
            for obj in objects:
                member(archive, obj, 'archive_members', archive_key)
    if unused := provenance.keys() - used_provenance:
        raise ValueError(f'provenance supplied for archives not audited: {sorted(unused)}')
    for link_map in sorted(link_maps):
        text = link_map.read_text(errors='strict')
        linked = sorted(set(ARCHIVE_MEMBER.findall(text)))
        direct = sorted(set(DIRECT_OBJECT.findall(text)))
        if not linked and not direct:
            raise ValueError(f'{link_map}: no recognized linked inputs; review the linker format')
        for archive, obj in linked:
            member(root / archive, obj, 'linked_archive_members', str(link_map))
        for obj in direct:
            source = member_source(link_map, obj, *general)
            notice = source_notice(source, rules.get('sources', {})) if source else None
            report['linked_objects'].append({'link_map': str(link_map), 'object': obj,
                                             'source': source, 'notice': notice})
            require(str(link_map), f'{link_map}:{obj}', notice)

    def binary(artifact, name, path, bundled, bundled_dso=False):
        if bundled_dso:
            notice = rules.get('bundled', {}).get(Path(name).name)
            report['bundled_libraries'].append({'artifact': artifact, 'path': name, 'notice': notice})
            require(artifact, f'{artifact}:{name}', notice)
        system = rules.get('system', [])
        for dependency in needed(path):
            basename = Path(dependency).name
            if basename in bundled:
                attribution = 'bundled (audited separately)'
            elif dependency in system:
                attribution = 'platform-provided (not redistributed)'
            else:
                attribution = rules.get('needed', {}).get(dependency)
                require(artifact, f'{artifact}:{name} imports {dependency}', attribution)
            report['dynamic_dependencies'].append({'artifact': artifact, 'binary': name,
                                                   'dependency': dependency, 'attribution': attribution})

    for path in sorted(binaries):
        binary(str(path), path.name, path, set())

    def native(header):
        return header[:4] in MAGIC or header[:2] == b'MZ'

    for package in sorted(packages):
        artifact = str(package)
        if package.is_dir():
            paths = []
            for path in sorted(package.rglob('*')):
                if path.is_symlink() or not path.is_file():
                    continue
                with path.open('rb') as f:
                    if native(f.read(4)):
                        paths.append(path)
            bundled = {p.name for p in paths if DYNAMIC.search(p.name) or '.framework/' in p.as_posix()}
            for path in paths:
                name = path.relative_to(package).as_posix()
                binary(artifact, name, path, bundled, path.name in bundled)
        elif zipfile.is_zipfile(package):
            with zipfile.ZipFile(package) as archive_zip:
                paths = []
                for info in archive_zip.infolist():
                    if info.is_dir():
                        continue
                    with archive_zip.open(info) as f:
                        if native(f.read(4)):
                            paths.append(info)
                bundled = {Path(p.filename).name for p in paths if DYNAMIC.search(p.filename)
                           or '.framework/' in p.filename}
                for info in paths:
                    with archive_zip.open(info) as f, tempfile.NamedTemporaryFile() as tmp:
                        import shutil
                        shutil.copyfileobj(f, tmp)
                        tmp.flush()
                        binary(artifact, info.filename, Path(tmp.name), bundled,
                               Path(info.filename).name in bundled)
        else:
            raise ValueError(f'{package}: expected the staged AppDir/.app or a ZIP/APK')
        if not paths:
            raise ValueError(f'{package}: no native files found')
    report['unknown'] = sorted({item for items in unknown.values() for item in items})
    report['unknown_by_artifact'] = {path: len(items) for path, items in sorted(unknown.items())}
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--root', type=Path, default=Path.cwd())
    parser.add_argument('--rules', type=Path, required=True)
    parser.add_argument('--notice-ids', type=Path, required=True,
                        help='JSON array of C and Rust notice IDs in the staged document')
    parser.add_argument('--compile-db', type=Path, action='append', default=[])
    parser.add_argument('--archive-compile-db', nargs=2, metavar=('ARCHIVE', 'PATH'), action='append', default=[],
                        help='restrict this compilation database to one archive path or basename')
    parser.add_argument('--archive-provenance', nargs=2, metavar=('ARCHIVE', 'PATH'), action='append', default=[],
                        help='bulk provenance verified from this archive’s pinned source and build graph')
    parser.add_argument('--archive', type=Path, action='append', default=[])
    parser.add_argument('--binary', type=Path, action='append', default=[])
    parser.add_argument('--package', type=Path, action='append', default=[])
    parser.add_argument('--link-map', type=Path, action='append', default=[])
    parser.add_argument('--out', type=Path)
    args = parser.parse_args()
    if not (args.archive or args.binary or args.package or args.link_map):
        parser.error('supply at least one artifact or link map')
    try:
        scoped = [(archive, Path(path)) for archive, path in args.archive_compile_db]
        provenance = {archive: Path(path) for archive, path in args.archive_provenance}
        if len(provenance) != len(args.archive_provenance):
            raise ValueError('duplicate archive provenance path')
        result = audit(args.root, args.compile_db + scoped, args.archive, args.binary, args.package,
                       args.link_map, json.loads(args.rules.read_text()), set(json.loads(args.notice_ids.read_text())),
                       provenance=provenance)
        text = json.dumps(result, indent=2) + '\n'
        if args.out:
            args.out.write_text(text)
        else:
            print(text, end='')
        return int(bool(result['unknown']))
    except (OSError, ValueError) as error:
        parser.exit(2, f'link notices: {error}\n')


if __name__ == '__main__':
    raise SystemExit(main())
