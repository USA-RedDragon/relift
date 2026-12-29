import collections
import os
import runpy
import tempfile
from unittest.mock import patch
from pathlib import Path
import unittest


class Harness(unittest.TestCase):
    def test_failures_do_not_hide_later_targets(self):
        run = runpy.run_path(Path(__file__).with_name('linux_harness.py'))['run']
        with tempfile.TemporaryDirectory() as tmp, patch.dict(os.environ, CARGO_TARGET_DIR=tmp):
            folder = Path(tmp)
            (folder / 'relift').touch()
            trace = folder / 'ran'
            for name, command in [('e2e', 'exit 1'), ('empty', 'exit 0'), ('last', 'echo "test yep ... ok"')]:
                exe = folder / name
                exe.write_text(f'#!/bin/sh\necho {name} >> "{trace}"\n{command}\n')
                exe.chmod(0o755)
            with self.assertRaises(SystemExit) as error:
                run(folder, 'test', {'test': {name: ['yep'] for name in ('e2e', 'empty', 'last')}})
            self.assertEqual(trace.read_text().splitlines(), ['e2e', 'e2e', 'empty', 'last'])
            self.assertIn('e2e', str(error.exception))
            self.assertIn('empty', str(error.exception))
            self.assertNotIn('last', str(error.exception))

    def test_outcomes(self):
        verify = runpy.run_path(Path(__file__).with_name('linux_harness.py'))['verify']
        verify('emit_x86_tso', ['litmus_c'], 'test litmus_c ... ignored, needs RELIFT_LITMUS_FUNCS and RELIFT_LITMUS_OUT')
        with self.assertRaisesRegex(SystemExit, 'unexpected ignored'):
            verify('emit_x86_tso', ['new'], 'test new ... ignored')
        with self.assertRaisesRegex(SystemExit, 'did not report'):
            verify('e2e', ['missing'], '')

    def test_link_inputs(self):
        plan = runpy.run_path(Path(__file__).with_name('linux_harness.py'))['plan']
        cases = {'e2e_gc': ['prebuilt::gamecube_links_a_pinned_flipper_archive_without_cargo', 'other'],
                 'e2e_rtcode': ['arm64', 'x86'], 'e2e_sms_wasi': ['wasi'],
                 'e2e_gba': ['desktop_run_and_build_stage_runtime_notices'],
                 'e2e_pgo': ['default_zig_generates_and_uses_a_profile_with_the_managed_pair']}
        jobs = plan(cases, dict.fromkeys(cases, 'rest'), 'sdk')
        self.assertEqual(jobs['rest-6']['e2e_gc'], cases['e2e_gc'][:1])
        self.assertEqual(jobs['rest-6']['e2e_rtcode'], cases['e2e_rtcode'])
        self.assertEqual(jobs['rest-4']['e2e_sms_wasi'], ['wasi'])
        self.assertIn('e2e_gba', jobs['rest-3'])
        self.assertIn('e2e_pgo', jobs['rest-5'])
        self.assertEqual(sum(len(t) for job in jobs.values() for t in job.values()), 7)

    def test_devkit_shard(self):
        plan = runpy.run_path(Path(__file__).with_name('linux_harness.py'))['plan']
        names = ['a_libctru_program_reads_relifts_own_shared_font',
                 'a_libctru_program_reads_the_users_shared_font_named_in_relift_toml']
        vita = 'the_discovery_fixtures_import_as_vita_modules'
        cases = {'e2e_3ds_font': names, 'e2e_vita': [vita, 'other']}
        jobs = plan(cases, dict.fromkeys(cases, 'rest'), 'sdk')
        self.assertEqual(jobs['rest-2'], {'e2e_3ds_font': names, 'e2e_vita': ['other', vita]})
        self.assertEqual(sum(len(t) for job in jobs.values() for t in job.values()), 4)

    def test_sdk_jobs(self):
        root = Path(__file__).resolve().parents[2]
        workflow = (root / '.github/workflows/ci.yaml').read_text()
        sdk = workflow.split('\n  nds-timing-sdk:\n')[1].split('\n  vita-sdk-samples:')[0]
        self.assertIn('needs: linux-harness-build', sdk)
        self.assertIn('part: [timing, arb]', sdk)
        self.assertIn('ci-bundle.sh unpack "$NDS_BUILD_DIR" relift e2e_nds_timing', sdk)
        self.assertIn('scripts/ci/nds-timing-sdk.sh ${{ matrix.part }}', sdk)
        target = runpy.run_path(root / 'scripts/ci/linux_harness.py')['SDK']
        script = (root / 'scripts/ci/nds-timing-sdk.sh').read_text()
        self.assertIn(f'timing) filter=(--skip {target})', script)
        self.assertIn(f'arb) filter=({target} --exact)', script)

    def test_partition(self):
        path = Path(__file__).with_name('linux_harness.py')
        self.assertTrue(path.exists())
        plan = runpy.run_path(path)['plan']
        cases = {'e2e_gb': ['c', 'a', 'b'], 'e2e_vita': ['a_sample_b', 'hardware'],
                 'e2e_nds_timing': ['sdk', 'normal'], 'emit_x86_locked': ['emit'], 'e2e': ['tiny']}
        groups = {'e2e_gb': 'gb', 'e2e_vita': 'rest', 'e2e_nds_timing': 'tools', 'e2e': 'tiny'}
        jobs = plan(cases, groups, 'sdk')
        self.assertEqual(jobs['gb-1']['e2e_gb'], ['a', 'c'])
        self.assertEqual(jobs['gb-2']['e2e_gb'], ['b'])
        self.assertEqual(jobs['vita']['e2e_vita'], ['a_sample_b'])
        self.assertEqual(jobs['rest-2']['e2e_vita'], ['hardware'])
        self.assertEqual(jobs['emit']['emit_x86_locked'], ['emit'])
        self.assertEqual(jobs['tools']['e2e_nds_timing'], ['normal'])
        self.assertEqual(collections.Counter((target, name) for job in jobs.values() for target, names in job.items() for name in names),
                         collections.Counter((target, name) for target, names in cases.items() for name in names if name != 'sdk'))


if __name__ == '__main__':
    unittest.main()
