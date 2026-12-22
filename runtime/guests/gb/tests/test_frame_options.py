import os
import shlex
from pathlib import Path
import subprocess
import sys
import tempfile

runtime = Path(__file__).resolve().parents[3]
players = {
    'gb': ('gb/exact/gbmain.c', 'sm83', ['gb', 'gb/exact/include']),
    'gba': ('gba/run/gbamain.c', 'arm32', ['gba', 'gba/run/include']),
    'n64': ('n64/run/n64main.c', 'mips', ['n64', 'n64/run/include']),
}

with tempfile.TemporaryDirectory(prefix='frame-options-', dir=os.environ.get('TMPDIR')) as directory:
    scratch = Path(directory)
    failed = False
    cc = shlex.split(os.environ.get('FRAME_OPTIONS_CC', 'clang'))
    runner = shlex.split(os.environ.get('FRAME_OPTIONS_RUNNER', ''))
    for name, (source, cpu, guest_dirs) in players.items():
        src = runtime / 'guests' / source
        includes = [runtime / p for p in ('core', 'core/include', 'gpuapi/vk/gen', f'cpus/{cpu}', f'cpus/{cpu}/include')]
        if name == 'n64':
            includes += [runtime / 'cpus/rsp', runtime / 'cpus/rsp/include']
        includes += [src.parent, *(runtime / 'guests' / p for p in guest_dirs)]
        harness = scratch / f'frame-options-{name}.c'
        obj = scratch / f'frame-options-{name}.o'
        exe = scratch / f'frame-options-{name}'
        stubs = scratch / f'frame-options-{name}-stubs.c'
        harness.write_text(f'#include "{src}"\nint main(int argc, char **argv) {{ static const rl_{name}_program p = {{0}}; return rl_{name}_main(&p, argc, argv); }}\n')
        cmd = cc + ['-std=c11', '-D_POSIX_C_SOURCE=200809L', '-ffunction-sections', '-fdata-sections'] + [f'-I{p}' for p in includes]
        subprocess.run(cmd + ['-c', str(harness), '-o', str(obj)], check=True)
        undefined = subprocess.check_output(['nm', '-u', str(obj)], text=True).splitlines()
        symbols = [line.split()[-1] for line in undefined if line.split()[-1].startswith(('rl_', 'rlgbd_'))]
        stubs.write_text('#include <stdint.h>\n' + ''.join(f'uintptr_t {s}(void) {{ return 0; }}\n' for s in symbols))
        subprocess.run(cc + [str(obj), str(stubs), '-Wl,--gc-sections', '-lm', '-pthread', '-o', str(exe)], check=True)
        failures = []
        for option in ('--frames', '--png-every'):
            for value in ('4294967296', '18446744073709551616', '-1', '12x', ''):
                result = subprocess.run(runner + [str(exe), option, value, '--invalid-sentinel'], capture_output=True, text=True, timeout=5)
                if result.returncode != 2 or option not in result.stderr or '4294967295' not in result.stderr or '--invalid-sentinel' in result.stderr:
                    failures.append(f'{option} {value!r}: exit={result.returncode}, stderr={result.stderr!r}')
            for value in ('0', '1', '4294967295'):
                result = subprocess.run(runner + [str(exe), option, value, '--invalid-sentinel'], capture_output=True, text=True, timeout=5)
                if result.returncode != 2 or '--invalid-sentinel' not in result.stderr:
                    failures.append(f'{option} {value!r} should be accepted: exit={result.returncode}, stderr={result.stderr!r}')
        if failures:
            print(name + ':\n' + '\n'.join(failures), file=sys.stderr)
            failed = True
        else:
            print(f'{name}: 16 frame option cases passed')

sys.exit(1 if failed else 0)