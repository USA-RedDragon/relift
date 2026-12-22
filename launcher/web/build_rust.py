"""Build a browser Rust binary for staging. Runtime packs are separate inputs."""
import argparse
import os
from pathlib import Path
import subprocess


ROOT = Path(__file__).resolve().parents[2]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('binary', choices=['relift-launcher', 'relift'])
    parser.add_argument('target_dir', type=Path)
    args = parser.parse_args()
    target = args.target_dir.resolve()
    env = os.environ.copy()
    cargo = Path(env.get('CARGO_HOME') or Path.home() / '.cargo').resolve()
    env['CARGO_HOME'] = str(cargo)
    env['CARGO_BUILD_BUILD_DIR'] = str(target)
    encoded = env.get('CARGO_ENCODED_RUSTFLAGS')
    if encoded is None:
        flags = env.get('RUSTFLAGS', '').split()
    else:
        flags = encoded.split('\x1f') if encoded else []
    # rustc uses the last matching prefix. Keep nested output and registry paths stable.
    roots = {ROOT: '/src', cargo: '/cargo', target: '/target'}
    for path in sorted(roots, key=lambda p: len(p.parts)):
        if '\x1f' in str(path):
            parser.error('build paths must not contain the Cargo flag separator')
        flags.append(f'--remap-path-prefix={path}={roots[path]}')
    env['CARGO_ENCODED_RUSTFLAGS'] = '\x1f'.join([*flags, '-Ctarget-cpu=generic'])
    if args.binary == 'relift':
        triple = 'wasm32-wasip1'
        workspace = ROOT
        env.setdefault('CC_wasm32_wasip1', str(ROOT / 'scripts/ci/zig-cc-wasi.sh'))
        env.setdefault('AR_wasm32_wasip1', str(ROOT / 'scripts/ci/zig-ar.sh'))
    else:
        triple = 'wasm32-unknown-unknown'
        workspace = ROOT / 'launcher'
    subprocess.run(['cargo', 'build', '--locked', '--release', '--target', triple,
                    '--target-dir', target, '-p', args.binary, '--bin', args.binary],
                   cwd=workspace, env=env, check=True)


if __name__ == '__main__':
    main()
