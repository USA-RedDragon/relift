"""Stage, seal and verify an immutable browser Launcher site."""
import argparse
from dataclasses import dataclass
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import tomllib
from types import SimpleNamespace
from urllib.parse import quote
from urllib.request import Request, urlopen

import stage

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'scripts/ci'))
import release_manifest
from release_readback import public_base

ROOT = Path(__file__).resolve().parents[2]
PRIMARY = 'https://github.com/USA-RedDragon/relift/releases/download'
COMPONENT = 'launcher-web'
NOTICE = release_manifest.CLI_NOTICE
TARGET = 'wasm32-wasip1'
RUNTIMES = {'gb': 'runtime', 'gba': 'runtime-gba', 'n64': 'runtime-n64', 'nds': 'runtime-nds',
            'linux': 'runtime-library', 'sms': 'runtime-sms'}
PACKS = {**RUNTIMES, 'toolchain': 'toolchain'}
N64_TRANSFER_PAK = 'n64-transfer-pak'
REQUIRED = (*stage.ASSETS, 'index.html', 'sw.js', 'pkg/relift-launcher.js', 'pkg/relift-launcher_bg.wasm',
            'packs/relift.wasm', f'packs/{NOTICE}', *(f'packs/{p}/manifest.json' for p in PACKS.values()),
            'packs/toolchain/bin/clang.wasm', 'packs/toolchain/bin/wasm-ld.wasm')
METADATA = {'manifest.json', 'manifest.json.sig', 'SHA256SUMS'}
MAX_MANIFEST = 4 * 1024**2
MAX_ASSET = 1024**3
MAX_UNPACKED = 2 * 1024**3


@dataclass(frozen=True)
class Selection:
    tag: str
    version: str
    component: str
    asset: str
    release_guest: str | None = None
    directory: str | None = None
    guest: str | None = None


def tag_version(tag, prefix):
    match = re.fullmatch(rf'{prefix}-v({release_manifest.SEMVER})', tag)
    if not match or len(tag) > 128:
        raise ValueError(f'invalid {prefix.removeprefix("runtime-")} release tag: {tag!r}')
    return match[1]


def selections(tags):
    if set(tags) - {N64_TRANSFER_PAK} != {'cli', *PACKS}:
        raise ValueError('select one tag each for CLI, GB, GBA, N64, NDS, SMS, Linux and LLVM toolchain')
    cli = tag_version(tags['cli'], 'cli-wasi')
    result = {'cli': Selection(tags['cli'], cli, 'cli-wasi', 'relift-wasm32-wasip1.wasm')}
    runtime_labels = (*RUNTIMES, N64_TRANSFER_PAK) if N64_TRANSFER_PAK in tags else RUNTIMES
    for label in runtime_labels:
        guest = 'n64' if label == N64_TRANSFER_PAK else label
        tag = tags[label]
        version = tag_version(tag, f'runtime-{guest}')
        inner = release_manifest.WASM_PACK_GUESTS[guest]
        if label == N64_TRANSFER_PAK and tag == tags['n64']:
            raise ValueError('N64 and N64 Transfer Pak need distinct release tags')
        result[label] = Selection(tag, version, 'runtime', f'runtime-{guest}-wasm32.tar.zst',
                                  guest, f'relift-runtime-{inner}-wasm32', inner)
    tag = tags['toolchain']
    version = tag_version(tag, 'toolchain-llvm-wasm')
    result['toolchain'] = Selection(tag, version, 'toolchain', f'relift-llvm-wasm-{version}.tar.zst',
                                    directory='relift-llvm-wasm')
    return result


def download(tag, name, dest, limit):
    url = f'{PRIMARY}/{tag}/{name}'
    subprocess.run(['curl', '--disable', '--fail', '--silent', '--show-error', '--location',
                    '--proto', '=https', '--proto-redir', '=https', '--connect-timeout', '10',
                    '--max-time', '150', '--retry', '2', '--retry-max-time', '150',
                    '--max-filesize', str(limit), '--output', dest, '--', url], check=True)


