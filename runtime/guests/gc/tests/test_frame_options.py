import os
from pathlib import Path
import subprocess
import sys
import tempfile

runtime = Path(__file__).resolve().parents[3]
source = runtime / 'guests/gc/run/gcmain.c'
includes = [runtime / p for p in ('core', 'core/include', 'gpuapi/vk/gen', 'cpus/ppc', 'cpus/ppc/include', 'guests/gc', 'guests/gc/run', 'guests/gc/run/include')]
includes.append(runtime.parent / 'gpus/flipperc/include')

with tempfile.TemporaryDirectory(prefix='gc-frame-options-', dir=os.environ.get('TMPDIR')) as directory:
    scratch = Path(directory)
    harness = scratch / 'runner.c'
    obj = scratch / 'runner.o'
    stubs = scratch / 'stubs.c'
    exe = scratch / 'runner'
    harness.write_text(f'#include "{source}"\nint main(int argc, char **argv) {{ static const rl_gc_program p = {{0}}; int r = rl_gc_main(&p, argc, argv); printf("frame=%llu\\n", (unsigned long long)g_stop_frame); return r; }}\n')
    subprocess.run(['clang', '-std=c11', '-D_POSIX_C_SOURCE=200809L', '-ffunction-sections', '-fdata-sections', *[f'-I{p}' for p in includes], '-c', str(harness), '-o', str(obj)], check=True)
    undefined = subprocess.check_output(['nm', '-u', str(obj)], text=True).splitlines()
    symbols = [line.split()[-1] for line in undefined if line.split()[-1].startswith(('rl_', 'gc_'))]
    stubs.write_text('#include <stdint.h>\n' + ''.join(f'uintptr_t {s}(void) {{ return 0; }}\n' for s in symbols))
    subprocess.run(['clang', str(obj), str(stubs), '-Wl,--gc-sections', '-lm', '-pthread', '-o', str(exe)], check=True)
    failed = False
    for value in ('12x', 'garbage', '-1', '-0', '', ' 1', '+1', '1 ', '18446744073709551616', '999999999999999999999999999999999'):
        env = os.environ | {'RELIFT_GC_FRAMES': value, 'RELIFT_GC_NO_GPU': '1', 'RELIFT_AUDIO': 'null'}
        result = subprocess.run([str(exe), '--invalid-sentinel'], env=env, capture_output=True, text=True, timeout=5)
        if result.returncode != 2 or 'RELIFT_GC_FRAMES' not in result.stderr or '18446744073709551615' not in result.stderr or '--invalid-sentinel' in result.stderr:
            print(f'{value!r}: exit={result.returncode}, stderr={result.stderr!r}', file=sys.stderr)
            failed = True
    for value, expected in ((None, '0'), ('0', '0'), ('1', '1'), ('00042', '42'), ('18446744073709551615', '18446744073709551615')):
        env = os.environ | {'RELIFT_GC_NO_GPU': '1', 'RELIFT_AUDIO': 'null'}
        if value is None:
            env.pop('RELIFT_GC_FRAMES', None)
        else:
            env['RELIFT_GC_FRAMES'] = value
        result = subprocess.run([str(exe), '--invalid-sentinel'], env=env, capture_output=True, text=True, timeout=5)
        if result.returncode != 2 or '--invalid-sentinel' not in result.stderr or result.stdout != f'frame={expected}\n':
            print(f'{value!r} should be accepted: exit={result.returncode}, stdout={result.stdout!r}, stderr={result.stderr!r}', file=sys.stderr)
            failed = True
    if not failed:
        print('gc: frame option cases passed')
    sys.exit(1 if failed else 0)
