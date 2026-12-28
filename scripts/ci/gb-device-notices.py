#!/usr/bin/env python3
"""Extend a staged runtime-NOTICES for one no-default GB-device archive.

The Git allowlist binds reviewed root grants to exact source revisions.
Rustyboi's root MIT grant covers workspace members without their own declaration.
"""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tarfile
import tomllib

sys.path.insert(0, str(Path(__file__).resolve().parent))
import package_notices as runtime
import refresh_rust_toolchain_notices as toolchain
import rust_notices as cargo

ROOT = cargo.ROOT
PERMISSIVE = re.compile(r'(?:0BSD|MIT|Apache-2\.0(?: WITH LLVM-exception)?|Zlib|Unlicense|Unicode-3\.0)(?: OR (?:0BSD|MIT|Apache-2\.0(?: WITH LLVM-exception)?|Zlib|Unlicense|Unicode-3\.0))*')
GIT_GRANTS = {
    ('https://github.com/USA-RedDragon/rustyboi', 'b51f6b9b84107764550468fd37942e1c369b6eb5'):
        ('LICENSE', 'e96a5ed19424397279c24e9efb07828790508d1cc25656fc74087d15d295f334', 'MIT'),
}


def checked_license(package):
    license = package.get('license')
    if not license or not PERMISSIVE.fullmatch(license.replace('MIT/Apache-2.0', 'MIT OR Apache-2.0')):
        raise ValueError(f'{cargo.identity(package)}: unreviewed license expression {license!r}')
    return license


def rustc(*args):
    return subprocess.check_output(['rustc', *args], cwd=ROOT, text=True).strip()


def repository_entries(target, overrides):
    """Read grants from lock-verified crate archives and exact Git objects."""
    lock = (ROOT / cargo.DEVICE[0]).with_name('Cargo.lock')
    rows = {(cargo.identity(p), p.get('source')): p
            for p in tomllib.loads(lock.read_text())['package']}
    for package in cargo.release_packages('gb-device', target):
        key = cargo.identity(package)
        source = package['source']
        if (key, source) not in rows:
            raise ValueError(f'{key}: source not pinned by {lock.name}')
        path = Path(package['manifest_path']).parent
        if source.startswith('registry+https://github.com/rust-lang/crates.io-index'):
            crate = path.parents[2] / 'cache' / path.parent.name / f'{path.name}.crate'
            if toolchain.archive_digest(crate) != rows[key, source]['checksum']:
                raise ValueError(f'{key}: archive differs from Cargo.lock')
            with tarfile.open(crate, 'r:gz') as tar:
                content = {m.name.removeprefix(path.name + '/'): tar.extractfile(m).read()
                           for m in tar if m.isfile() and m.name.startswith(path.name + '/')}
            meta = tomllib.loads(content['Cargo.toml'].decode())['package']
            if (cargo.identity(meta), meta.get('license')) != (key, package.get('license')):
                raise ValueError(f'{key}: metadata differs from the locked package')
            files = archive_grants(content, meta, overrides)
            url = f'https://crates.io/crates/{package["name"]}/{package["version"]}'
        elif source.startswith('git+https://'):
            remote, _, revision = source.removeprefix('git+').rpartition('#')
            if not re.fullmatch(r'[0-9a-f]{40}', revision):
                raise ValueError(f'{key}: invalid pinned Git commit')
            top = Path(subprocess.check_output(['git', '-C', path, 'rev-parse', '--show-toplevel'], text=True).strip())
            def git(*args):
                return subprocess.check_output(['git', '-C', top, *args])
            if git('rev-parse', 'HEAD').decode().strip() != revision:
                raise ValueError(f'{key}: Git checkout differs from Cargo.lock')
            subdir = path.relative_to(top).as_posix()
            expected_manifest = git('show', f'{revision}:{subdir}/Cargo.toml')
            if (path / 'Cargo.toml').read_bytes() != expected_manifest:
                raise ValueError(f'{key}: Git manifest differs from the pinned commit')
            files = {name: git('show', f'{revision}:{name}')
                     for name in git('ls-tree', '--name-only', '-z', revision).decode().split('\0')
                     if cargo.BASENAME.match(name) and cargo.GRANT.match(name)}
            remote = remote.split('?', 1)[0]
            review = GIT_GRANTS.get((remote, revision))
            if not review or cargo.sha256(files.get(review[0], b'')) != review[1]:
                raise ValueError(f'{key}: no reviewed root grant for {remote} at {revision}')
            if not package.get('license'):
                package = {**package, 'license': review[2]}
            url = f'{remote}/tree/{revision}'
        else:
            raise ValueError(f'{key}: unsupported lock source {source!r}')
        yield key, checked_license(package), url, files


