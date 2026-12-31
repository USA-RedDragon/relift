"""Import and link each synthetic console cartridge with the release WASI compile driver."""

from pathlib import Path
import runpy
import subprocess
import sys


relift, nds_rom, work = (Path(arg).resolve() for arg in sys.argv[1:4])
repo = Path(__file__).resolve().parents[2]
work.mkdir(parents=True, exist_ok=True)
subprocess.run(['sh', repo / 'runtime/host/wasm/tests/test_console_frames.sh'], check=True)

gb = runpy.run_path(str(repo / 'runtime/guests/gb/devtests/gen_roms.py'))
(work / 'fixture.gb').write_bytes(gb['cartridge']([(0x150, gb['PASS'])]))
for guest, extension in [('gba', 'gba'), ('n64', 'z64')]:
    subprocess.run([sys.executable, repo / f'scripts/ci/wasm-{guest}-rom.py', work / f'fixture.{extension}'], check=True)

failed = []
for guest, extension in [('gba', 'gba'), ('n64', 'z64'), ('gb', 'gb'), ('nds', 'nds')]:
    project = work / guest
    project.mkdir()
    cmd = [relift, '--cache-dir', project / 'cache', '--jobs', '2']
    try:
        rom = nds_rom if guest == 'nds' else work / f'fixture.{extension}'
        subprocess.run([*cmd, 'import', rom], cwd=project, check=True)
        manifest = project / 'relift.toml'
        if f'guest = "{guest}"' not in manifest.read_text():
            raise ValueError(f'fixture was not imported as {guest}')
        site = {'gba': 'rom, 0xc0', 'gb': 'rom, 0x150', 'n64': 'rdram, 0x400', 'nds': 'arm9, 0x400'}[guest]
        source = (repo / 'scripts/ci/wasm-mod.c').read_text().replace('HOOK_SITE', site)
        (project / 'probe.c').write_text(source)
        with manifest.open('a') as file:
            file.write('\n[[mods.bundled]]\nname = "probe"\nsource = "probe.c"\ndefault = true\n')
        args = ['--dev'] if guest == 'gb' else []
        if guest == 'gba':
            (project / 'extra.ips').write_bytes(b'PATCH\x00\x03\x00\x00\x01\x42EOF')
            args.extend(['--mods', 'extra.ips'])
        subprocess.run([*cmd, 'build', '--target', 'wasm32-wasip1', *args], cwd=project, check=True)
        if guest == 'gba':
            image = project / 'cache/projects/gba/build/wasm32-wasip1/c/rom.bin'
            if image.read_bytes()[0x300] != 0x42:
                raise ValueError('WASI build ignored the IPS patch')
        subprocess.run(['node', repo / 'scripts/ci/wasm-mod.mjs', project / 'program.wasm'], check=True, timeout=30)
        with (project / 'program.wasm').open('rb') as program:
            if program.read(8) != b'\0asm\x01\0\0\0':
                raise ValueError('invalid WebAssembly header')
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        print(f'{guest}: {error}', file=sys.stderr, flush=True)
        failed.append(guest)
    else:
        print(f'{guest}: WASI linked', flush=True)
if failed:
    raise SystemExit('WASI links failed: ' + ', '.join(failed))

subprocess.run(['zig', 'cc', '-target', 'wasm32-wasi', '-std=gnu11', '-Werror=deprecated-declarations',
                '-Iruntime/core/include', '-c', 'runtime/core/report.c', '-o', work / 'report.o'], cwd=repo, check=True)
