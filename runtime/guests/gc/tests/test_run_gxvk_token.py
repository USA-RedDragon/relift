import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


class TokenRunner(unittest.TestCase):
    def invoke(self, body, *, strict=False):
        with tempfile.TemporaryDirectory() as tmp:
            child = Path(tmp) / 'child'
            child.write_text('#!/bin/sh\n' + body, encoding='utf-8')
            child.chmod(0o700)
            env = {**os.environ, 'RELIFT_CI': '1' if strict else '0'}
            runner = Path(__file__).with_name('run_gxvk_token.py')
            return subprocess.run([sys.executable, runner, child, 'unused', ''],
                                  env=env, capture_output=True, text=True, timeout=10)

    def test_unsupported_reports_a_distinct_outcome(self):
        body = "echo 'unsupported: 9 CPU tile comparisons exact, no new token'\n"
        for strict, expected in ((False, 0), (True, 1)):
            with self.subTest(strict=strict):
                run = self.invoke(body, strict=strict)
                self.assertEqual(run.returncode, expected, run.stdout + run.stderr)
                self.assertIn('texture matrix: UNSUPPORTED:', run.stdout + run.stderr)
                self.assertIn('no new token', run.stdout + run.stderr)
                self.assertNotIn('PASS', run.stdout)

    def test_child_failure_cannot_be_masked_by_unsupported(self):
        run = self.invoke("echo 'unsupported: no new token'\nexit 9\n")
        self.assertNotEqual(run.returncode, 0)
        self.assertIn('expected exit 0, got 9', run.stderr)

    def test_supported_child_passes(self):
        run = self.invoke("echo 'fallback: 9 CPU tile comparisons exact, no new token'\n", strict=True)
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertIn('texture matrix: PASS', run.stdout)


if __name__ == '__main__':
    unittest.main()
