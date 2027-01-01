"""Execute the tag checks from the release workflows without a GitHub runner."""
import os
from pathlib import Path
import runpy
import subprocess
import tempfile
import textwrap
import unittest

ROOT = Path(__file__).resolve().parents[2]


class WorkflowTags(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def check(self, workflow, event, ref, tag='', *, valid=True, run='432'):
        source = (ROOT / '.github/workflows' / workflow).read_text()
        dispatch = source.split('  workflow_dispatch:', 1)[1].split('permissions:', 1)[0]
        self.assertNotIn('default:', dispatch)
        self.assertNotIn('required: true', dispatch)
        self.assertNotRegex(source, r'(?:launcher|runtime-\w+)-v\d+\.\d+\.\d+')
        step = source.split('      - name: Check the tag\n', 1)[1].split('\n      - ', 1)[0]
        self.assertIn('TAG: ${{ inputs.tag }}', step)
        script = textwrap.dedent(step.split('        run: |\n', 1)[1])
        github_output = self.root / 'output'
        github_env = self.root / 'env'
        output = github_output if workflow == 'launcher.yaml' else github_env
        output.write_text('')
        result = subprocess.run(['bash', '-e', '-c', script], cwd=ROOT,
                                env=dict(os.environ, GITHUB_EVENT_NAME=event, GITHUB_REF_NAME=ref,
                                         GITHUB_OUTPUT=str(github_output), GITHUB_ENV=str(github_env), TAG=tag,
                                         GITHUB_RUN_NUMBER=run, GITHUB_RUN_ATTEMPT='2'),
                                capture_output=True, text=True)
        self.assertEqual(result.returncode == 0, valid, result.stderr or result.stdout)
        return output.read_text()

    def test_browser_runtime_tags_install_zig_and_build_pack(self):
        source = (ROOT / '.github/workflows/release-runtime.yaml').read_text()
        install = source.split('Install pinned Zig for browser runtimes')[1].split('uses:')[0]
        cases = source.split('case "$TAG" in')[1].split('scripts/ci/release-components.sh runtime-wasm')[0]
        web = (ROOT / '.github/workflows/launcher-web.yaml').read_text()
        packs = runpy.run_path(str(ROOT / 'scripts/ci/release_manifest.py'))['WASM_PACK_GUESTS']
        for guest, inner in packs.items():
            with self.subTest(guest=guest):
                if inner != 'library':
                    self.assertIn(f"startsWith(env.TAG, 'runtime-{guest}-v')", install)
                self.assertIn(f'      {guest}_tag:', web)
                self.assertIn(f'{guest.upper()}_TAG: ${{{{ inputs.{guest}_tag }}}}', web)
                self.assertIn(f'--{guest}-tag "${guest.upper()}_TAG"', web)
                self.assertIn(f'runtime-{guest}-v*', cases)

    def test_runtime(self):
        for tag in ('runtime-gb-v1.8.7', 'runtime-nds-v3.4.5-rc.2'):
            self.assertEqual(self.check('release-runtime.yaml', 'push', tag), f'TAG={tag}\n')
            self.assertEqual(self.check('release-runtime.yaml', 'workflow_dispatch', 'main', tag),
                             f'TAG={tag}\n')
        for event, ref in [('pull_request', '32/merge'), ('workflow_dispatch', 'main')]:
            self.assertEqual(self.check('release-runtime.yaml', event, ref),
                             'TAG=runtime-gb-v0.432.2-ci\n')
        for bad in ('launcher-v1.8.7', 'runtime-gb-v1.8.7\nOTHER=value'):
            self.assertEqual(self.check('release-runtime.yaml', 'workflow_dispatch', 'main', bad,
                                        valid=False), '')

    def test_launcher(self):
        for version in ('1.8.7', '2.13.42'):
            tag = 'launcher-v' + version
            for event, ref, supplied in [('push', tag, ''), ('workflow_dispatch', 'main', tag)]:
                self.assertEqual(self.check('launcher.yaml', event, ref, supplied),
                                 f'version={version}\n')
        for invalid in ('launcher-v1.002.3', 'launcher-v1.2.3-rc1', '--help', 'launcher-v1.2.1000'):
            for event in ('push', 'workflow_dispatch'):
                self.assertEqual(self.check('launcher.yaml', event, invalid, invalid, valid=False), '')
        self.assertEqual(self.check('launcher.yaml', 'workflow_dispatch', 'main'), 'version=0.0.432\n')
        self.assertEqual(self.check('launcher.yaml', 'workflow_dispatch', 'main', run='1234567'),
                         'version=1.234.567\n')

    def test_every_launcher_build_gets_the_plan_version(self):
        source = (ROOT / '.github/workflows/launcher.yaml').read_text()
        for job in ('build', 'ios', 'android'):
            body = source.split(f'\n  {job}:\n', 1)[1].split('\n\n', 1)[0]
            self.assertIn('RELIFT_LAUNCHER_VERSION: ${{ needs.plan.outputs.version }}', body)
            if job == 'ios':
                self.assertIn('-e RELIFT_LAUNCHER_VERSION', body)

    def test_android_version_code(self):
        source = (ROOT / '.github/workflows/launcher.yaml').read_text()
        command = next(line.strip() for line in source.splitlines() if 'VERSION_CODE=$(' in line)
        for version, code in [('1.8.7', '1008008'), ('2.13.42', '2013043')]:
            result = subprocess.run(['bash', '-e', '-c', command + '\necho "$VERSION_CODE"'],
                                    cwd=ROOT / 'launcher', capture_output=True, text=True,
                                    env=dict(os.environ, RELIFT_LAUNCHER_VERSION=version))
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.strip(), code)


if __name__ == '__main__':
    unittest.main()
