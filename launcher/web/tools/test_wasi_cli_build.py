import argparse
import os
from pathlib import Path
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser(description='Build the WASI CLI and check for host paths.')
    parser.add_argument('target_dir', type=Path)
    target = parser.parse_args().target_dir.resolve()
    web = Path(__file__).resolve().parents[1]
    notices = Path(os.environ['RELIFT_CLI_RUST_NOTICES'])
    subprocess.run([sys.executable, '-B', web / 'build_rust.py', 'relift', target], check=True)
    artifact = (target / 'wasm32-wasip1/release/relift.wasm').read_bytes()
    if not artifact.startswith(b'\0asm\1\0\0\0'):
        sys.exit('expected a WebAssembly binary')
    for label, value in (
        ('home prefix', b'/home/'),
        ('checkout directory', os.fsencode(web.parents[1])),
        ('build directory', os.fsencode(target)),
        ('notices input path', os.fsencode(notices)),
    ):
        if (offset := artifact.find(value)) >= 0:
            sys.exit(f'WASI CLI embeds the {label} at byte {offset}')


if __name__ == '__main__':
    main()
