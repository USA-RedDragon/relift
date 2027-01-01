import io
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

TAG = 'launcher-web-v3.2.1'
TAGS = {'cli': 'cli-wasi-v4.3.2', 'gb': 'runtime-gb-v2.1.0', 'nds': 'runtime-nds-v2.1.1',
        'gba': 'runtime-gba-v3.0.0', 'n64': 'runtime-n64-v3.1.0', 'sms': 'runtime-sms-v3.3.0',
        'supervision': 'runtime-supervision-v3.4.0', 'linux': 'runtime-linux-v8.1.0', 'toolchain': 'toolchain-llvm-wasm-v1.0.1'}


class BrowserRelease(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.private = self.root / 'fixture.pem'
        subprocess.run(['openssl', 'genpkey', '-algorithm', 'Ed25519', '-out', self.private],
                       check=True, capture_output=True)
        public = subprocess.check_output(['openssl', 'pkey', '-in', self.private, '-pubout', '-outform', 'DER'])
        self.pin = public[-32:].hex()
        self.releases = self.root / 'github'
        self.releases.mkdir()
        self.requests = []
        self.fetch_dir = self.root / 'fetched'
        self.fetch_dir.mkdir()

    def sign(self, directory):
        subprocess.run(['openssl', 'pkeyutl', '-sign', '-inkey', self.private, '-rawin',
                        '-in', directory / 'manifest.json', '-out', directory / 'manifest.json.sig'], check=True)

    def fetch(self, tag, name, dest, limit):
        self.requests.append((tag, name))
        source = self.releases / tag / name
        if source.stat().st_size > limit:
            raise ValueError(f'over size limit: {tag}/{name}')
        shutil.copyfile(source, dest)

    def source_release(self, selection, abi=42, bad_member=None):
        import release

        folder = self.releases / selection.tag
        folder.mkdir()
        asset = folder / selection.asset
        if selection.directory:
            inner = {'target': 'wasm32-wasip1', 'version': selection.version}
            if selection.guest is not None:
                inner['guest'] = selection.guest
            else:
                inner.update(version='21.1.0-r9', llvm='21.1.0')
            archive = io.BytesIO()
            with tarfile.open(fileobj=archive, mode='w') as pack:
                data = json.dumps(inner).encode()
                member = tarfile.TarInfo(f'{selection.directory}/manifest.json')
                member.size = len(data)
                pack.addfile(member, io.BytesIO(data))
                if bad_member:
                    pack.addfile(bad_member)
            asset.write_bytes(subprocess.check_output(['zstd', '-q'], input=archive.getvalue()))
        else:
            asset.write_bytes(b'\0asm\1\0\0\0')
        row = release.release_manifest.entry(asset)
        row['target'] = 'wasm32-wasip1'
        row['urls'] = [f'{release.PRIMARY}/{selection.tag}/{selection.asset}']
        outer = {'schema': 1, 'component': selection.component, 'version': selection.version,
                 'tag': selection.tag, 'assets': [row]}
        if selection.release_guest is not None:
            outer['guest'] = selection.release_guest
        if selection.component != 'toolchain':
            outer.update(abi=abi, requires={'abi': {'min': abi, 'max': abi}})
        else:
            outer['upstream'] = {'llvm': '21.1.0', 'revision': 9}
        if selection.component == 'cli-wasi':
            notice = folder / 'relift-cli-LICENSE.txt'
            notice.write_text('Fixture license\n')
            sidecar = release.release_manifest.entry(notice)
            sidecar['urls'] = [f'{release.PRIMARY}/{selection.tag}/{notice.name}']
            outer['sidecars'] = [sidecar]
        (folder / 'manifest.json').write_text(json.dumps(outer))
        self.sign(folder)
        return folder

    def test_exact_tag_signed_inputs_and_cli_sidecar(self):
        import release

        expected = release.selections(TAGS)
        for selection in expected.values():
            self.source_release(selection)
        inputs = release.fetch_inputs(self.fetch_dir, TAGS, self.pin, self.fetch)
        self.assertEqual(inputs['cli'].read_bytes(), b'\0asm\1\0\0\0')
        self.assertEqual(inputs['notice'].read_text(), 'Fixture license\n')
        for name in ('gb', 'gba', 'n64', 'nds', 'sms', 'supervision', 'linux', 'toolchain'):
            self.assertTrue((inputs[name] / 'manifest.json').is_file())
        for guest in ('gba', 'n64', 'supervision'):
            self.assertIn(f'packs/runtime-{guest}/manifest.json', release.REQUIRED)
            self.assertEqual(expected[guest].guest, guest)
        self.assertEqual({tag for tag, _ in self.requests}, set(TAGS.values()))
        for selection in expected.values():
            self.assertIn((selection.tag, selection.asset), self.requests)

    def test_optional_transfer_pak_uses_separate_signed_n64_pin(self):
        import release

        tag = 'runtime-n64-v3.1.1'
        tags = dict(TAGS, **{'n64-transfer-pak': tag})
        for bad in (TAGS['n64'], 'main', 'runtime-gb-v3.1.1'):
            with self.subTest(bad=bad), self.assertRaisesRegex(ValueError, 'release tag|distinct'):
                release.fetch_inputs(self.fetch_dir, dict(TAGS, **{'n64-transfer-pak': bad}), self.pin, self.fetch)
        self.assertEqual(self.requests, [])
        expected = release.selections(tags)
        optional = expected['n64-transfer-pak']
        self.assertEqual((optional.tag, optional.version, optional.asset, optional.release_guest, optional.guest),
                         (tag, '3.1.1', 'runtime-n64-wasm32.tar.zst', 'n64', 'n64'))
        for selection in expected.values():
            self.source_release(selection)
        inputs = release.fetch_inputs(self.fetch_dir, tags, self.pin, self.fetch)
        self.assertEqual(inputs['n64-transfer-pak'].parent.name, tag)
        self.assertEqual(inputs['n64'].parent.name, TAGS['n64'])
        self.assertIn((tag, 'manifest.json.sig'), self.requests)
        self.assertIn((tag, optional.asset), self.requests)

    def test_transfer_pak_slot_is_bound_to_the_site_component_list(self):
        import release

        site = self.fixture_site()
        tags = dict(TAGS, **{'n64-transfer-pak': 'runtime-n64-v3.1.1'})
        optional = site / 'packs/runtime-n64-transfer-pak/manifest.json'
        with self.assertRaisesRegex(ValueError, 'staged site is missing.*runtime-n64-transfer-pak'):
            release.seal(site, TAG, tags)
        optional.parent.mkdir()
        optional.write_text('variant manifest')
        with self.assertRaisesRegex(ValueError, 'unexpected.*runtime-n64-transfer-pak'):
            release.seal(site, TAG, TAGS)
        release.seal(site, TAG, tags)
        self.sign(site)
        release.verify(site, TAG, self.pin)
        self.assertEqual(json.loads((site / 'manifest.json').read_text())['components'], tags)

    def test_wrong_tag_fails_before_network(self):
        import release

        for tag in ('main', 'runtime-nds-v2.1.0', 'runtime-gb-v02.1.0', 'runtime-gb-v2.1.0\n'):
            with self.subTest(tag=tag), self.assertRaisesRegex(ValueError, 'invalid gb release tag'):
                release.fetch_inputs(self.fetch_dir, dict(TAGS, gb=tag), self.pin, self.fetch)
        self.assertEqual(self.requests, [])

    def test_unverified_manifest_never_fetches_payload(self):
        import release

        selection = release.selections(TAGS)['cli']
        folder = self.source_release(selection)
        (folder / 'manifest.json').write_text('{}')
        with self.assertRaisesRegex(ValueError, 'signature'):
            release.fetch_inputs(self.fetch_dir, TAGS, self.pin, self.fetch)
        self.assertEqual(self.requests, [(TAGS['cli'], 'manifest.json'), (TAGS['cli'], 'manifest.json.sig')])

    def test_wrong_signed_asset_identity_is_not_fetched(self):
        import release

        selection = release.selections(TAGS)['cli']
        folder = self.source_release(selection)
        path = folder / 'manifest.json'
        content = json.loads(path.read_text())
        content['assets'][0]['urls'][0] = f'https://example.com/{selection.asset}'
        path.write_text(json.dumps(content))
        self.sign(folder)
        with self.assertRaisesRegex(ValueError, 'GitHub'):
            release.fetch_inputs(self.fetch_dir, TAGS, self.pin, self.fetch)
        self.assertNotIn((selection.tag, selection.asset), self.requests)

    def test_archive_is_verified_before_extraction(self):
        import release

        expected = release.selections(TAGS)
        self.source_release(expected['cli'])
        selection = expected['gb']
        folder = self.source_release(selection)
        with (folder / selection.asset).open('ab') as archive:
            archive.write(b'changed')
        with self.assertRaisesRegex(ValueError, 'size|SHA-256'):
            release.fetch_inputs(self.fetch_dir, TAGS, self.pin, self.fetch)
        self.assertFalse((self.fetch_dir / selection.tag / selection.directory).exists())

    def test_archive_digest_is_checked_even_when_size_matches(self):
        import release

        expected = release.selections(TAGS)
        self.source_release(expected['cli'])
        selection = expected['gb']
        folder = self.source_release(selection)
        path = folder / selection.asset
        original = path.read_bytes()
        path.write_bytes(bytes([original[0] ^ 1]) + original[1:])
        with self.assertRaisesRegex(ValueError, 'size or SHA-256 does not match signed manifest'):
            release.fetch_inputs(self.fetch_dir, TAGS, self.pin, self.fetch)
        self.assertFalse((self.fetch_dir / selection.tag / selection.directory).exists())

    def test_incompatible_runtime_stops_before_downloading_archive(self):
        import release

        expected = release.selections(TAGS)
        self.source_release(expected['cli'])
        selection = expected['gb']
        self.source_release(selection, abi=41)
        with self.assertRaisesRegex(ValueError, 'ABI'):
            release.fetch_inputs(self.fetch_dir, TAGS, self.pin, self.fetch)
        self.assertNotIn((selection.tag, selection.asset), self.requests)

    def test_validly_signed_archive_cannot_use_symlinks(self):
        import release

        expected = release.selections(TAGS)
        self.source_release(expected['cli'])
        selection = expected['gb']
        member = tarfile.TarInfo(f'{selection.directory}/link')
        member.type = tarfile.SYMTYPE
        member.linkname = '../outside'
        self.source_release(selection, bad_member=member)
        with self.assertRaisesRegex(ValueError, 'regular file or directory'):
            release.fetch_inputs(self.fetch_dir, TAGS, self.pin, self.fetch)
        self.assertFalse((self.fetch_dir / selection.tag / selection.directory / 'link').is_symlink())

    def fixture_site(self):
        import release

        site = self.root / 'site'
        site.mkdir()
        for name in release.REQUIRED:
            file = site / name
            file.parent.mkdir(exist_ok=True, parents=True)
            file.write_bytes(f'{name}\n'.encode())
        return site

    def test_seal_binds_every_nested_byte_and_checksums(self):
        import release

        site = self.fixture_site()
        extra = site / 'packs/toolchain/nested.wasm'
        extra.write_bytes(b'fixture data\n')
        release.seal(site, TAG, TAGS)
        self.sign(site)
        release.verify(site, TAG, self.pin)
        manifest = json.loads((site / 'manifest.json').read_text())
        actual = {row['name'] for row in manifest['assets']}
        self.assertEqual(actual, set(release.REQUIRED) | {'packs/toolchain/nested.wasm'})
        self.assertEqual(manifest['version'], '3.2.1')
        self.assertEqual(manifest['components'], TAGS)
        self.assertIn('  packs/toolchain/nested.wasm\n', (site / 'SHA256SUMS').read_text())
        extra.write_bytes(b'tampered data\n')
        with self.assertRaisesRegex(ValueError, 'staged site'):
            release.verify(site, TAG, self.pin)

    def test_seal_refuses_symlinks_and_missing_offline_worker(self):
        import release

        site = self.fixture_site()
        worker = site / 'sw.js'
        worker.unlink()
        with self.assertRaisesRegex(ValueError, 'sw.js'):
            release.seal(site, TAG, TAGS)
        worker.symlink_to('index.html')
        with self.assertRaisesRegex(ValueError, 'regular file'):
            release.seal(site, TAG, TAGS)

    def test_unsigned_verification_refuses_link_before_parsing_manifest(self):
        import release

        site = self.fixture_site()
        invalid = self.root / 'invalid-manifest.json'
        invalid.write_bytes(b'{')
        (site / 'manifest.json').symlink_to(invalid)
        with self.assertRaisesRegex(ValueError, 'regular file'):
            release.verify(site, TAG)

    def test_deployed_site_requires_isolation_and_correct_mime(self):
        import release

        site = self.fixture_site()
        base = 'https://browser.example.test/prefix/'
        def headers(url):
            mime = {'html': 'text/html', 'wasm': 'application/wasm', 'js': 'text/javascript'}[url.rsplit('.', 1)[-1]]
            return {'Content-Type': mime, 'Cross-Origin-Opener-Policy': 'same-origin',
                    'Cross-Origin-Embedder-Policy': 'require-corp'}
        self.assertEqual(release.check_headers(site, TAG, base, headers), f'{base}{TAG}/index.html')
        for key, payload in (('Cross-Origin-Opener-Policy', 'unsafe-none'),
                             ('Cross-Origin-Embedder-Policy', 'unsafe-none'),
                             ('Content-Type', 'application/octet-stream')):
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, key):
                release.check_headers(site, TAG, base, lambda url: dict(headers(url), **{key: payload}))

    def test_r2_pwa_starts_at_the_published_object(self):
        import release

        pwa = json.loads((release.stage.WEB / 'manifest.webmanifest').read_text())
        self.assertEqual(pwa['start_url'], './index.html')


if __name__ == '__main__':
    unittest.main()
