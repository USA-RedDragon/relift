from pathlib import Path
import re
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]


class Cross(unittest.TestCase):
    def test_host_cli_owners(self):
        workflow = (ROOT / '.github/workflows/cross.yaml').read_text()
        expected = [(guest, target) for guest in ['gb', 'gba', 'n64', 'nds', 'sms']
                    for target in ['windows-x64', 'windows-arm64', 'android-arm64', 'macos-x64', 'ios-arm64']]
        actual = []
        for job in ['linux', 'macos']:
            block = re.split(r'^  [a-z]', workflow.split(f'\n  {job}:\n')[1], maxsplit=1, flags=re.M)[0]
            guests = re.search(r'guest: \[([^]]+)\]', block)[1].split(', ')
            targets = re.search(r'target: \[([^]]+)\]', block)[1].split(', ')
            actual.extend((guest, target) for group in guests for guest in group.split() for target in targets)
            self.assertIn('for guest in ${{ matrix.guest }}; do', block)
            self.assertIn('scripts/ci/gbcross.sh "${{ matrix.target }}" --guest "$guest"', block)
            self.assertIn('exit "$rc"', block)
        self.assertCountEqual(actual, expected)
        self.assertEqual(workflow.count('name: cross-host-${{ github.sha }}'), 1)
        self.assertEqual(workflow.count('pattern: cross-host-${{ github.sha }}'), 3)
        self.assertEqual(workflow.count('bash scripts/ci/cross-host.sh restore'), 3)
        for job in ['wasm-host', 'wasm-console-links']:
            block = re.split(r'^  [a-z]', workflow.split(f'\n  {job}:\n')[1], maxsplit=1, flags=re.M)[0]
            self.assertLess(block.index('Swatinem/rust-cache'), block.index('cross-host.sh restore'))
        self.assertEqual(workflow.count('needs: release-guard'), 3)
        self.assertNotIn('cargo build --locked -p relift', workflow)

    def test_windows_corpus(self):
        workflow = (ROOT / '.github/workflows/ci.yaml').read_text()
        jobs = workflow.split('\n  windows-corpus:\n')[1].split('\n  gb-corpus:')[0]
        self.assertIn('ci-bundle.sh unpack "$RUNNER_TEMP/ci-link" relift', jobs)
        self.assertIn('RELIFT: ${{ runner.temp }}/ci-link/relift', jobs)
        self.assertEqual(workflow.count('name: ci-link-${{ github.sha }}'), 2)
        matrix = re.search(r'part: \[([^]]+)\]', jobs)[1].split(', ')
        program_list = subprocess.check_output(['sh', 'guests/windows/guest/corpus/programs.sh'], cwd=ROOT, text=True)
        sources = sorted(Path(s).stem for s in program_list.splitlines())
        picked = []
        script = (ROOT / 'scripts/ci/windows-corpus.sh').read_text()
        selection = script[script.index('  part=${1%/*}'):script.index('  export PROGRAMS')]
        for part in matrix:
            command = 'corpus=guests/windows/guest/corpus\n' + selection + 'echo "$PROGRAMS"'
            names = subprocess.check_output(['bash', '-euc', command, '_', part], cwd=ROOT, text=True).split()
            self.assertTrue(names)
            picked.extend(names)
        self.assertCountEqual(picked, sources)

    def test_build_modes(self):
        ci = (ROOT / '.github/workflows/ci.yaml').read_text().split('\n  cross:\n')[1]
        shipping = (ROOT / '.github/workflows/release-cli.yaml').read_text()
        targets = re.findall(r'^          - (\S+)$', ci, re.M)
        self.assertCountEqual(targets, [arch + '-' + platform
                                      for arch in ['x86_64', 'aarch64']
                                      for platform in ['unknown-linux-gnu', 'pc-windows-gnullvm', 'apple-darwin']])
        self.assertIn('scripts/ci/cross-image.sh "${{ matrix.rust }}" --cli-notices', shipping)
        self.assertNotIn('--ci-link', shipping)
        self.assertIn('scripts/ci/cross-image.sh "${{ matrix.target }}" --ci-link', ci)
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            scripts = root / 'scripts/ci'
            scripts.mkdir(parents=True)
            for name in ['lib.sh', 'cross-image.sh']:
                (scripts / name).write_bytes((ROOT / 'scripts/ci' / name).read_bytes())
            notices = root / 'target/cli-notices/relift-cli-LICENSE.txt'
            notices.parent.mkdir(parents=True)
            notices.write_text('test')
            command = 'docker() { printf "%s\\n" "$@"; }; source scripts/ci/cross-image.sh "$@"'
            for flag in ['--ci-link', '--cli-notices', None]:
                args = ['bash', '-euc', command, 'scripts/ci/cross-image.sh', targets[0]]
                if flag:
                    args.append(flag)
                out = subprocess.check_output(args, cwd=root, text=True)
                self.assertIn('native-release.sh build --locked --release', out)
                self.assertIn('ls -l', out)
                self.assertEqual('RELIFT_CLI_RUST_NOTICES=' in out, flag == '--cli-notices')
                for setting in ['LTO=off', 'OPT_LEVEL=0', 'CODEGEN_UNITS=256']:
                    self.assertEqual('CARGO_PROFILE_RELEASE_' + setting in out, flag == '--ci-link')
                if flag == '--cli-notices':
                    for setting in ['LTO', 'OPT_LEVEL', 'CODEGEN_UNITS']:
                        self.assertIn('CARGO_PROFILE_RELEASE_' + setting, out.splitlines())
                self.assertNotIn('CARGO_PROFILE_RELEASE_STRIP', out)
                self.assertNotIn('CARGO_PROFILE_RELEASE_PANIC', out)


if __name__ == '__main__':
    unittest.main()
