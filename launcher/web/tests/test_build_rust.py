"""Exercise Cargo and rustc, including generated files and a dependency outside the tree."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


class BrowserRust(unittest.TestCase):
    def test_remap(self):
        base = Path(self.enterContext(tempfile.TemporaryDirectory(prefix='browser rust '))).resolve()
        root, cargo, target = base / 'workspace', base / 'cargo home', base / 'output'
        web = root / 'launcher/web'
        web.mkdir(parents=True)
        script = web / 'build_rust.py'
        shutil.copy(Path(__file__).resolve().parents[1] / script.name, script)
        dep = cargo / 'registry/probe'
        dep.mkdir(parents=True)
        (dep / 'Cargo.toml').write_text('[package]\nname="probe"\nversion="0.1.0"\n[lib]\npath="lib.rs"\n')
        (dep / 'lib.rs').write_text('pub const SOURCE: &str = file!();')
        env = dict(os.environ, CARGO_HOME=str(cargo), CARGO_NET_OFFLINE='true',
                   CARGO_ENCODED_RUSTFLAGS='--cfg\x1fbrowser_test\x1f--check-cfg=cfg(browser_test)')
        for name, folder, triple in [('relift', root, 'wasm32-wasip1'),
                                     ('relift-launcher', root / 'launcher', 'wasm32-unknown-unknown')]:
            with self.subTest(name=name):
                (folder / 'Cargo.toml').write_text(
                    f'[package]\nname="{name}"\nversion="0.1.0"\nedition="2021"\n'
                    f'[[bin]]\nname="{name}"\npath="main.rs"\n[dependencies]\nprobe={{path="{dep}"}}\n')
                (folder / 'build.rs').write_text('fn main(){std::fs::write(std::path::PathBuf::from('
                                                'std::env::var("OUT_DIR").unwrap()).join("gen.rs"), "file!()").unwrap();}')
                (folder / 'main.rs').write_text('''#[cfg(browser_test)]
fn main() {
    println!("{} {} {}", probe::SOURCE, include!(concat!(env!("OUT_DIR"), "/gen.rs")),
             include!(concat!(env!("CARGO_MANIFEST_DIR"), "/local.rs")));
}''')
                (folder / 'local.rs').write_text('file!()')
                subprocess.run(['cargo', 'generate-lockfile'], cwd=folder, env=env, check=True)
                subprocess.run([sys.executable, script, name, target], env=env, cwd=base, check=True)
                wasm = (target / triple / 'release' / f'{name}.wasm').read_bytes()
                self.assertFalse(os.fsencode(base) in wasm, 'private build path in Wasm')
                for prefix in (b'/cargo/registry/probe/', b'/target/', b'/src/'):
                    self.assertIn(prefix, wasm, f'missing mapped {prefix}')
