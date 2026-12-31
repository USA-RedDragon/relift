import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / 'scripts/ci/dev-stage.sh'


class DevStage(unittest.TestCase):
    def test_same_commit_and_workspace(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            project = root / 'project'
            project.mkdir()
            env = dict(os.environ, RUNNER_TEMP=tmp, CARGO_INCREMENTAL='0', CARGO_PROFILE_DEV_DEBUG='0')
            for name in ['GIT_INDEX_FILE', 'GIT_WORK_TREE', 'GIT_DIR', 'CARGO_TARGET_DIR']:
                env.pop(name, None)

            def run(*cmd):
                proc = subprocess.run(cmd, cwd=project, env=env, text=True, capture_output=True)
                self.assertEqual(proc.returncode, 0, proc.stderr)
                return proc.stdout.strip()

            run('git', 'init', '-q')
            ci = project / 'scripts/ci'
            ci.mkdir(parents=True)
            for name in ['dev-stage.sh', 'ci-bundle.sh', 'cross-host.sh']:
                shutil.copy2(SCRIPT.with_name(name), ci)
            (project / 'Cargo.toml').write_text('[package]\nname="relift"\nversion="1.0.0"\nedition="2024"\n')
            (project / 'src').mkdir()
            source = project / 'src/main.rs'
            source.write_text('fn main() { println!("stage"); }\n')
            run('cargo', 'generate-lockfile', '--offline')
            run('git', 'add', 'Cargo.toml', 'Cargo.lock', 'src', 'scripts')
            env['GITHUB_SHA'] = run('git', 'write-tree')
            cmd = ['cargo', 'build', '--offline', '--locked', '--message-format=json']
            self.assertIn('"fresh":false', run(*cmd))

            def fallback():
                self.assertIn('building normally', run('bash', SCRIPT, 'restore'))
                self.assertFalse((project / 'target/debug').exists())

            run('bash', SCRIPT, 'pack')
            shutil.rmtree(project / 'target')
            source.touch()
            self.assertIn('Reusing', run('bash', SCRIPT, 'restore'))
            self.assertIn('"fresh":true', run(*cmd))
            self.assertEqual(run('target/debug/relift'), 'stage')
            self.assertIn('building normally', run('bash', SCRIPT, 'restore'))
            shutil.rmtree(project / 'target')
            source.write_text('fn main() {}\n')
            fallback()
            run('git', 'add', 'src/main.rs')
            fallback()
            source.write_text('fn main() { println!("stage"); }\n')
            run('git', 'add', 'src/main.rs')
            original = project
            project = project.rename(root / 'moved')
            fallback()
            project = project.rename(original)
            env['GITHUB_SHA'] = '0' * 40
            fallback()
            env['GITHUB_SHA'] = run('git', 'write-tree')
            env['RUSTFLAGS'] = '-C opt-level=1'
            fallback()
            if 'RUSTFLAGS' in os.environ:
                env['RUSTFLAGS'] = os.environ['RUSTFLAGS']
            else:
                del env['RUSTFLAGS']
            env['CARGO_PROFILE_DEV_DEBUG'] = '1'
            fallback()
            env['CARGO_PROFILE_DEV_DEBUG'] = '0'
            self.assertIn('Reusing', run('bash', SCRIPT, 'restore'))
            shutil.rmtree(project / 'target')
            archive = root / 'dev-stage.tar.zst'
            archive.write_bytes(b'corrupt')
            fallback()
            archive.unlink()
            fallback()
            self.assertIn('"fresh":false', run(*cmd))
            self.assertEqual(run('target/debug/relift'), 'stage')
            cross = ['bash', 'scripts/ci/cross-host.sh']
            run(*cross, 'pack')
            shutil.rmtree(root / 'cross-host')
            shutil.rmtree(project / 'target')
            self.assertIn('Reusing', run(*cross, 'restore'))
            self.assertEqual(run('target/debug/relift'), 'stage')
            shutil.rmtree(root / 'cross-host')
            shutil.rmtree(project / 'target')
            env['CARGO_PROFILE_DEV_DEBUG'] = '1'
            self.assertIn('building normally', run(*cross, 'restore'))
            self.assertEqual(run('target/debug/relift'), 'stage')
            (root / 'cross-host.tar').unlink()
            shutil.rmtree(project / 'target')
            self.assertIn('building normally', run(*cross, 'restore'))
            self.assertEqual(run('target/debug/relift'), 'stage')


if __name__ == '__main__':
    unittest.main()
