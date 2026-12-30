#!/usr/bin/env python3
"""Generate deterministic, target-specific release notices from locked Cargo sources."""
import argparse
import hashlib
from html import escape
import json
import os
from pathlib import Path
import re
import subprocess
import tomllib

ROOT = Path(__file__).resolve().parents[2]
ARTIFACTS = {
    'cli': ('Cargo.toml', 'relift', ('unknown-linux-gnu', 'apple-darwin', 'pc-windows-gnullvm')),
    'launcher': ('launcher/Cargo.toml', 'relift-launcher',
                 ('unknown-linux-gnu', 'apple-darwin', 'pc-windows-msvc')),
}
DEVICE = ('guests/gb/devices/Cargo.toml', 'relift-gb-devices')


def release_targets():
    for artifact, (_, _, systems) in ARTIFACTS.items():
        for system in systems:
            for arch in ('aarch64', 'x86_64'):
                yield artifact, f'{arch}-{system}'
        if artifact == 'launcher':
            yield artifact, 'aarch64-linux-android'


def identity_manifest(artifact, repository):
    lock = (repository / ARTIFACTS[artifact][0]).with_name('Cargo.lock')
    targets = [target for name, target in release_targets() if name == artifact]
    if artifact == 'launcher':
        targets.append('wasm32-unknown-unknown')
    inventory = {target: sorted((p['name'], p['version'])
                                for p in release_packages(artifact, target, repository))
                 for target in sorted(targets)}
    return json_bytes({'lock_sha256': sha256(lock.read_bytes()), 'targets': inventory})


def identity(package):
    return f"{package['name']} {package['version']}"


def release_packages(artifact, target, repository=ROOT):
    repository = repository.resolve()
    manifest, root = DEVICE if artifact == 'gb-device' else ARTIFACTS[artifact][:2]
    flags = ['--manifest-path', manifest, '--locked', '--offline']
    if artifact == 'gb-device':
        flags.append('--no-default-features')
    metadata = json.loads(subprocess.check_output(
        ['cargo', 'metadata', *flags, '--format-version', '1', '--filter-platform', target],
        cwd=repository,
    ))
    # Cargo metadata resolves the workspace, so features selected by another
    # workspace member can add edges not selected by `cargo build -p`. Match
    # the audit: intersect the walk with the selected package's normal tree.
    tree = subprocess.check_output(
        ['cargo', 'tree', *flags, '--target', target, '-p', root, '-e',
         'normal,no-proc-macro', '--prefix', 'none', '--format', '{p}', '--no-dedupe',
         '--color', 'never'],
        cwd=repository, text=True, encoding='utf-8',
    )
    actual = {re.sub(r' v(?=\d)', ' ', line.split(' (', 1)[0]) for line in tree.splitlines()}
    packages = {p['id']: p for p in metadata['packages']}
    nodes = {p['id']: p for p in metadata['resolve']['nodes']}
    todo = [next(p['id'] for p in packages.values() if p['name'] == root
                 and p['id'] in metadata['workspace_members'])]
    seen = set()
    result = {}
    while todo:
        pid = todo.pop()
        if pid in seen:
            continue
        seen.add(pid)
        package = packages[pid]
        if any('proc-macro' in t['kind'] for t in package['targets']):
            continue
        todo.extend(edge['pkg'] for edge in nodes[pid]['deps']
                    if any(kind['kind'] is None for kind in edge['dep_kinds']))
        source = Path(package['manifest_path']).parent.resolve()
        if not package['source'] and source.is_relative_to(repository):
            if not {'vendor', 'third_party'}.intersection(source.relative_to(repository).parts):
                continue
        key = identity(package)
        if key not in actual:
            continue
        if key in result:
            raise ValueError(f'{artifact}/{target}: ambiguous package {key} from multiple sources')
        result[key] = package
    unmatched = actual - {identity(packages[pid]) for pid in seen}
    if unmatched:
        raise ValueError(f'{artifact}/{target}: tree packages absent from metadata walk: {sorted(unmatched)}')
    return [result[key] for key in sorted(result)]

