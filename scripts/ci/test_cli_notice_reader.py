#!/usr/bin/env python3
"""The CLI notice reader must work without a project, bundle or sidecar."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class CliNotices(unittest.TestCase):
    def test_reader_prints_exact_embedded_bytes_and_requires_the_whole_flag(self):
        with tempfile.TemporaryDirectory() as scratch:
            work = Path(scratch)
            path = os.environ.get('RELIFT_CLI_RUST_NOTICES')
            notice = Path(path).read_bytes() if path else b'Test notice\r\nCopyright \xc2\xa9 example'
            (work / 'cli-RUST-NOTICES.txt').write_bytes(notice)
            source = work / 'main.rs'
            module = (ROOT / 'relift/src/cli_notices.rs').as_posix()
            source.write_text(f'''
#[path = "{module}"] mod cli_notices;
fn main() -> std::io::Result<()> {{
    if cli_notices::requested(std::env::args_os().skip(1)) {{
        cli_notices::write(std::io::stdout().lock())?;
    }} else {{
        println!("normal arguments");
    }}
    Ok(())
}}
''')
            program = work / 'reader'
            subprocess.run(['rustc', '--edition', '2024', str(source), '-o', str(program)],
                           cwd=ROOT, env=dict(os.environ, OUT_DIR=str(work)), check=True)
            (work / 'cli-RUST-NOTICES.txt').unlink()
            self.assertEqual(subprocess.check_output([program, '--licenses'], cwd=work), notice)
            self.assertEqual(subprocess.check_output([program, 'run', '--', '--licenses'], cwd=work),
                             b'normal arguments\n')
            self.assertEqual(subprocess.check_output([program, '--licenses', 'run'], cwd=work),
                             b'normal arguments\n')


if __name__ == '__main__':
    unittest.main()
