import collections
import hashlib
import json
import os
from pathlib import Path
import re
import runpy
import subprocess
import tempfile
import tomllib
import unittest

ROOT = Path(__file__).resolve().parents[2]
GB = ROOT / 'runtime/guests/gb/devtests'
CI = ROOT / 'scripts/ci'
WORKFLOW = (ROOT / '.github/workflows/ci.yaml').read_text()


def parts(job):
    block = WORKFLOW.split(f'\n  {job}:\n', 1)[1].split('\n    steps:', 1)[0]
    return re.search(r'part: \[([^]]+)\]', block)[1].split(', ')


class CorpusArtifacts(unittest.TestCase):
    def test_bundle(self):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            folder = base / 'cli'
            folder.mkdir()
            binary = folder / 'relift'
            binary.write_bytes(b'executable')
            binary.chmod(0o755)

            def bundle(mode, sha='a' * 40, success=False):
                result = subprocess.run(['bash', CI / 'ci-bundle.sh', mode, folder, 'relift'],
                                        env=dict(os.environ, GITHUB_SHA=sha), capture_output=True, text=True)
                self.assertEqual(result.returncode == 0, success, result.stderr)
                if not success:
                    self.assertTrue(result.stderr)

            bundle('unpack')
            bundle('pack', success=True)
            folder.rename(base / 'producer')
            bundle('unpack', 'b' * 40)
            bundle('unpack', success=True)
            self.assertTrue(os.access(binary, os.X_OK))
            binary.chmod(0o644)
            bundle('pack')
            binary.chmod(0o755)
            binary.write_bytes(b'')
            bundle('pack')
            binary.unlink()
            bundle('pack')
            folder.with_suffix('.tar').write_bytes(b'')
            bundle('unpack')

    def test_linux_rtcode(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            archives = []
            for cpu in ('arm64', 'x86'):
                folder = root / f'rustlib-rtcode-{cpu}-linux-x64'
                folder.mkdir()
                archives.append(folder)
                name = 'librelift_rtcode_ffi.a'
                (folder / name).write_bytes(cpu.encode())
                digest = subprocess.check_output(['sha256sum', name], cwd=folder)
                (folder / 'SHA256SUMS').write_bytes(digest)
            command = ['bash', CI / 'linux-rtcode-env.sh', *archives]
            output = subprocess.check_output(command, text=True)
            values = dict(line.split('=', 1) for line in output.splitlines())
            self.assertEqual(set(values), {'RELIFT_RTCODE_ARM64_COMPONENT', 'RELIFT_RTCODE_X86_COMPONENT'})
            for cpu, folder in zip(('arm64', 'x86'), archives):
                archive = folder / name
                self.assertEqual(json.loads(values[f'RELIFT_RTCODE_{cpu.upper()}_COMPONENT']), {
                    'archive': str(archive), 'features': [cpu], 'relift_tag': 'dev',
                    'target': 'x86_64-unknown-linux-gnu', 'sha256': hashlib.sha256(archive.read_bytes()).hexdigest(),
                })
            (archives[1] / name).write_bytes(b'corrupted')
            result = subprocess.run(command, capture_output=True, text=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('FAILED', result.stderr)

    def test_linux(self):
        for arch, job in [('i386', 'tests-i386-corpus'), ('x86_64', 'tests-x64-corpus')]:
            matrix = parts(job)
            block = re.split(r'^  [a-z]', WORKFLOW.split(f'\n  {job}:\n', 1)[1], maxsplit=1, flags=re.M)[0]
            self.assertIn('tests-i386-corpus.sh ${{ matrix.part }} ' + str(len(matrix)), block)
            self.assertEqual(matrix, [str(i + 1) for i in range(8 if arch == 'i386' else 4)])
            local = (CI / 'all.sh').read_text()
            self.assertEqual(re.findall(fr'{job}-([0-9]+)\b', local), matrix)
            self.assertIn('"${1#' + job + '-}" ' + str(len(matrix)), local)
            cases = []
            for folder in (ROOT / 'guests/linux/guest/corpus').iterdir():
                if not any(folder.glob('main.*')):
                    continue
                other = 'i386' if arch == 'x86_64' else 'x86_64'
                if any((folder / marker).exists() for marker in ('aarch64_only', f'{other}_only', 'dynamic_only')):
                    continue
                cases.append(folder.name + '.static')
                if (folder / 'variants').exists():
                    cases.extend(folder.name + '.' + v for v in (folder / 'variants').read_text().split())
            picked = []
            for part in matrix:
                names = subprocess.check_output(['bash', CI / 'corpus-part.sh', arch, part, str(len(matrix)), *sorted(cases)], text=True).splitlines()
                self.assertTrue(names)
                picked.extend(names)
            self.assertCountEqual(picked, cases)
            self.assertEqual(len(set(picked)), len(cases))

    def test_behavior(self):
        matrix = parts('gb-lifted-corpus')
        self.assertEqual(matrix.count('behavior-mbc5'), 1)
        self.assertEqual(matrix.count('behavior-poweron'), 1)
        behavior = [item.removeprefix('behavior-') for item in matrix if re.match(r'behavior-\d', item)]
        self.assertEqual(len(behavior), 8)
        self.check_roms(behavior, 'ci_behavior_cases.toml', ['cart-mbc5-sparse-rom'])

    def test_gb(self):
        matrix = parts('gb-corpus')
        matrix.remove('gdb')
        self.check_roms(matrix, 'ci_cases.toml')

    def check_roms(self, matrix, manifest, separate=()):
        cases = tomllib.loads((GB / manifest).read_text())['case']
        costs = tomllib.loads((GB / 'ci_costs.toml').read_text())
        median = sorted(costs.values())[len(costs) // 2]
        by_rom = collections.defaultdict(list)
        for case in cases:
            if case['id'] not in separate:
                by_rom[case['rom']].append(case['id'])
        dealt = runpy.run_path(GB / 'ci_corpus.py')['dealt']
        picked = list(separate)
        for item in matrix:
            part, total = map(int, item.split('/'))
            self.assertEqual(total, len(matrix))
            roms = dealt(list(by_rom), lambda r: costs.get(r, median), total)[part - 1]
            self.assertTrue(roms)
            for rom in roms:
                picked.extend(by_rom[rom])
        self.assertCountEqual(picked, [c['id'] for c in cases])
        self.assertEqual(len(set(picked)), len(cases))


if __name__ == '__main__':
    unittest.main()