# Include vendored native license files too, but not code with a notice-like
# basename (e.g. objc2's copying.rs or XZ's license-check.sh).
BASENAME = re.compile(
    r"^(?:licen[cs]e|copying|notice|copyright|unlicense|authors|"
    r"third[-_ ]?party[-_ ]?notices?|mit[-_ ]?license|ofl|ufl)(?:$|[-._ ])", re.IGNORECASE
)
GRANT = re.compile(r"^(?:licen[cs]e|copying|unlicense)(?:$|[-._ ])", re.IGNORECASE)
LICENSE_DIR_NAMES = {'license', 'licenses', 'licence', 'licences'}
CODE_SUFFIXES = {".rs", ".sh", ".py", ".c", ".h", ".cpp", ".in"}


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def license_texts(package, overrides):
    """Return {source label: unmodified bytes}; require a crate grant."""
    key = f"{package['name']} {package['version']}"
    root = Path(package['manifest_path']).parent.resolve()

    def in_license_dir(path):
        return any(part.lower() in LICENSE_DIR_NAMES for part in path.relative_to(root).parts[:-1])

    paths = {
        p for p in root.rglob('*')
        if p.is_file() and p.suffix.lower() not in CODE_SUFFIXES
        and (BASENAME.match(p.name) or in_license_dir(p)
             or p.name.lower().endswith('-license.txt')
             or (p.suffix.lower() == '.txt' and p.with_suffix('.ttf').is_file()))
    }
    declared = package.get('license_file')
    if declared:
        path = (root / declared).resolve()
        if not path.is_relative_to(root) or not path.is_file():
            raise ValueError(f'{key}: missing or out-of-tree license-file {declared}')
        paths.add(path)
    has_grant = bool(declared)
    texts = {}
    for path in sorted(paths, key=lambda item: item.relative_to(root).as_posix()):
        if not path.resolve().is_relative_to(root):
            raise ValueError(f'{key}: out-of-tree notice {path.name}')
        data = path.read_bytes()
        if not data.strip():
            raise ValueError(f'{key}: empty notice {path.relative_to(root)}')
        data.decode('utf-8')
        texts[path.relative_to(root).as_posix()] = data
        # A grant in the crate root or its own license directory can cover
        # the crate; a nested work's notices cannot stand in for that grant.
        parts = path.relative_to(root).parts
        has_grant |= ((len(parts) == 1 and bool(GRANT.match(parts[0])))
                      or (len(parts) > 1 and parts[0].lower() in LICENSE_DIR_NAMES))
    for source, data in overrides.get(key, {}).items():
        data.decode('utf-8')
        texts[source] = data
        has_grant = True
    if not has_grant:
        raise ValueError(f'{key}: no license text for the crate; review an exact upstream override')
    return texts


def update_output(path, expected, *, check):
    try:
        current = path.read_bytes()
    except FileNotFoundError:
        current = None
    if current == expected:
        return
    if check:
        raise ValueError(f'{path}: notice drift; regenerate the staged release notices')
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(expected)


OVERRIDES = ROOT / 'scripts/ci/rust-notice-overrides'
TOOLCHAIN_NOTICES = Path(os.environ.get(
    'RELIFT_RUST_TOOLCHAIN_NOTICE_DIR', ROOT / 'target/rust-toolchain-notices',
))


