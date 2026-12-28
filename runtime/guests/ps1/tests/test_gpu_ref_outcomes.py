import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


BINARY = Path(sys.argv.pop()).resolve()


class ReferencePrerequisites(unittest.TestCase):
    def test_missing_references_are_not_passes(self):
        with tempfile.TemporaryDirectory() as tmp:
            for ci, required, expected, status in (
                ('', '', 0, 'SKIP'), ('1', '', 1, 'FAIL'), ('', '1', 1, 'FAIL'),
            ):
                for root in (None, tmp):
                    with self.subTest(ci=ci, required=required, root=root):
                        env = {**os.environ, 'RELIFT_CI': ci, 'RELIFT_PS1_REQUIRE': required}
                        env.pop('RELIFT_VK_REQUIRE', None)
                        env.pop('RELIFT_PS1_TESTS', None)
                        if root is not None:
                            env['RELIFT_PS1_TESTS'] = root
                        run = subprocess.run([BINARY, 'gpu_reference_'], env=env, capture_output=True,
                                             text=True, timeout=30)
                        out = run.stdout + run.stderr
                        self.assertEqual(run.returncode, expected, out)
                        for name in ('triangle', 'quad', 'transparency'):
                            self.assertIn(f'{status} gpu_reference_{name} (', out)
                            self.assertIn(f'gpu/{name}/vram.png', out)

    def test_bad_reference_is_a_failure_even_in_a_local_run(self):
        with tempfile.TemporaryDirectory() as tmp:
            dst = Path(tmp) / 'gpu/triangle/vram.png'
            dst.parent.mkdir(parents=True)
            dst.write_bytes(b'not a PNG')
            run = subprocess.run([BINARY, 'gpu_reference_triangle'], capture_output=True, text=True,
                                 env={**os.environ, 'RELIFT_CI': '', 'RELIFT_PS1_REQUIRE': '',
                                      'RELIFT_PS1_TESTS': tmp}, timeout=30)
            self.assertEqual(run.returncode, 1, run.stdout + run.stderr)
            self.assertIn('FAIL gpu_reference_triangle (', run.stdout + run.stderr)


if __name__ == '__main__':
    unittest.main()
