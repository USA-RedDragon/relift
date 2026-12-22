"""Offline release boundary tests; never call a publishing tool."""
import hashlib
import io
from pathlib import Path
import plistlib
import stat
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
import zipfile

import release


def windows_image(machine, *, flags=0x22, magic=0x20b):
    # DOS stub, PE signature, COFF header and PE32+ optional header.
    dos = struct.pack('<2s58xI64x', b'MZ', 128)
    coff = struct.pack('<H14xHH', machine, 240, flags)
    return dos + b'PE\0\0' + coff + struct.pack('<H238x', magic)


def macos_image(cpu, *, magic=0xfeedfacf, kind=2):
    # Little-endian mach_header_64, MH_EXECUTE.
    return struct.pack('<8I', magic, cpu, 0, kind, 0, 0, 0, 0)


MAC_EXE = 'MacOS/relift-launcher'
MAC_PLIST = 'Info.plist'
VERSION = '2.13.42'


def macos_plist():
    return dict(CFBundleIdentifier='dev.relift.Launcher', CFBundleName='relift',
                CFBundleExecutable='relift-launcher', CFBundlePackageType='APPL',
                CFBundleVersion=VERSION, CFBundleShortVersionString=VERSION)


def macos_zip(*images, replace=None, extra=(), modes=None):
    members = [(MAC_EXE, image) for image in images]
    members.append((MAC_PLIST, plistlib.dumps(macos_plist())))
    licenses = Path(__file__).with_name('licenses')
    members.extend(('Resources/licenses/' + p.relative_to(licenses).as_posix(), p.read_bytes())
                   for p in licenses.rglob('*') if p.is_file())
    # A signed bundle also carries codesign metadata outside the license tree.
    members.append(('_CodeSignature/CodeResources', b'fixture'))
    members.extend(extra)
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, 'w') as archive:
        for name, data in members:
            data = (replace or {}).get(name, data)
            if data is None:
                continue
            entry = zipfile.ZipInfo('relift.app/Contents/' + name)
            entry.create_system = 3
            mode = stat.S_IFREG | (0o755 if name == MAC_EXE else 0o644)
            entry.external_attr = (modes or {}).get(name, mode) << 16
            archive.writestr(entry, data, compress_type=zipfile.ZIP_DEFLATED)
    return buf.getvalue()