def load_toolchain_notices(directory=TOOLCHAIN_NOTICES, repository=ROOT):
    """The standard library and compiler runtime are outside both Cargo.lock files."""
    index = json.loads((directory / 'index.json').read_bytes())
    version = tomllib.loads((repository / 'rust-toolchain.toml').read_text(encoding='utf-8'))['toolchain']['channel']
    info = dict(line.split(': ', 1) for line in subprocess.check_output(
        ['rustc', '--version', '--verbose'], cwd=repository, text=True, encoding='utf-8',
    ).splitlines() if ': ' in line)
    if index['version'] != version or info.get('release') != version or info.get('commit-hash') != index['revision']:
        raise ValueError('Rust toolchain differs from the reviewed runtime notices; refresh the pinned text')
    texts = {}
    for label, digest in index['texts'].items():
        if not re.fullmatch(r'[0-9a-f]{64}', digest):
            raise ValueError(f'invalid Rust runtime notice hash: {label}')
        data = (directory / 'texts' / digest).read_bytes()
        if not data.strip() or sha256(data) != digest:
            raise ValueError(f'invalid Rust runtime notice bytes: {label}')
        data.decode('utf-8')
        texts[label] = data
    required = {'COPYRIGHT', 'LICENSE-MIT', 'LICENSE-APACHE',
                'library/compiler-builtins/LICENSE.txt', 'library/compiler-builtins/libm/LICENSE.txt',
                'src/llvm-project/libunwind/LICENSE.TXT',
                'COPYRIGHT-library.html (in-tree notices, rendered as text)'}
    if not required <= texts.keys():
        raise ValueError(f'incomplete Rust runtime notices: {sorted(required - texts.keys())}')
    texts['Rust toolchain source and scope'] = (
        f'Rust {version}, revision {index["revision"]}\n'
        f'Official rust-src: {index["rust-src"]["url"]}\n'
        f'SHA-256: {index["rust-src"]["sha256"]}\n'
        f'Official {index["rust-docs"]["path"]}: SHA-256 {index["rust-docs"]["sha256"]}\n\n'
        'The MIT OR Apache-2.0 default covers the Rust standard library (std, core, alloc,\n'
        'startup, panic and platform modules), except as noted. Compiler-builtins\n'
        'uses MIT AND Apache-2.0 WITH LLVM-exception; see its own LICENSE.txt and\n'
        'libm/LICENSE.txt for the exact scopes. Unwind support and vendored code\n'
        'also carry their own terms. This collection includes conditional runtime\n'
        'components, not a per-symbol link map.\n'
    ).encode('utf-8')
    return ({'name': 'Rust standard library and runtime', 'version': version,
             'license': 'MIT OR Apache-2.0'}, texts)


def load_overrides(directory=OVERRIDES):
    """Read and validate exact upstream bytes once; no network in generation."""
    overrides = {}
    for entry in json.loads((directory / 'index.json').read_bytes()):
        texts = {}
        revision = entry['revision']
        if not re.fullmatch(r'[0-9a-f]{40}', revision):
            raise ValueError(f'invalid override revision: {revision}')
        for file in entry['texts']:
            url = file['source']
            digest = file['sha256']
            if not url.startswith('https://') or not re.fullmatch(r'[0-9a-f]{64}', digest):
                raise ValueError(f'invalid override source or SHA-256: {file}')
            data = (directory / 'texts' / digest).read_bytes()
            if not data.strip() or sha256(data) != digest:
                raise ValueError(f'invalid override bytes at {url}')
            label = f'{url} ({file["note"]})' if 'note' in file else url
            texts[label] = data
        if not texts:
            raise ValueError(f'override {revision} has no full texts')
        for package in entry['packages']:
            if package in overrides:
                raise ValueError(f'duplicate override: {package}')
            overrides[package] = (revision, texts)
    return overrides


def release_entries(artifact, target, overrides, repository=ROOT):
    result = []
    for package in release_packages(artifact, target, repository):
        key = identity(package)
        selected = {}
        if key in overrides:
            revision, texts = overrides[key]
            vcs = Path(package['manifest_path']).with_name('.cargo_vcs_info.json')
            if not vcs.is_file() or json.loads(vcs.read_bytes())['git']['sha1'] != revision:
                raise ValueError(f'{key}: crate VCS revision differs from reviewed override')
            selected[key] = texts
        result.append((package, license_texts(package, selected)))
    return result


def expression(package):
    return package['license'] or f"See declared license file: {package['license_file']}"


SECTION_TITLES = {
    'cli': 'Relift CLI Rust dependencies',
    'launcher': 'Relift launcher Rust dependencies',
    'toolchain': 'Rust standard library and runtime',
    'project': 'Relift CLI license',
}


