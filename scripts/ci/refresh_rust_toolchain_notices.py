#!/usr/bin/env python3
"""Refresh the reviewed Rust library notices from a pinned, downloaded rust-src archive.

This is the preparation step before Cargo graph generation and docgen. The
optional download only caches verified archives; it never installs a component.
"""
import argparse
from collections import defaultdict
import hashlib
from html import unescape
from pathlib import Path, PurePosixPath
import re
import shutil
import subprocess
import tarfile
import tomllib
from urllib.request import urlopen

import rust_notices as notices

COPYRIGHT_LINE = re.compile(
    rb'^\s*(?://[/!]?|/\*|\*|#|;)\s*(?:SPDX-FileCopyrightText:|Copyright\s+(?:\(c\)|\d))',
    re.IGNORECASE,
)
RUNTIME_DIRS = frozenset((
    'alloc', 'backtrace', 'compiler-builtins', 'core', 'panic_abort', 'panic_unwind',
    'portable-simd', 'rtstartup', 'std', 'std_detect', 'stdarch', 'unwind',
    'windows-sys', 'windows_link',
))
# These crates support targets absent from the CLI and launcher release matrix.
# The remaining runtime notice set is deliberately a cross-platform superset.
OFF_MATRIX = ('dlmalloc-', 'fortanix-sgx-abi-', 'hermit-abi-', 'moto-rt-', 'r-efi-',
              'vex-sdk-', 'wasip1-', 'wasip2-', 'wasip3-', 'wit-bindgen-')


def standalone_text(path):
    name = path.name.lower()
    return (path.suffix.lower() not in notices.CODE_SUFFIXES and
            (notices.BASENAME.match(name) or any(p.lower() in ('license', 'licenses') for p in path.parts[:-1])))


def archive_texts(archive, version, revision):
    """Read verified tar members directly: never extract source files to disk."""
    prefix = f'rust-src-{version}/'
    source = prefix + 'rust-src/lib/rustlib/src/rust/'
    texts, credit, vendors = {}, defaultdict(list), set()
    with tarfile.open(archive, 'r:xz') as tar:
        def read(name):
            member = tar.getmember(name)
            if not member.isfile():
                raise ValueError(f'not a regular source member: {name}')
            return tar.extractfile(member).read()

        if read(prefix + 'git-commit-hash').decode().strip() != revision:
            raise ValueError('rust-src revision differs from the compiler revision')
        for file in ('COPYRIGHT', 'LICENSE-MIT', 'LICENSE-APACHE'):
            texts[file] = read(prefix + file)
        for member in tar.getmembers():
            if not member.isfile() or not member.name.startswith(source):
                continue
            rel = PurePosixPath(member.name.removeprefix(source))
            if '..' in rel.parts:
                raise ValueError(f'unexpected rust-src member path: {rel}')
            compiled = (rel.parts[0] == 'library' and len(rel.parts) >= 3 and rel.parts[1] in RUNTIME_DIRS)
            if rel.parts[:2] == ('library', 'vendor'):
                if rel.parts[2].startswith(OFF_MATRIX):
                    continue
                vendors.add(rel.parts[2])
            if (rel.parts[0] == 'library' or rel.parts[:3] == ('src', 'llvm-project', 'libunwind')) and standalone_text(rel):
                texts[rel.as_posix()] = read(member.name)
            if compiled and rel.suffix in ('.rs', '.c', '.h', '.S', '.s'):
                for line in read(member.name).splitlines():
                    if COPYRIGHT_LINE.match(line) and rel.as_posix() not in credit[line]:
                        credit[line].append(rel.as_posix())
    texts['rust-src copyright headers (exact source lines)'] = b'\n\n'.join(
        line + b'\n' + '\n'.join(f'  {p}' for p in sorted(paths)).encode('utf-8')
        for line, paths in sorted(credit.items())
    ) + b'\n'
    return texts, vendors


def paragraphs(html):
    # Only used on the official HTML's headings and paragraphs, never on
    # <pre> blocks holding upstream license text (those are decoded intact).
    rows = [unescape(re.sub(r'<[^>]+>', '', match)) for match in
            re.findall(r'<(?:p|h[12])\b[^>]*>(.*?)</(?:p|h[12])>', html, re.DOTALL)]
    return ('\n\n'.join(' '.join(row.split()) for row in rows) + '\n').encode('utf-8')