def read_json(path):
    if path.stat().st_size > MAX_MANIFEST:
        raise ValueError(f'oversized manifest: {path}')
    result = json.loads(path.read_bytes(), object_pairs_hook=release_manifest.unique_fields)
    if not isinstance(result, dict):
        raise ValueError(f'expected a manifest object: {path}')
    return result


def get_manifest(selection, folder, pin, fetch):
    manifest = folder / 'manifest.json'
    signature = folder / 'manifest.json.sig'
    fetch(selection.tag, manifest.name, manifest, MAX_MANIFEST)
    fetch(selection.tag, signature.name, signature, 64)
    release_manifest.verify_signature(manifest, signature, pin)
    result = read_json(manifest)
    if ((result.get('schema'), result.get('component'), result.get('tag'), result.get('version'),
         result.get('guest')) != (1, selection.component, selection.tag, selection.version, selection.release_guest)
            or type(result['schema']) is not int):
        raise ValueError(f'{selection.tag}: mismatched signed manifest identity')
    return result


def verify_abi(cli, runtime, tag):
    for component, counterpart in ((cli, runtime), (runtime, cli)):
        supported = component['requires']['abi']
        low, high, actual = supported['min'], supported['max'], counterpart['abi']
        if any(type(n) is not int or n <= 0 for n in (low, high, actual)) or not low <= actual <= high:
            raise ValueError(f'{tag}: incompatible CLI and runtime ABIs')


def asset_row(manifest, name, group, tag, limit):
    hits = [item for item in manifest[group] if item['name'] == name]
    in_other_group = any(a['name'] == name for a in manifest.get('sidecars' if group == 'assets' else 'assets', []))
    if len(hits) != 1 or in_other_group:
        raise ValueError(f'{tag}: expected exactly one signed {name}')
    row = hits[0]
    if row.get('urls', [])[:1] != [f'{PRIMARY}/{tag}/{name}']:
        raise ValueError(f'{tag}/{name}: signed first URL must be our GitHub Release asset')
    if (type(row['size']) is not int or not 0 < row['size'] <= limit
            or not re.fullmatch(r'[0-9a-f]{64}', row['sha256'])):
        raise ValueError(f'{tag}/{name}: invalid signed size or SHA-256')
    return row


def fetch_asset(tag, row, folder, fetch):
    path = folder / row['name']
    fetch(tag, row['name'], path, row['size'])
    actual = release_manifest.entry(path)
    if actual != {key: row[key] for key in ('name', 'size', 'sha256')}:
        raise ValueError(f'{tag}/{path.name}: size or SHA-256 does not match signed manifest')
    return path


def unpack(archive, folder, selection, outer):
    recorded = set()
    size = 0
    expected = selection.directory
    with subprocess.Popen(['zstd', '-dc', '--', archive], stdout=subprocess.PIPE) as decoder:
        with tarfile.open(fileobj=decoder.stdout, mode='r|') as pack:
            for member in pack:
                name = member.name
                stage.check_path(name)
                if name.split('/', 1)[0] != expected or name in recorded or len(recorded) >= 50_000:
                    raise ValueError(f'{archive.name}: invalid or duplicate archive member {name!r}')
                recorded.add(name)
                path = folder / name
                if member.isdir():
                    path.mkdir(parents=True, exist_ok=True)
                elif member.isfile() and '/' in name and not member.issparse():
                    size += member.size
                    if member.size < 0 or size > MAX_UNPACKED:
                        raise ValueError(f'{archive.name}: unpacked pack exceeds the size limit')
                    path.parent.mkdir(parents=True, exist_ok=True)
                    with pack.extractfile(member) as source, path.open('xb') as dest:
                        shutil.copyfileobj(source, dest)
                else:
                    raise ValueError(f'{archive.name}: expected a regular file or directory: {name!r}')
        while decoder.stdout.read(65536):
            pass
        if decoder.wait():
            raise ValueError(f'{archive.name}: zstd decompression failed')
    directory = folder / expected
    inner = read_json(directory / 'manifest.json')
    if selection.guest is None:
        llvm, revision = outer['upstream']['llvm'], outer['upstream']['revision']
        if not release_manifest.LLVM_VERSION.fullmatch(llvm) or type(revision) is not int or revision < 1:
            raise ValueError(f'{selection.tag}: invalid signed LLVM version and revision')
        version = f'{llvm}-r{revision}'
        if inner.get('llvm') != llvm:
            raise ValueError(f'{selection.tag}: wrong LLVM version in inner manifest')
    else:
        version = selection.version
    if (inner.get('target'), inner.get('version'), inner.get('guest')) != (TARGET, version, selection.guest):
        raise ValueError(f'{selection.tag}: mismatched inner pack manifest')
    return directory