def md_cell(value):
    return (escape(value, quote=False).replace('|', '&#124;').replace('`', '&#96;')
            .replace('[', '&#91;').replace(']', '&#93;'))


def packages_for_doc(artifact, overrides, repository=ROOT, *, targets=None):
    by_package = {}
    doc_targets = targets if targets is not None else [target for name, target in release_targets() if name == artifact]
    for target in doc_targets:
        entries = release_entries(artifact, target, overrides, repository)
        for package, files in entries:
            key = identity(package)
            if key not in by_package:
                by_package[key] = package, files, []
            previous, known_files, targets = by_package[key]
            if expression(previous) != expression(package) or known_files != files:
                raise ValueError(f'{artifact}: {key} has conflicting notice data across targets')
            targets.append(target)
    return [by_package[key] for key in sorted(by_package)]


def render_markdown(sections, repository=ROOT):
    """Canonical Markdown: dependency/target index plus byte-exact full texts."""
    anchors = {}
    names = {}
    chunks = []
    for kind, target, entries in sections:
        data_to_paths = {}
        for _, files, _ in entries:
            for path, data in files.items():
                if data not in anchors:
                    data_to_paths.setdefault(data, set()).add(path)
        for i, data in enumerate(sorted(data_to_paths, key=sha256), 1):
            names[data] = f'{kind} text {i:03d}'
            anchors[data] = names[data].replace(' ', '-')
        lines = [f'## {SECTION_TITLES[kind]}', '']
        if target:
            lines.extend((f'Release target: `{target}`', ''))
        if kind in ARTIFACTS:
            lockfile = (repository / ARTIFACTS[kind][0]).with_name('Cargo.lock')
            lock_digest = sha256(lockfile.read_bytes())
            by_target = {}
            for package, _, targets in entries:
                for triple in targets:
                    by_target.setdefault(triple, []).append((package['name'], package['version']))
            for packages in by_target.values():
                packages.sort()
            payload = json_bytes({'lock_sha256': lock_digest, 'targets': dict(sorted(by_target.items()))})
            key = f'{kind}-cargo-identities'
            lines.extend(('Inventory: cargo', f'Lockfile SHA-256: {lock_digest}', '',
                          f'<!-- relift:cargo-identities-v1 {key} {len(payload)} {sha256(payload)} -->',
                          '<!--', payload.decode('utf-8') + '-->',
                          f'<!-- relift:end-cargo-identities-v1 {key} -->', '',
                          'External normal Cargo dependencies from the locked target graph. '
                          'This excludes build/dev dependencies, proc-macros and system libraries.', ''))
        if kind == 'toolchain':
            lines.extend(('Inventory: rust-toolchain', '',
                          'Pinned Rust standard-library, compiler-runtime and conditional '
                          'platform sources. This is not a per-symbol link map.', ''))
        lines.extend(('| Name | Version | License expression | Release targets | Full texts |',
                      '| --- | --- | --- | --- | --- |'))
        for package, files, targets in entries:
            links = ', '.join(f'[{md_cell(path)}](#{anchors[data]})' for path, data in files.items())
            cells = [md_cell(package['name']), md_cell(package['version']), md_cell(expression(package)),
                     ', '.join(map(md_cell, targets)) if targets else 'All', links]
            lines.append('| ' + ' | '.join(cells) + ' |')
        chunks.append(('\n'.join(lines) + '\n').encode('utf-8'))
        for data in sorted(data_to_paths, key=sha256):
            paths = ', '.join(md_cell(path) for path in sorted(data_to_paths[data]))
            fence = b'`' * max(3, 1 + max((len(m.group()) for m in re.finditer(rb'`+', data)), default=0))
            chunks.extend((f'\n### {names[data]}\n\nSources: {paths}\n\n'.encode('utf-8'),
                           fence + b'text\n', data, b'' if data.endswith(b'\n') else b'\n', fence + b'\n'))
        chunks.append(b'\n')
    return b''.join(chunks)