def report_texts(report, vendors, files):
    """Keep official in-tree copyright statements; supplement absent vendor grants."""
    split = '<h2 id="out-of-tree-dependencies">Out-of-tree dependencies</h2>'
    body = report.decode('utf-8').split('<body>', 1)[1]
    in_tree, dependencies = body.split(split, 1)
    files['COPYRIGHT-library.html (in-tree notices, rendered as text)'] = paragraphs(in_tree)
    report_sections = re.split(r'<h3>📦 ([^<]+)</h3>', dependencies)
    text_owners = {name.split('/')[2] for name in files if name.startswith('library/vendor/')
                   and notices.GRANT.match(PurePosixPath(name).name)}
    for name, section in zip(report_sections[1::2], report_sections[2::2], strict=True):
        if name not in vendors - text_owners:
            continue
        for path, text in re.findall(r'<summary><code>([^<]+)</code></summary>\s*<pre>\n(.*?)\n                </pre>', section, re.DOTALL):
            path = unescape(path)
            files[f'COPYRIGHT-library.html / {name} / {path}'] = unescape(text).encode('utf-8')
            if notices.GRANT.match(PurePosixPath(path).name):
                text_owners.add(name)
    if missing := vendors - text_owners:
        raise ValueError(f'rust-src vendor packages missing a notice: {sorted(missing)}')


def archive_digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def prepare_archive(path, info, download):
    if not path.is_file() and download:
        path.parent.mkdir(parents=True, exist_ok=True)
        temporary = path.with_suffix('.partial')
        try:
            url = info['xz_url']
            if not url.startswith('https://static.rust-lang.org/'):
                raise ValueError(f'not an official Rust distribution URL: {url}')
            print(f'Fetching {url}', flush=True)
            with urlopen(url, timeout=60) as response, temporary.open('wb') as output:
                shutil.copyfileobj(response, output)
            if archive_digest(temporary) != info['xz_hash']:
                raise ValueError(f'{url}: Rust distribution archive checksum mismatch')
            temporary.replace(path)
        finally:
            temporary.unlink(missing_ok=True)
    if archive_digest(path) != info['xz_hash']:
        raise ValueError(f'{path}: Rust distribution archive checksum mismatch')


def official_docs(sysroot):
    # These notices ship in the rustc component, not the rust-docs component.
    doc = sysroot / 'share/doc/rust'
    return [(doc / file).read_bytes() for file in ('COPYRIGHT-library.html', 'licenses/Unicode-3.0.txt')]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('archive', type=Path, help='cache path for the pinned rust-src .tar.xz')
    parser.add_argument('output', type=Path, help='generated toolchain notice directory')
    parser.add_argument('--download', action='store_true', help='fetch missing official source/notice archives, without installing them')
    args = parser.parse_args()
    sysroot = Path(subprocess.check_output(['rustc', '--print', 'sysroot'], text=True).strip())
    channel = tomllib.loads((sysroot / 'lib/rustlib/multirust-channel-manifest.toml').read_text(encoding='utf-8'))
    rust_src = channel['pkg']['rust-src']
    version = rust_src['version'].split()[0]
    rustc = dict(line.split(': ', 1) for line in subprocess.check_output(
        ['rustc', '--version', '--verbose'], text=True,
    ).splitlines() if ': ' in line)
    revision = rustc['commit-hash']
    archive_info = rust_src['target']['*']
    prepare_archive(args.archive, archive_info, args.download)
    texts, vendors = archive_texts(args.archive, version, revision)
    report, unicode_license = official_docs(sysroot)
    report_texts(report, vendors, texts)
    # Copyright-library names this supplemental SPDX grant; COPYRIGHT and the
    # compiler-builtins/libunwind files already contain the other standard terms.
    texts['Rust toolchain documentation / licenses/Unicode-3.0.txt'] = unicode_license
    destination = args.output / 'texts'
    destination.mkdir(parents=True, exist_ok=True)
    index = {'version': version, 'revision': revision,
             'rust-src': {'url': archive_info['xz_url'], 'sha256': archive_info['xz_hash']},
             'rust-docs': {'path': 'share/doc/rust/COPYRIGHT-library.html', 'sha256': notices.sha256(report)},
             'texts': {}}
    for label, data in sorted(texts.items()):
        data.decode('utf-8')
        if not data.strip():
            raise ValueError(f'empty notice text: {label}')
        checksum = notices.sha256(data)
        (destination / checksum).write_bytes(data)
        index['texts'][label] = checksum
    (args.output / 'index.json').write_bytes(notices.json_bytes(index))
    print(f'{version} {revision}: {len(texts)} notice references, {len(set(index["texts"].values()))} exact texts')


if __name__ == '__main__':
    main()