def fetch_inputs(root, tags, pin, fetch=download):
    expected = selections(tags)
    if not re.fullmatch(r'[0-9a-fA-F]{64}', pin):
        raise ValueError('MANIFEST_PUBLIC_KEY_HEX must be a pinned Ed25519 public key')
    inputs = {}
    for label, selection in expected.items():
        folder = root / selection.tag
        folder.mkdir()
        manifest = get_manifest(selection, folder, pin, fetch)
        if label == 'cli':
            cli = manifest
        if selection.component == 'runtime':
            verify_abi(cli, manifest, selection.tag)
        row = asset_row(manifest, selection.asset, 'assets', selection.tag, MAX_ASSET)
        if selection.component in ('cli-wasi', 'runtime') and (row.get('target') != TARGET or 'host' in row):
            raise ValueError(f'{selection.tag}: expected a signed {TARGET} asset')
        asset = fetch_asset(selection.tag, row, folder, fetch)
        if label == 'cli':
            stage.verify_wasm(asset)
            inputs['notice'] = fetch_asset(selection.tag, asset_row(manifest, NOTICE, 'sidecars', selection.tag,
                                                                   2 * 1024**2), folder, fetch)
        inputs[label] = unpack(asset, folder, selection, manifest) if selection.directory else asset
    return inputs


def regular_files(root):
    if root.is_symlink() or not root.is_dir():
        raise ValueError('expected a real staged site directory')
    for path in sorted(root.iterdir()):
        stage.check_path(path.name)
        if path.is_symlink():
            raise ValueError(f'{path}: expected a regular file or directory, not a link')
        if path.is_dir():
            yield from regular_files(path)
        elif path.is_file():
            yield path
        else:
            raise ValueError(f'{path}: expected a regular file or directory')


def site_files(site):
    return {path.relative_to(site).as_posix(): path for path in regular_files(site)}


def site_metadata(paths, tag, tags):
    version = tag_version(tag, COMPONENT)
    selections(tags)
    required = set(REQUIRED)
    optional_prefix = f'packs/{stage.N64_TRANSFER_PAK}/'
    if N64_TRANSFER_PAK in tags:
        required.add(optional_prefix + 'manifest.json')
    elif any(name.startswith(optional_prefix) for name in paths):
        raise ValueError(f'unexpected staged pack {stage.N64_TRANSFER_PAK} without a release tag')
    if missing := required - paths.keys():
        raise ValueError(f'staged site is missing {", ".join(sorted(missing))}')
    assets = []
    for name in sorted(paths.keys() - METADATA):
        row = release_manifest.entry(paths[name])
        assets.append(dict(row, name=name))
    manifest = {'schema': 1, 'component': COMPONENT, 'tag': tag, 'version': version,
                'components': dict(sorted(tags.items())), 'assets': assets}
    return release_manifest.metadata(manifest)


def seal(site, tag, tags):
    paths = site_files(site)
    if METADATA & paths.keys():
        raise ValueError('staged site already has release metadata')
    for name, data in site_metadata(paths, tag, tags).items():
        with (site / name).open('xb') as dest:
            dest.write(data)


def verify(site, tag, pin=None):
    paths = site_files(site)
    manifest = paths['manifest.json']
    signature = paths.get('manifest.json.sig')
    if pin is not None:
        if signature is None:
            raise ValueError('missing staged site signature')
        release_manifest.verify_signature(manifest, signature, pin)
    elif signature is not None:
        raise ValueError('unexpected signature before signing the staged site')
    expected = site_metadata(paths, tag, read_json(manifest)['components'])
    for name, data in expected.items():
        with paths[name].open('rb') as stream:
            if stream.read(len(data) + 1) != data:
                raise ValueError(f'{name} does not match the staged site and release tag')


