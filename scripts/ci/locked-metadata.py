from pathlib import Path
import shutil
import subprocess
import tempfile


def main():
    root = Path(__file__).resolve().parents[2]
    locks = subprocess.check_output(
        ['git', 'ls-files', '-z', 'Cargo.lock', '*/Cargo.lock'], cwd=root
    ).split(b'\0')
    host, = (line.removeprefix('host: ') for line in subprocess.check_output(
        ['rustc', '-vV'], text=True, cwd=root
    ).splitlines() if line.startswith('host: '))
    ok = True
    with tempfile.TemporaryDirectory(prefix='relift-lockfiles-') as tmp:
        for entry in filter(None, locks):
            lock = Path(entry.decode())
            manifest = root / lock.with_name('Cargo.toml')
            if lock.parts[0] == 'vendor':
                standalone = Path(tmp) / lock.parent
                shutil.copytree(manifest.parent, standalone)
                manifest = standalone / manifest.name
            result = subprocess.run([
                'cargo', 'metadata', '--locked', '--format-version', '1',
                '--filter-platform', host, '--manifest-path', manifest,
            ], stdout=subprocess.DEVNULL, cwd=root)
            print(f'{lock}: {"ok" if result.returncode == 0 else "failed"}', flush=True)
            ok &= result.returncode == 0
    return 0 if ok else 1


if __name__ == '__main__':
    raise SystemExit(main())