class ReleaseTests(unittest.TestCase):
    def test_launcher_version_comes_from_the_tag(self):
        for version in ('0.0.0', '1.8.7', '2.13.42', '2099.999.999'):
            self.assertEqual(release.validate('launcher-v' + version), version)
        for invalid in ['v0.0.0', 'runtime-v0.0.0', 'cli-v0.0.0', 'launcher-v0.0.00',
                        'launcher-v1.2', 'launcher-v1.2.3-rc1', 'launcher-v1.2.3+local',
                        'launcher-v1.2.3\n', 'launcher-v2100.0.0', 'launcher-v1.1000.0',
                        'launcher-v1.2.1000', 'launcher-v01.2.3', 'launcher-v1.02.3']:
            with self.assertRaises(ValueError, msg=invalid):
                release.validate(invalid)

    def test_android_icon_uses_the_launcher_mark(self):
        import xml.etree.ElementTree as xml

        root = Path(__file__).resolve().parent
        android = '{http://schemas.android.com/apk/res/android}'
        app = xml.parse(root / 'android/AndroidManifest.xml').find('application')
        icon = app.get(android + 'icon')
        self.assertEqual(icon, '@mipmap/launcher')
        self.assertEqual(app.get(android + 'roundIcon'), icon)
        res = root / 'android/res'
        adaptive = xml.parse(res / 'mipmap-anydpi/launcher.xml').getroot()
        self.assertEqual(adaptive.tag, 'adaptive-icon')
        self.assertEqual(adaptive.find('foreground').get(android + 'drawable'), '@drawable/mark')
        mark = xml.parse(res / 'drawable/mark.xml')
        source = xml.parse(root / 'assets/dev.relift.Launcher.svg')
        self.assertEqual([(p.get(android + 'fillColor'), p.get(android + 'pathData'))
                          for p in mark.iter('path')],
                         [(p.get('fill'), p.get('d')) for p in source.findall('{*}path')])

    def test_android_uses_platform_https_and_explicit_installer(self):
        root = Path(__file__).resolve().parent
        activity = (root / 'android/Launcher.java').read_text()
        self.assertIn('HttpsURLConnection', activity)
        self.assertIn('FLAG_GRANT_READ_URI_PERMISSION', activity)
        self.assertIn('Intent.ACTION_INSTALL_PACKAGE', activity)
        self.assertIn('MATCH_SYSTEM_ONLY', activity)
        self.assertIn('HTTP_PARTIAL', activity)
        self.assertIn('getPackageArchiveInfo', activity)
        self.assertIn('getLongVersionCode()', activity)
        self.assertIn('getApkContentsSigners()', activity)
        self.assertIn('getPackageName().equals', activity)
        self.assertIn('android::open', (root / 'src/downloads.rs').read_text())
        self.assertIn('android::open', (root / 'src/releases.rs').read_text())
        self.assertIn('android::install()', (root / 'src/upgrade/replace.rs').read_text())
        self.assertIn('KEYCODE_BUTTON_A', activity)
        self.assertIn('AXIS_HAT_X', activity)

    def test_dispatch_never_creates_a_release(self):
        workflow = (Path(__file__).resolve().parents[1] / '.github/workflows/launcher.yaml').read_text()
        self.assertIn('tags: ["launcher-v*"]', workflow)
        draft = workflow.split('  draft:\n', 1)[1]
        self.assertIn("if: github.event_name == 'push'", draft)
        self.assertIn('--draft --verify-tag --latest=false', draft)
        self.assertNotIn('cargo ', draft)
        self.assertEqual(workflow.count('contents: write'), 1)
        self.assertNotIn('git tag ', workflow)
        for name in release.ARTIFACTS:
            self.assertIn(name, workflow)

    def test_draft_and_r2_use_the_same_signed_native_file_set(self):
        workflow = (Path(__file__).resolve().parents[1] / '.github/workflows/launcher.yaml').read_text()
        self.assertIn('types: [published]', workflow)
        draft, mirror = workflow.split('  draft:\n', 1)[1].split('  mirror:\n', 1)
        self.assertIn('--draft --verify-tag --latest=false', draft)
        operations = ('--manifest dist', 'release-extras.sh sign dist', '--verify-manifest dist',
                      'keyguard.sh dist', 'gh release create')
        positions = [draft.index(operation) for operation in operations]
        self.assertEqual(positions, sorted(positions))
        self.assertIn('manifest.json manifest.json.sig SHA256SUMS', draft)
        self.assertIn("if: github.event_name == 'release'", mirror)
        self.assertIn('gh release download', mirror)
        self.assertLess(mirror.index('--verify-manifest dist'), mirror.index('release-extras.sh upload'))
        self.assertNotIn('MANIFEST_SIGNING_KEY', mirror)

    def test_signed_native_metadata_refuses_mutated_package_and_sums(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            dist = root / 'dist'
            dist.mkdir()
            for name in release.RELEASE_FILES:
                (dist / name).write_bytes(name.encode())
            assets = sorted(release.RELEASE_FILES)
            sums = ''.join(f'{hashlib.sha256(name.encode()).hexdigest()}  {name}\n' for name in assets)
            (dist / 'SHA256SUMS').write_text(sums)
            tag = 'launcher-v' + VERSION
            base = 'https://github.com/USA-RedDragon/relift/releases/download'
            mirror = 'https://mirror.invalid'
            release.write_manifest(tag, dist, base, mirror)
            key = root / 'fixture.pem'
            subprocess.run(['openssl', 'genpkey', '-algorithm', 'ED25519', '-out', key], check=True)
            pin = subprocess.check_output(['openssl', 'pkey', '-in', key, '-pubout', '-outform', 'DER'])[-32:].hex()
            subprocess.run(['openssl', 'pkeyutl', '-sign', '-inkey', key, '-rawin', '-in', dist / 'manifest.json',
                            '-out', dist / 'manifest.json.sig'], check=True)
            release.verify_manifest(tag, dist, base, mirror, pin)
            for name in (assets[0], 'SHA256SUMS', 'manifest.json', 'manifest.json.sig'):
                path = dist / name
                original = path.read_bytes()
                path.write_bytes(original + b'changed')
                with self.subTest(name=name), self.assertRaisesRegex(ValueError, 'does not match|invalid manifest signature'):
                    release.verify_manifest(tag, dist, base, mirror, pin)
                path.write_bytes(original)
            (dist / 'unlisted').write_bytes(b'unlisted')
            with self.assertRaisesRegex(ValueError, 'Expected only'):
                release.verify_manifest(tag, dist, base, mirror, pin)

    def test_android_update_codes_increase(self):
        self.assertTrue(hasattr(release, 'version_code'))
        codes = [release.version_code(v) for v in ('0.0.0', '0.0.1', '0.0.999', '0.1.0', '1.0.0')]
        self.assertGreater(codes[0], 0)
        self.assertEqual(codes, sorted(set(codes)))
        for version in ('0.0.1000', '0.1000.0', '2100.0.0'):
            with self.assertRaises(ValueError):
                release.version_code(version)

    def test_desktop_pairs_android_and_ios_link_job(self):
        workflow = (Path(__file__).resolve().parents[1] / '.github/workflows/launcher.yaml').read_text()
        for host, suffix in [('linux', 'AppImage'), ('windows', 'exe'), ('macos', 'app.zip')]:
            for arch in ('x64', 'arm64'):
                self.assertIn(f'relift-launcher-{host}-{arch}.{suffix}', release.ARTIFACTS)
        self.assertIn('relift-launcher-android-arm64.apk', release.ARTIFACTS)
        self.assertIn('aarch64-apple-ios', workflow)
        self.assertIn('rust-cross@sha256:', workflow)
        self.assertIn('aarch64-linux-android', workflow)
        self.assertEqual(workflow.count('runs-on:'), workflow.count('timeout-minutes: 15'))

    def assert_windows_rejected(self, arch, data):
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            name = f'relift-launcher-windows-{arch}.exe'
            (root / name).write_bytes(data)
            with self.assertRaisesRegex(ValueError, name):
                release.seal(root, VERSION, (name,))
            self.assertFalse((root / 'SHA256SUMS').exists())

    def test_swapped_windows_architectures_do_not_seal(self):
        self.assert_windows_rejected('x64', windows_image(0xaa64))
        self.assert_windows_rejected('arm64', windows_image(0x8664))

    def test_invalid_windows_headers_do_not_seal(self):
        image = windows_image(0x8664)
        for case, data in {
            'bad DOS signature': b'XX' + image[2:],
            'bad PE signature': image.replace(b'PE', b'XX'),
            'truncated COFF header': image[:134],
            'DLL': windows_image(0x8664, flags=0x2022),
            'not executable': windows_image(0x8664, flags=0x20),
            'PE32': windows_image(0x8664, magic=0x10b),
            'truncated optional header': image[:-1],
            'magic only': image[:148] + b'\x02\0' + image[150:154],
        }.items():
            with self.subTest(case=case):
                self.assert_windows_rejected('x64', data)

    def test_swapped_macos_architectures_do_not_seal(self):
        for arch, cpu in [('x64', 0x0100000c), ('arm64', 0x01000007)]:
            with self.subTest(arch=arch), TemporaryDirectory() as tmp:
                root = Path(tmp)
                name = f'relift-launcher-macos-{arch}.app.zip'
                (root / name).write_bytes(macos_zip(macos_image(cpu)))
                with self.assertRaisesRegex(ValueError, name + ': expected Mach-O CPU'):
                    release.seal(root, VERSION, (name,))
                self.assertFalse((root / 'SHA256SUMS').exists())

    def test_invalid_macos_packages_do_not_seal(self):
        name = 'relift-launcher-macos-x64.app.zip'
        image = macos_image(0x01000007)
        with self.assertWarnsRegex(UserWarning, 'Duplicate name'):
            duplicate = macos_zip(macos_image(0x0100000c), image)
        for case, data in {
            'not a ZIP': b'not an archive',
            'missing launcher': macos_zip(),
            'duplicate launcher': duplicate,
            'truncated header': macos_zip(image[:-1]),
            '32-bit Mach-O': macos_zip(macos_image(0x01000007, magic=0xfeedface)),
            'dylib': macos_zip(macos_image(0x01000007, kind=6)),
        }.items():
            with self.subTest(case=case), TemporaryDirectory() as tmp:
                root = Path(tmp)
                (root / name).write_bytes(data)
                with self.assertRaisesRegex(ValueError, name):
                    release.seal(root, VERSION, (name,))
                self.assertFalse((root / 'SHA256SUMS').exists())

    def assert_macos_rejected(self, reason, **changes):
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            name = 'relift-launcher-macos-x64.app.zip'
            (root / name).write_bytes(macos_zip(macos_image(0x01000007), **changes))
            with self.assertRaisesRegex(ValueError, reason):
                release.seal(root, VERSION, (name,))
            self.assertFalse((root / 'SHA256SUMS').exists())

    def test_macos_seal_requires_the_tag_version(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            name = 'relift-launcher-macos-x64.app.zip'
            (root / name).write_bytes(macos_zip(macos_image(0x01000007)))
            for version in ('1.8.7', VERSION):
                result = subprocess.run([sys.executable, '-IB', release.__file__, 'launcher-v' + version,
                                         '--seal', tmp, '--local', name], capture_output=True, text=True)
                self.assertEqual(result.returncode == 0, version == VERSION, result.stderr)
                self.assertEqual((root / 'SHA256SUMS').exists(), version == VERSION)

    def test_invalid_macos_plist_does_not_seal(self):
        fields = macos_plist()
        for field in fields:
            with self.subTest(field=field):
                bad = plistlib.dumps({**fields, field: 'wrong'})
                self.assert_macos_rejected(MAC_PLIST, replace={MAC_PLIST: bad})
        for data in (None, b'not a plist', b'<?xml version="1.0"?><plist>', plistlib.dumps([])):
            with self.subTest(data=data):
                self.assert_macos_rejected(MAC_PLIST, replace={MAC_PLIST: data})
        with self.assertWarnsRegex(UserWarning, 'Duplicate name'):
            self.assert_macos_rejected(MAC_PLIST, extra=[(MAC_PLIST, plistlib.dumps(fields))])

    def test_invalid_macos_modes_do_not_seal(self):
        for member, mode in [(MAC_EXE, stat.S_IFREG | 0o644), (MAC_EXE, 0o755),
                             (MAC_EXE, stat.S_IFLNK | 0o755), (MAC_EXE, stat.S_IFREG | 0o111),
                             (MAC_PLIST, stat.S_IFDIR | 0o755), (MAC_PLIST, stat.S_IFREG | 0o200)]:
            with self.subTest(member=member, mode=oct(mode)):
                self.assert_macos_rejected(member, modes={member: mode})

    def test_invalid_macos_notices_do_not_seal(self):
        licenses = Path(__file__).with_name('licenses')
        for source in licenses.rglob('*'):
            if not source.is_file():
                continue
            name = 'Resources/licenses/' + source.relative_to(licenses).as_posix()
            data = source.read_bytes()
            for replacement in (None, b'!' + data[1:]):
                with self.subTest(name=name, missing=replacement is None):
                    self.assert_macos_rejected(name, replace={name: replacement})
        name = 'Resources/licenses/manifest.json'
        with self.subTest(case='duplicate'), self.assertWarnsRegex(UserWarning, 'Duplicate name'):
            self.assert_macos_rejected(name, extra=[(name, (licenses / 'manifest.json').read_bytes())])
        with self.subTest(case='symlink'):
            self.assert_macos_rejected(name, modes={name: stat.S_IFLNK | 0o777})
        with self.subTest(case='extra'):
            self.assert_macos_rejected('Resources/licenses', extra=[('Resources/licenses/stale', b'old')])

    def test_corrupt_macos_executable_tail_does_not_seal(self):
        # Keep a valid header and compressed stream but make the ZIP CRC stale.
        data = macos_zip(macos_image(0x01000007) + b'x' * 8192)
        entry = data.index(b'PK\x01\x02')  # first central directory entry is the launcher
        crc = entry + 16
        broken = data[:crc] + bytes([data[crc] ^ 1]) + data[crc + 1:]
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            name = 'relift-launcher-macos-x64.app.zip'
            (root / name).write_bytes(broken)
            with self.assertRaisesRegex(ValueError, 'invalid macOS ZIP'):
                release.seal(root, VERSION, (name,))
            self.assertFalse((root / 'SHA256SUMS').exists())

    def test_wrong_appimage_notice_does_not_seal(self):
        notice = (Path(__file__).resolve().parents[1] /
                  'relift/licenses/appimage-runtime/appimage-runtime-NOTICES.txt').read_bytes()
        for name in release.NOTICE_SIDECARS:
            with self.subTest(name=name), TemporaryDirectory() as tmp:
                root = Path(tmp)
                image = name.removesuffix('.NOTICES.txt')
                (root / image).write_bytes(b'fixture')
                (root / name).write_bytes(b'!' + notice[1:])
                with self.assertRaisesRegex(ValueError, 'AppImage notice'):
                    release.seal(root, VERSION, (image, name))
                self.assertFalse((root / 'SHA256SUMS').exists())

    def test_checksum_only_exact_launchers(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            payloads = {name: name.encode() for name in release.RELEASE_FILES}
            for name in release.NOTICE_SIDECARS:
                payloads[name] = (Path(__file__).resolve().parents[1] /
                                  'relift/licenses/appimage-runtime/appimage-runtime-NOTICES.txt').read_bytes()
            payloads['relift-launcher-windows-x64.exe'] = windows_image(0x8664)
            payloads['relift-launcher-windows-arm64.exe'] = windows_image(0xaa64)
            payloads['relift-launcher-macos-x64.app.zip'] = macos_zip(macos_image(0x01000007))
            payloads['relift-launcher-macos-arm64.app.zip'] = macos_zip(macos_image(0x0100000c))
            for name, payload in payloads.items():
                (root / name).write_bytes(payload)
            bad = root / 'relift-linux-x64'
            bad.write_bytes(b'CLI')
            with self.assertRaises(ValueError):
                release.seal(root, VERSION)
            bad.unlink()
            release.seal(root, VERSION)
            sums = (root / 'SHA256SUMS').read_text().splitlines()
            self.assertEqual(sums, [hashlib.sha256(payloads[n]).hexdigest() + '  ' + n
                                    for n in sorted(release.RELEASE_FILES)])
            (root / 'SHA256SUMS').unlink()
            (root / release.ARTIFACTS[0]).unlink()
            with self.assertRaises(ValueError):
                release.seal(root, VERSION)


if __name__ == '__main__':
    unittest.main()