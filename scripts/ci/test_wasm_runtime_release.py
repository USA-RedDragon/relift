"""Exercise the browser pack release, substituting only the build tools and notices."""
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest
import unittest.mock

CI = Path(__file__).resolve().parent
ROOT = CI.parents[1]


def cli_array(source, marker):
    body = source.split(marker, 1)[1].split(']', 1)[0]
    return re.findall(r'"([^"]+)"', body)


class RuntimeRelease(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.ci = self.root / 'scripts/ci'
        self.ci.mkdir(parents=True)
        for name in ('release-components.sh', 'release_manifest.py', 'wasm-runtime-pack.py', 'check_wasm_archive.py',
                     'check_gb_device_symbols.py'):
            shutil.copyfile(CI / name, self.ci / name)
        (self.ci.parent / 'stage-runtime-notices.sh').write_text(
            'mkdir -p "$1"; echo notice > "$1/runtime-NOTICES"\n')
        (self.ci / 'gb-device-notices.py').write_text(
            'from pathlib import Path\nimport sys\n'
            'Path(sys.argv[2]).write_text("notice\\ndevices " + sys.argv[1] + "\\n")\n')
        self.runtime = self.root / 'runtime'
        host = self.runtime / 'host/wasm'
        host.mkdir(parents=True)
        for name in ('console-sources.txt', 'console-gb-sources.txt', 'nds-sources.txt', 'sms-sources.txt'):
            shutil.copyfile(ROOT / 'runtime/host/wasm' / name, host / name)
        abi = self.runtime / 'core/include/relift/abi_core.h'
        abi.parent.mkdir(parents=True)
        abi.write_text('#define RL_ABI_VERSION 4u\n')
        self.tool('zig', '''
case $1 in
  cc) echo "$*" >> "$PWD/commands"; while [ "$1" != -o ]; do shift; done; : > "$2" ;;
  ar) echo archive > "$3" ;;
  *) exit 1 ;;
esac
''')
        self.tool('cargo', 'exit 1\n')
        self.tool('llvm-strip', 'exit 0\n')
        self.tool('llvm-nm', 'echo 00000000 T rlgbd_new_with\n')
        env = unittest.mock.patch.dict(os.environ, LLVM_NM=str(self.root / 'llvm-nm'))
        env.start()
        self.addCleanup(env.stop)

    def tool(self, name, script):
        path = self.root / name
        path.write_text('#!/bin/sh\nset -eu\n' + script)
        path.chmod(0o755)

    def release(self, guest, pack_guest=None, *, configured_strip=True, options=()):
        pack_guest = pack_guest or guest
        out = self.root / 'out'
        out.mkdir()
        (out / 'manifest.json').write_text('{"targets":["linux-x64"]}')
        (out / f'runtime-{guest}.tar.zst').write_bytes(b'source')
        env = dict(os.environ, PATH=f'{self.root}:{os.environ["PATH"]}', RUNNER_TEMP=str(self.root),
                   LLVM_STRIP=str(self.root / 'llvm-strip'))
        if not configured_strip:
            env.pop('LLVM_STRIP')
        subprocess.run(['bash', self.ci / 'release-components.sh', 'runtime-wasm',
                        f'runtime-{guest}-v1.2.3-vendor.1', out, *options], cwd=self.root, env=env, check=True)
        release = json.loads((out / 'manifest.json').read_text())
        self.assertEqual(release['targets'], ['linux-x64'])
        archive = f'runtime-{guest}-wasm32.tar.zst'
        assets = {a['name']: a for a in release['assets']}
        self.assertEqual(assets[archive]['target'], 'wasm32-wasip1')
        pack = json.loads(subprocess.check_output(['tar', '--zstd', '-xOf', out / archive,
                                                  f'relift-runtime-{pack_guest}-wasm32/manifest.json']))
        self.assertEqual(pack['guest'], pack_guest)
        self.assertEqual(pack['version'], '1.2.3-vendor.1')
        self.assertEqual(pack['target'], 'wasm32-wasip1')
        paths = {entry['path'] for entry in pack['files']}
        if pack_guest != 'library':
            self.assertIn(pack['runtime'], paths)
        self.assertIn('licenses/runtime-NOTICES', paths)
        return pack

    def test_linux_stages_header_only_library_pack_without_cargo_or_zig(self):
        self.tool('zig', 'exit 1\n')
        for rel in ['core/embed/checked.h', 'cpus/arm64/embed/regs.h', 'guests/linux/embed/hooks.h']:
            path = self.runtime / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text('/* fixture header */\n')
        pack = self.release('linux', 'library')
        self.assertNotIn('runtime', pack)
        self.assertNotIn('devices', pack)
        self.assertEqual(pack['link_libs'], [])
        self.assertEqual({file['path'] for file in pack['files']}, {
            'include/core/include/relift/abi_core.h', 'include/core/embed/checked.h',
            'include/cpus/arm64/embed/regs.h', 'include/guests/linux/embed/hooks.h',
            'licenses/runtime-NOTICES',
        })

    def test_native_gb_archive_contains_target_specific_devices(self):
        shutil.copyfile(ROOT / 'LICENSE', self.root / 'LICENSE')
        shutil.copytree(ROOT / 'guests/gb/devices', self.root / 'guests/gb/devices')
        (self.runtime / 'core/core.h').touch()
        (self.runtime / 'guests/gb').mkdir(parents=True)
        (self.runtime / 'guests/gb/bus.c').touch()
        subprocess.run(['git', 'init', '-q'], cwd=self.root, check=True)
        subprocess.run(['git', 'add', 'runtime'], cwd=self.root, check=True)
        self.tool('cargo', '''
while [ "$1" != --target ]; do shift; done
lib=$CARGO_TARGET_DIR/$2/release
mkdir -p "$lib"
echo "$2" > "$lib/librelift_gb_devices.a"
''')
        out = self.root / 'out'
        env = dict(os.environ, PATH=f'{self.root}:{os.environ["PATH"]}',
                   RUNNER_TEMP=str(self.root))
        subprocess.run(['bash', self.ci / 'release-components.sh', 'runtime',
                        'runtime-gb-v1.2.3', out], cwd=self.root, env=env, check=True)
        triples = {
            'linux-x64': 'x86_64-unknown-linux-gnu', 'linux-arm64': 'aarch64-unknown-linux-gnu',
            'windows-x64': 'x86_64-pc-windows-gnullvm', 'windows-arm64': 'aarch64-pc-windows-gnullvm',
            'macos-x64': 'x86_64-apple-darwin', 'macos-arm64': 'aarch64-apple-darwin',
            'android-arm64': 'aarch64-linux-android', 'android-x64': 'x86_64-linux-android',
            'ios-arm64': 'aarch64-apple-ios', 'ios-sim-arm64': 'aarch64-apple-ios-sim',
        }
        manifest = json.loads((out / 'manifest.json').read_text())
        self.assertEqual(len(manifest['assets']), len(triples))
        for asset in manifest['assets']:
            target = asset['target']
            self.assertEqual(asset['name'], f'runtime-gb-{target}.tar.zst')
            archive = out / asset['name']
            triple = triples.pop(target)
            path = f'runtime/lib/{triple}/librelift_gb_devices.a'
            members = subprocess.check_output(['tar', '--zstd', '-tf', archive], text=True).splitlines()
            self.assertEqual([p for p in members if p.endswith('.a')], [path])
            self.assertEqual(subprocess.check_output(['tar', '--zstd', '-xOf', archive, path]),
                             f'{triple}\n'.encode())
            self.assertEqual(subprocess.check_output(['tar', '--zstd', '-xOf', archive,
                                                      'runtime/lib/runtime-NOTICES']),
                             f'notice\ndevices {triple}\n'.encode())

    def browser_rustflags(self):
        self.tool('cargo', '''
lib=$CARGO_TARGET_DIR/wasm32-wasip1/release
mkdir -p "$lib"
printf '%s\\n%s' "$CARGO_TARGET_DIR" "${CARGO_ENCODED_RUSTFLAGS-}" > "$PWD/rust-flags"
echo devices > "$lib/librelift_gb_devices.a"
''')
        self.release('gb')
        target, flags = (self.root / 'rust-flags').read_text().split('\n', 1)
        return target, flags.split('\x1f')

    def test_browser_plain_rustflags_split_only_on_spaces(self):
        with unittest.mock.patch.dict(os.environ, RUSTFLAGS='--cfg   feature="a\tb\nc" --cfg after\n'):
            os.environ.pop('CARGO_ENCODED_RUSTFLAGS', None)
            _, args = self.browser_rustflags()
        self.assertEqual(args[:-4], ['--cfg', 'feature="a\tb\nc"', '--cfg', 'after\n'])

    def test_browser_build_remaps_private_roots(self):
        cargo_home = self.root / 'cargo home'
        with unittest.mock.patch.dict(os.environ, CARGO_HOME=str(cargo_home),
                                      CARGO_ENCODED_RUSTFLAGS='-Copt-level=3'):
            target, args = self.browser_rustflags()
        self.assertIn('-Copt-level=3', args)
        for path in (self.root, cargo_home, target):
            self.assertTrue(any(arg.startswith(f'--remap-path-prefix={path}=') for arg in args), path)
        self.check_debug_paths()

    def check_debug_paths(self):
        commands = (self.root / 'commands').read_text().splitlines()
        self.assertTrue(commands)
        for command in commands:
            self.assertIn('-mcpu=generic', command.split())
            self.assertIn('-mtail-call', command.split())
            self.assertIn('-g0', command.split())
            self.assertIn(f'-ffile-prefix-map={self.runtime}=', command)

    def test_browser_devices_reject_unstripped_private_paths(self):
        for prefix in ('/tmp/', '/home/'):
            with self.subTest(prefix=prefix):
                path = self.root / 'bad.a'
                path.write_bytes(b'object ' + prefix.encode() + b'private')
                result = subprocess.run(['python3', '-I', self.ci / 'check_wasm_archive.py', path],
                                        capture_output=True, text=True)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(prefix, result.stderr)

    def test_browser_devices_are_stripped_before_packaging(self):
        self.tool('cargo', '''
lib=$CARGO_TARGET_DIR/wasm32-wasip1/release
mkdir -p "$lib"
printf 'devices /tmp/private' > "$lib/librelift_gb_devices.a"
''')
        self.tool('llvm-strip', '''
[ "$#" = 4 ] || { echo 'missing WebAssembly object section strip flags' >&2; exit 1; }
[ "$1" = --strip-debug ]
[ "$2" = --remove-section=.llvmbc ]
[ "$3" = --remove-section=.llvmcmd ]
printf devices > "$4"
''')
        with unittest.mock.patch.dict(os.environ, LLVM_STRIP=str(self.root / 'llvm-strip')):
            pack = self.release('gb')
        archive = self.root / 'out/runtime-gb-wasm32.tar.zst'
        member = 'relift-runtime-gb-wasm32/' + pack['devices']
        self.assertEqual(subprocess.check_output(['tar', '--zstd', '-xOf', archive, member]), b'devices')

    def test_gb_still_builds_and_ships_devices(self):
        self.tool('cargo', '''
lib=$CARGO_TARGET_DIR/wasm32-wasip1/release
mkdir -p "$lib"
echo devices > "$lib/librelift_gb_devices.a"
''')
        pack = self.release('gb')
        archive = self.root / 'out/runtime-gb-wasm32.tar.zst'
        member = 'relift-runtime-gb-wasm32/licenses/runtime-NOTICES'
        self.assertEqual(subprocess.check_output(['tar', '--zstd', '-xOf', archive, member]),
                         b'notice\ndevices wasm32-wasip1\n')
        self.assertEqual(pack['devices'], 'lib/librelift_gb_devices.a')
        self.assertIn(pack['devices'], {entry['path'] for entry in pack['files']})
        self.assertEqual(pack['link_libs'], ['wasi-emulated-mman', 'wasi-emulated-getpid',
                                             'wasi-emulated-signal', 'wasi-emulated-process-clocks'])
        self.assertIn('-D_WASI_EMULATED_MMAN', pack['defines'])
        self.assertNotIn('-DRL_WASM_JSPI', pack['defines'])
        host = self.runtime / 'host/wasm'
        expected = [source for name in ('console-sources.txt', 'console-gb-sources.txt')
                    for source in (host / name).read_text().splitlines()]
        commands = (self.root / 'commands').read_text().splitlines()
        actual = [str(Path(c.split(' -c ')[1].split(' -o ')[0]).relative_to(self.runtime)) for c in commands]
        self.assertEqual(len(set(actual)), len(actual))
        self.assertEqual(actual, expected)

    def test_rustc_host_query_drains_the_version_output(self):
        self.tool('rustc', '''
case "$*" in
  '-vV')
    python3 -c 'import os, signal; signal.signal(signal.SIGPIPE, signal.SIG_DFL); os.write(1, b"host: fake-host\\n" + b"compiler detail\\n" * 65536)'
    ;;
  '--print sysroot') printf '%s\\n' "$PWD/sysroot" ;;
  *) exit 2 ;;
esac
''')
        strip = self.root / 'sysroot/lib/rustlib/fake-host/bin/llvm-strip'
        strip.parent.mkdir(parents=True)
        shutil.copy2(self.root / 'llvm-strip', strip)
        self.tool('cargo', '''
lib=$CARGO_TARGET_DIR/wasm32-wasip1/release
mkdir -p "$lib"
echo devices > "$lib/librelift_gb_devices.a"
''')
        self.assertEqual(self.release('gb', configured_strip=False)['devices'], 'lib/librelift_gb_devices.a')

    def test_gba_matches_cli_without_cargo(self):
        self.check_console('gba')

    def test_n64_matches_cli_without_cargo(self):
        self.check_console('n64')

    def test_n64_release_builds_transfer_pak_devices_only_when_requested(self):
        self.tool('cargo', '''
[ "$*" = "build --release --locked --quiet --no-default-features --target wasm32-wasip1 --manifest-path $PWD/guests/gb/devices/Cargo.toml" ]
lib=$CARGO_TARGET_DIR/wasm32-wasip1/release
mkdir -p "$lib"
echo devices > "$lib/librelift_gb_devices.a"
''')
        pack = self.release('n64', options=('--n64-transfer-pak',))
        self.assertIn('-DRL_N64_GB_CART', pack['defines'])
        self.assertEqual(pack['devices'], 'lib/librelift_gb_devices.a')
        archive = self.root / 'out/runtime-n64-wasm32.tar.zst'
        for path, data in ((pack['devices'], b'devices\n'),
                           ('licenses/runtime-NOTICES', b'notice\ndevices wasm32-wasip1\n')):
            member = 'relift-runtime-n64-wasm32/' + path
            self.assertEqual(subprocess.check_output(['tar', '--zstd', '-xOf', archive, member]), data)

    def test_n64_release_flag_rejects_other_guests(self):
        result = subprocess.run(['bash', self.ci / 'release-components.sh', 'runtime-wasm',
                                 'runtime-gba-v1.2.3', self.root / 'out', '--n64-transfer-pak'],
                                cwd=self.root, capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('--n64-transfer-pak requires an N64 runtime-wasm release', result.stderr)

    def test_n64_explicit_devices_archive_selects_cartridge_runtime(self):
        devices = self.root / 'librelift_gb_devices.a'
        devices.write_bytes(b'optional archive')
        out = self.root / 'opt-in'
        cmd = ['python3', str(self.ci / 'wasm-runtime-pack.py'), 'n64',
               str(self.runtime), str(devices), str(out), '1.2.3', str(self.root / 'zig')]
        result = subprocess.run(cmd, cwd=self.root, capture_output=True, text=True, check=False)
        self.assertEqual(result.returncode, 0, result.stderr)
        pack = out / 'relift-runtime-n64-wasm32'
        manifest = json.loads((pack / 'manifest.json').read_text())
        self.assertIn('-DRL_N64_GB_CART', manifest['defines'])
        self.assertEqual(manifest['devices'], 'lib/librelift_gb_devices.a')
        self.assertEqual((pack / manifest['devices']).read_bytes(), devices.read_bytes())
        self.assertIn(manifest['devices'], {file['path'] for file in manifest['files']})
        self.assertIn('-DRL_N64_GB_CART', (self.root / 'commands').read_text())

    def test_sms_matches_cli_without_cargo(self):
        self.check_console('sms')

    def test_supervision_matches_cli_without_cargo(self):
        self.check_console('supervision')

    def check_console(self, guest):
        cli = (ROOT / f'guests/{guest}/stage/src/lib.rs').read_text()
        wasm = (ROOT / 'relift/src/wasm_c.rs').read_text()
        plan = cli.split('const WASI_RUNTIME:', 1)[1].split('};', 1)[0]
        self.assertIn('tk.compile_wasi((&out, &files, &prog), WasiHost::Console, &WASI_RUNTIME)', cli)
        console = wasm.split('Host::Console => {', 1)[1].split('Host::Jspi =>', 1)[0]
        self.assertIn('inputs.extend(browser_shared(runtime));', console)
        flags = cli_array(console, 'cc.args([')
        shared = wasm.split('fn browser_shared(', 1)[1].split('\n}', 1)[0]
        sources = (self.runtime / 'host/wasm/console-sources.txt').read_text().splitlines()
        sources += cli_array(shared, 'console_sources(runtime).chain(')
        sources += cli_array(plan, 'sources: &[')
        if roster := re.search(r'list: include_str!\("../../../../runtime/host/wasm/([^/]+\.txt)"\)', plan):
            sources += (self.runtime / 'host/wasm' / roster[1]).read_text().splitlines()
        if guest == 'sms':
            self.assertIn('guests/genesis/run/ports_gen.c', sources)
        for pattern in cli_array(plan, 'globs: &['):
            for path in sorted((ROOT / 'runtime').glob(pattern)):
                relative = path.relative_to(ROOT / 'runtime')
                sources.append(str(relative))
                (self.runtime / relative).parent.mkdir(parents=True, exist_ok=True)
                (self.runtime / relative).touch()
        for src in sources:
            self.assertTrue((ROOT / 'runtime' / src).is_file(), src)
        pack = self.release(guest)
        self.assertNotIn('devices', pack)
        self.assertEqual(pack['link_libs'], [f[2:] for f in flags if f.startswith('-l')])
        self.assertEqual(pack['defines'], [f for f in flags if f.startswith('-D')])
        self.assertEqual(pack['include_dirs'], cli_array(plan, 'include: &['))
        self.check_debug_paths()
        commands = (self.root / 'commands').read_text().splitlines()
        for command in commands:
            self.assertEqual([arg for arg in command.split() if arg.startswith('-D')], pack['defines'])
            self.assertEqual([arg for arg in command.split() if arg.startswith('-I')],
                             [f'-I{self.runtime / inc}' for inc in pack['include_dirs']])
        self.assertEqual([str(Path(c.split(' -c ')[1].split(' -o ')[0]).relative_to(self.runtime))
                          for c in commands], sources)

    def test_nds_matches_cli_without_cargo(self):
        nds = (ROOT / 'guests/nds/stage/src/lib.rs').read_text()
        wasm = (ROOT / 'relift/src/wasm_c.rs').read_text()
        teak_header = 'cpus/teak/include/relift/teak/dispatch.h'
        for name in ('Makefile', 'tests/multicpu/rules.mk', teak_header):
            target = self.runtime / name
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / 'runtime' / name, target)
        roster = 'host/wasm/nds-sources.txt'
        self.assertIn(f'include_str!("../../../../runtime/{roster}")', nds)
        sources = (ROOT / 'runtime' / roster).read_text().splitlines()
        for pattern in cli_array(nds, 'globs: &['):
            for path in sorted((ROOT / 'runtime').glob(pattern)):
                relative = path.relative_to(ROOT / 'runtime')
                sources.append(str(relative))
                (self.runtime / relative).parent.mkdir(parents=True, exist_ok=True)
                (self.runtime / relative).touch()
        self.assertIn('guests/nds/mem.c', sources)
        # The WASI host reaches save.c even if neither source list names its dependency.
        self.assertIn('core/filesave.c', sources)
        for src in sources:
            self.assertTrue((ROOT / 'runtime' / src).is_file(), src)
        pack = self.release('nds')
        self.check_debug_paths()
        self.assertNotIn('devices', pack)
        self.assertEqual(pack['link_libs'], ['wasi-emulated-getpid'])
        self.assertIn('tk.compile_wasi((&out, &files, &prog), WasiHost::Jspi, &WASI_RUNTIME)', nds)
        defines = [f for f in cli_array(wasm, 'Host::Jspi => cc.args([') if f.startswith('-D')]
        self.assertEqual(pack['defines'], defines)
        self.assertEqual(pack['include_dirs'], cli_array(nds, 'rt_inc: &['))
        self.assertIn(f'include/{teak_header}', {file['path'] for file in pack['files']})
        commands = (self.root / 'commands').read_text().splitlines()
        for command in commands:
            self.assertEqual([arg for arg in command.split() if arg.startswith('-D')], defines)
            self.assertEqual([arg for arg in command.split() if arg.startswith('-I')],
                             [f'-I{self.runtime / inc}' for inc in pack['include_dirs']])
        self.assertEqual([str(Path(c.split(' -c ')[1].split(' -o ')[0]).relative_to(self.runtime))
                          for c in commands], sources)


if __name__ == '__main__':
    unittest.main()