def archive_grants(content, package, overrides):
    key = cargo.identity(package)
    declared = package.get('license-file')
    if declared and declared not in content:
        raise ValueError(f'{key}: declared license file {declared} is missing')
    def license_path(name):
        parts = name.split('/')
        return any(p.lower() in cargo.LICENSE_DIR_NAMES for p in parts[:-1])
    texts = {name: data for name, data in content.items()
             if Path(name).suffix.lower() not in cargo.CODE_SUFFIXES
             and (name == declared or cargo.BASENAME.match(Path(name).name) or license_path(name))}
    has_grant = bool(declared) or any(
        ('/' not in name and cargo.GRANT.match(name)) or name.split('/')[0].lower() in cargo.LICENSE_DIR_NAMES
        for name in texts)
    if key in overrides:
        revision, files = overrides[key]
        vcs = json.loads(content.get('.cargo_vcs_info.json', b'{}'))
        if vcs.get('git', {}).get('sha1') != revision:
            raise ValueError(f'{key}: VCS revision differs from the reviewed override')
        texts.update(files)
        has_grant = True
    if not has_grant:
        raise ValueError(f'{key}: no complete grant in the exact source')
    return texts


def rust_entries(target, overrides, cache, device_archive):
    """Match full codegen disambiguators to the target sysroot's shipped rlibs."""
    sysroot = Path(rustc('--print', 'sysroot'))
    channel = tomllib.loads((sysroot / 'lib/rustlib/multirust-channel-manifest.toml').read_text())
    src = channel['pkg']['rust-src']
    version = src['version'].split()[0]
    info = src['target']['*']
    rust_version = dict(line.split(': ', 1) for line in rustc('-vV').splitlines() if ': ' in line)
    revision = rust_version['commit-hash']
    pin = tomllib.loads((ROOT / cargo.DEVICE[0]).with_name('rust-toolchain.toml').read_text())['toolchain']['channel']
    if version != pin or rust_version['release'] != pin:
        raise ValueError('rust-src differs from the pinned GB device compiler')
    archive = cache / f'rust-src-{version}.tar.xz'
    toolchain.prepare_archive(archive, info, download=True)

    members = {name.split('.', 1)[0] for name in subprocess.check_output(
        ['ar', 't', device_archive], text=True).splitlines()}
    libs = {p.stem[3:].rsplit('-', 1)[0] for p in
            Path(rustc('--print', 'target-libdir', '--target', target)).glob('lib*.rlib')
            if p.stem[3:] in members}
    if not {'std', 'core', 'alloc', 'compiler_builtins'} <= libs:
        raise ValueError(f'{target}: incomplete pinned Rust runtime')

    prefix = f'rust-src-{version}/'
    source = prefix + 'rust-src/lib/rustlib/src/rust/'
    common, vendor = {}, {}
    with tarfile.open(archive, 'r:xz') as tar:
        for member in tar:
            if not member.isfile():
                continue
            name = member.name
            if name == prefix + 'git-commit-hash':
                if tar.extractfile(member).read().decode().strip() != revision:
                    raise ValueError('Rust archive revision mismatch')
            elif name in {prefix + n for n in ('COPYRIGHT', 'LICENSE-MIT', 'LICENSE-APACHE')}:
                common[name.removeprefix(prefix)] = tar.extractfile(member).read()
            elif name.startswith(source):
                rel = name.removeprefix(source)
                parts = rel.split('/')
                if parts[:2] == ['library', 'vendor'] and len(parts) >= 4:
                    match = re.fullmatch(r'(.+?)-\d+\.\d+\.\d+.*', parts[2])
                    if match and match[1].replace('-', '_') in libs and (
                        parts[-1] in ('Cargo.toml', '.cargo_vcs_info.json') or toolchain.standalone_text(Path(rel))
                    ):
                        vendor.setdefault(parts[2], {})['/'.join(parts[3:])] = tar.extractfile(member).read()
                elif parts[:3] == ['src', 'llvm-project', 'libunwind'] or parts[:2] == ['library', 'compiler-builtins']:
                    if toolchain.standalone_text(Path(rel)):
                        common[rel] = tar.extractfile(member).read()
    report, unicode_text = toolchain.official_docs(sysroot)
    in_tree = report.decode().split('<body>', 1)[1].split('<h2 id="out-of-tree-dependencies">', 1)[0]
    common['COPYRIGHT-library.html (in-tree notices, rendered as text)'] = toolchain.paragraphs(in_tree)
    common['licenses/Unicode-3.0.txt'] = unicode_text
    common['Rust source archive SHA-256'] = (info['xz_hash'] + '\n').encode()
    yield f'Rust standard library and runtime {version}', 'MIT OR Apache-2.0; component terms below', info['xz_url'], common
    for content in vendor.values():
        package = tomllib.loads(content['Cargo.toml'].decode())['package']
        license = checked_license(package)
        yield (f'Rust standard library: {cargo.identity(package)}', license,
               f'https://crates.io/crates/{package["name"]}/{package["version"]}',
               archive_grants(content, package, overrides))