def stage_site(site, pkg, tag, tags, pin, fetch=download):
    tag_version(tag, COMPONENT)
    with tempfile.TemporaryDirectory() as work:
        inputs = fetch_inputs(Path(work), tags, pin, fetch)
        stage.stage(SimpleNamespace(site=site, pkg=pkg, cli=inputs['cli'], runtime_gb=inputs['gb'],
                                    runtime_gba=inputs['gba'], runtime_n64=inputs['n64'],
                                    runtime_nds=inputs['nds'], runtime_sms=inputs['sms'], runtime_library=inputs['linux'],
                                    runtime_n64_transfer_pak=inputs.get(N64_TRANSFER_PAK),
                                    toolchain=inputs['toolchain']))
        stage.copy(inputs['notice'], site / 'packs' / NOTICE)
    seal(site, tag, tags)


def public_headers(url):
    request = Request(url, headers={'Cache-Control': 'no-cache'}, method='HEAD')
    with urlopen(request, timeout=15) as response:
        if response.status != 200 or response.url != url:
            raise ValueError(f'expected HTTP 200 without redirect for {url}')
        return response.headers


def check_headers(site, tag, base, get=public_headers):
    tag_version(tag, COMPONENT)
    base = public_base(base)
    mimes = {'.html': {'text/html'}, '.js': {'text/javascript', 'application/javascript'},
             '.wasm': {'application/wasm'}}
    for path in regular_files(site):
        if path.suffix not in mimes:
            continue
        name = path.relative_to(site).as_posix()
        headers = get(f'{base}/{tag}/{quote(name)}')
        if headers.get('Content-Type', '').partition(';')[0] not in mimes[path.suffix]:
            raise ValueError(f'{name}: wrong Content-Type from the public browser origin')
        for field, value in (('Cross-Origin-Opener-Policy', 'same-origin'),
                             ('Cross-Origin-Embedder-Policy', 'require-corp')):
            if headers.get(field) != value:
                raise ValueError(f'{name}: expected {field}: {value} from the public browser origin')
    return f'{base}/{tag}/index.html'


def bindgen_version():
    lock = tomllib.loads((ROOT / 'launcher/Cargo.lock').read_text())
    versions = [row['version'] for row in lock['package'] if row['name'] == 'wasm-bindgen']
    if len(versions) != 1 or not re.fullmatch(release_manifest.SEMVER, versions[0]):
        raise ValueError('launcher/Cargo.lock must select exactly one wasm-bindgen version')
    return versions[0]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest='command', required=True)
    commands.add_parser('bindgen-version')
    commands.add_parser('version').add_argument('tag')
    for name in ('stage', 'verify', 'headers'):
        command = commands.add_parser(name)
        command.add_argument('tag')
        command.add_argument('site', type=Path)
    build = commands.choices['stage']
    build.add_argument('--pkg', required=True, type=Path)
    for name in ('cli', *PACKS):
        build.add_argument(f'--{name}-tag', required=True)
    build.add_argument(f'--{N64_TRANSFER_PAK}-tag')
    commands.choices['verify'].add_argument('--signed', action='store_true')
    args = parser.parse_args()
    try:
        if args.command == 'bindgen-version':
            print(bindgen_version())
        elif args.command == 'version':
            print(tag_version(args.tag, COMPONENT))
        elif args.command == 'stage':
            tags = {name: getattr(args, f'{name}_tag') for name in ('cli', *PACKS)}
            if args.n64_transfer_pak_tag is not None:
                tags[N64_TRANSFER_PAK] = args.n64_transfer_pak_tag
            stage_site(args.site, args.pkg, args.tag, tags, os.environ['MANIFEST_PUBLIC_KEY_HEX'])
        elif args.command == 'verify':
            verify(args.site, args.tag, os.environ['MANIFEST_PUBLIC_KEY_HEX'] if args.signed else None)
        else:
            print(check_headers(args.site, args.tag, os.environ['MIRROR_BASE']))
    except (KeyError, OSError, TypeError, ValueError, tarfile.TarError, subprocess.CalledProcessError) as error:
        parser.exit(1, f'browser release blocked: {error}\n')


if __name__ == '__main__':
    main()