def json_bytes(obj):
    return (json.dumps(obj, indent=2, ensure_ascii=False) + '\n').encode('utf-8')


def expressions(repository):
    pins = {}
    for artifact, target in release_targets():
        versions_by_name = pins.setdefault((artifact, target), {})
        for package in release_packages(artifact, target, repository):
            expressions_by_version = versions_by_name.setdefault(package['name'], {})
            version = package['version']
            declaration = expression(package)
            if expressions_by_version.setdefault(version, declaration) != declaration:
                raise ValueError(f'{artifact}/{target}: conflicting license expressions for {identity(package)}')
    return pins


def compatibility_line(version):
    components = (re.split(r'[+-]', version, maxsplit=1)[0].split('.') + ['0', '0'])[:3]
    major, minor, patch = components
    return (major,) if major != '0' else (major, minor) if minor != '0' else (major, minor, patch)


def spdx_changes(old, new):
    changes = []
    for name in sorted(old.keys() & new.keys()):
        before, after = old[name], new[name]
        for version in sorted(before.keys() & after.keys()):
            if before[version] != after[version]:
                changes.append(f'{name} {version}: {before[version]} -> {after[version]}')
        removed = before.keys() - after.keys()
        for version in sorted(after.keys() - before.keys()):
            same_line = {v for v in before if compatibility_line(v) == compatibility_line(version)}
            for previous in sorted((same_line & removed) or same_line or removed or before.keys()):
                if before[previous] != after[version]:
                    changes.append(f'{name} {previous} -> {version}: {before[previous]} -> {after[version]}')
    return changes


def release_spdx_changes(old, new):
    return [f'{artifact}/{target}: {change}'
            for artifact, target in sorted(old.keys() & new.keys())
            for change in spdx_changes(old[artifact, target], new[artifact, target])]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path, nargs='?')
    parser.add_argument('--compare-spdx', type=Path, metavar='OLD_CHECKOUT',
                        help='review Cargo license changes per release artifact and target')
    parser.add_argument('--check', action='store_true')
    parser.add_argument('--wasi', action='store_true')
    parser.add_argument('--identities', choices=ARTIFACTS, help='export locked package identities per target')
    parser.add_argument('--repository', type=Path, help='read identity graphs from this checkout')
    args = parser.parse_args()
    if args.compare_spdx:
        if args.output or args.identities or args.check or args.wasi or args.repository:
            parser.error('--compare-spdx is a standalone check')
        changes = release_spdx_changes(expressions(args.compare_spdx), expressions(ROOT))
        if changes:
            parser.error('review Cargo license changes:\n' + '\n'.join(changes))
        return
    if not args.output:
        parser.error('output path required')
    if args.identities:
        if args.wasi:
            parser.error('--wasi cannot be combined with --identities')
        update_output(args.output, identity_manifest(args.identities, args.repository or ROOT), check=args.check)
        return
    if args.repository:
        parser.error('--repository requires --identities')
    # The launcher supports one signed CLI sidecar. Keep exact target
    # membership in its table, deduplicating only identical full texts.
    targets = ['wasm32-wasip1'] if args.wasi else None
    entries = packages_for_doc('cli', load_overrides(), targets=targets)
    toolchain = load_toolchain_notices()
    document = (ROOT / 'LICENSE').read_bytes() + b'\n' + render_markdown([
        ('cli', 'wasm32-wasip1' if args.wasi else None, entries), ('toolchain', None, [(*toolchain, [])]),
    ])
    for title, path in [('Arm AARCHMRS (BSD-3-Clause)', 'cpus/arm64/NOTICE-AARCHMRS'),
                        ('Win32 metadata (MIT)', 'guests/windows/thunkgen/NOTICE-windows-rs')]:
        notice = (ROOT / path).read_bytes()
        document += f'## {title}\n\n```text\n'.encode() + notice
        document += b'```\n' if notice.endswith(b'\n') else b'\n```\n'
    update_output(args.output, document, check=args.check)


if __name__ == '__main__':
    main()
