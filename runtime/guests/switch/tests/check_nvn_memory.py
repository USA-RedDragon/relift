"""Verify the NVN production memory boundary with the runtime compiler."""
import os
import platform
from pathlib import Path
import shlex
import subprocess

here = Path(__file__).resolve().parent
runtime = here.parents[2]
includes = 'core/include core cpus/arm64/include cpus/arm64 guests/switch gpuapi/vk guests/switch/vk gpuapi/vk/gen guests/switch/nvn third_party/zstd'
cc = shlex.split(os.getenv('CC', 'clang')) + ['-std=c11', '-D_GNU_SOURCE', '-DRL_CHECKS', '-fsyntax-only',
                                             *('-I' + i for i in includes.split())]
if platform.machine() in ('x86_64', 'AMD64'):
    cc.append('-mcx16')
subprocess.run(cc + ['-x', 'c', '-'], input='#include "nvn_memory.h"\n#include "nvn_vk.h"\nuint8_t read_byte(void) { return rl_mem_base()[0]; }\n',
               cwd=runtime, text=True, check=True)
errors = []
# Every production file must opt into the boundary before including any other declarations.
commits = {'nvn_watch.c': ('LAND', 'TRACK'), 'nvn_mirror.c': ('LAND',), 'nvn_vk.c': ('RESTORE',),
           'nvn_capture.c': ('TRACK',), 'nvn_dev.c': ('TRACK',)}
for path in sorted((here.parent / 'nvn').glob('*.c')):
    prefix = ''.join(f'#define NVN_COMMIT_{flag}\n' for flag in commits.get(path.name, ()))
    if path.name != 'nvn_memory.c' and not path.read_text().startswith(prefix + '#include "nvn_memory.h"\n'):
        errors.append(f'{path.name}: missing first include nvn_memory.h')
fixtures = sorted((here / 'nvn_compile_fail').glob('*.c'))
required = {'atomic', 'cast', 'copy', 'index', 'macro', 'replay', 'vm', 'vm_alias', 'store', 'landing', 'restore', 'track', 'host'}
if missing := required.difference(path.stem for path in fixtures):
    errors.append(f'missing negative fixtures: {sorted(missing)}')
for path in fixtures:
    result = subprocess.run(cc + [str(path)], cwd=runtime, text=True, stderr=subprocess.PIPE)
    terms = ('nvn_guest_view',) if path.stem == 'host' else ('const', 'read-only', 'poisoned')
    if not result.returncode or not any(term in result.stderr for term in terms):
        errors.append(f'{path.name}: expected memory protection diagnostic, got {result.stderr!r}')
    else:
        print(path.name, 'rejected')
if errors:
    raise SystemExit('\n'.join(errors))
# Exercise the production byte writers independently of the rest of the renderer.
if platform.system() == 'Linux':
    import tempfile
    with tempfile.TemporaryDirectory() as temp:
        for case in ('nvn_guest_ranges', 'nvn_report_ranges'):
            exe = str(Path(temp) / case)
            sources = [str(runtime / 'core/thread.c')]
            if case == 'nvn_guest_ranges':
                sources.append(str(runtime / 'core/dirty.c'))
            elif case == 'nvn_report_ranges':
                sources.append(str(here.parent / 'nvn/nvn_cmd.c'))
            subprocess.run([arg for arg in cc if arg != '-fsyntax-only'] + [
                '-O2', '-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections',
                str(here / f'nvn_runtime/{case}.c'), str(here.parent / 'nvn/nvn_memory.c'), *sources, '-o', exe],
                cwd=runtime, check=True)
            subprocess.run([exe], check=True)
            print(case, 'passed')
