import os
from pathlib import Path
import subprocess
import tempfile
import unittest


SCRIPT = Path(__file__).with_name('mac-run.sh').resolve()


class MacRunTest(unittest.TestCase):
    def test_first_job_prunes_relocated_workspace_outputs_but_keeps_dependency_cache(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            tools = root / 'bin'
            tools.mkdir()
            for name, body in {
                'rustc': 'printf "host: aarch64-apple-darwin\\nrelease: 1.100.1\\n"',
                'cargo': 'printf \'{"packages":[{"name":"relift-test"}]}\\n\'',
            }.items():
                tool = tools / name
                tool.write_text('#!/bin/sh\n' + body + '\n')
                tool.chmod(0o755)
            target = root / 'relift-ci/cache/unit-aarch64-apple-darwin-1.100.1/target'
            workspace = ('debug/.fingerprint/relift-test-a', 'debug/build/relift-test',
                         'wasm32-wasip1/release/build/relift-test')
            dependencies = ('debug/build/zstd-sys-a', 'debug/build/relift-test-support',
                            'wasm32-wasip1/release/build/zstd-sys-a')
            for entry in (*workspace, *dependencies):
                (target / entry).mkdir(parents=True)
                (target / entry / 'artifact').touch()
            env = {
                **os.environ, 'HOME': directory, 'PATH': f'{tools}:{os.environ["PATH"]}',
                'RUSTFLAGS': '', 'CARGO_ENCODED_RUSTFLAGS': '',
                'CI_MAC_WORK': str(root / 'work'), 'CI_MAC_RUN': 'new-run',
                'CI_MAC_CACHE_GB': '8', 'CI_MAC_JOB_MIN_FREE_GB': '0',
            }
            subprocess.run([SCRIPT, 'test', 'unit', 'true'], env=env, check=True)
            self.assertEqual([entry for entry in workspace if (target / entry).exists()], [])
            self.assertTrue(all((target / entry / 'artifact').is_file() for entry in dependencies))


if __name__ == '__main__':
    unittest.main()