def extend_notice(base, entries):
    if not (base.startswith(runtime.FORMAT) and base.endswith(runtime.END)):
        raise ValueError('expected the staged runtime notice aggregate')
    out = bytearray(base[:-len(runtime.END)])
    for name, license, url, files in entries:
        out.extend(f'===== {runtime.field(name)} =====\nGroup: Game components\n'
                   f'License: {runtime.field(license)}\nLink: Source | {runtime.field(url)}\n\n'.encode())
        for path, data in sorted(files.items()):
            data.decode('utf-8')
            if (not data.strip() or b'\0' in data or runtime.END.rstrip() in data
                or re.search(rb'^===== .+ =====\r?$', data, re.MULTILINE)):
                raise ValueError(f'{name}: invalid notice text {path}')
            out.extend(f'{runtime.field(path)}\n\n'.encode() + data)
            if not data.endswith(b'\n'):
                out.extend(b'\n')
            out.extend(b'\n')
    out.extend(runtime.END)
    return bytes(out)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('target')
    parser.add_argument('notice', type=Path)
    parser.add_argument('archive', type=Path)
    parser.add_argument('--rust-src-cache', type=Path,
                        default=Path(os.environ.get('RUNNER_TEMP', ROOT / 'target')))
    args = parser.parse_args()
    overrides = cargo.load_overrides()
    lock = (ROOT / cargo.DEVICE[0]).with_name('Cargo.lock')
    identity = ('GB device archive', 'MIT', 'https://github.com/USA-RedDragon/relift', {
        'Locked no-default normal Rust dependency graph': (
            f'Target: {args.target}\nCargo.lock SHA-256: {cargo.sha256(lock.read_bytes())}\n'
            f'Archive SHA-256: {toolchain.archive_digest(args.archive)}\n'
        ).encode(),
    })
    rows = [identity, *repository_entries(args.target, overrides),
            *rust_entries(args.target, overrides, args.rust_src_cache, args.archive)]
    args.notice.write_bytes(extend_notice(args.notice.read_bytes(), rows))


if __name__ == '__main__':
    main()
