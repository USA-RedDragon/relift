import os
from pathlib import Path
import subprocess
import tempfile

core = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(prefix='relift-trace-', dir=os.environ.get('TMPDIR')) as root:
    work = Path(root)
    exe = work / 'trace_finish'
    sources = [Path(__file__).with_suffix('.c'), core / 'finish.c', core / 'framegen.c']
    subprocess.run(['clang', '-D_GNU_SOURCE', '-std=c11', '-ffunction-sections', '-fdata-sections',
                    '-I', str(core), '-I', str(core / 'include'), *map(str, sources),
                    '-Wl,--gc-sections', '-no-pie', '-pthread', '-lm', '-o', str(exe)], check=True)
    stats, present = work / 'stats', work / 'present'
    child = subprocess.run([exe, stats, present, 'ordinary'], cwd=work, timeout=10, check=False)
    assert child.returncode == 37, f'expected runtime exit 37, got {child.returncode}'
    rows = stats.read_text().splitlines()
    columns = rows[0].split() if len(rows) == 1 else []
    failures = []
    if len(columns) != 6 or columns[0] != 'A' or columns[2:] != ['0', 'abc', 'def', '123']:
        failures.append(f'stats.trace missing final buffered row: {rows!r}')
    rows = present.read_text().splitlines()
    if rows != ['101 202 303']:
        failures.append(f'video.present_trace missing final buffered row: {rows!r}')
    assert not failures, '\n'.join(failures)
    print('PASS stats.trace and video.present_trace buffered tails after runtime exit')
    for target, expected, other in [('stats', 'frame trace may be incomplete', present),
                                    ('present', 'present trace may be incomplete', stats)]:
        for owner in ['self', 'peer']:
            mode = f'{target}-{owner}'
            child = subprocess.run([exe, stats, present, mode], cwd=work, timeout=10, check=False,
                                   capture_output=True, text=True)
            if child.returncode != 37 or expected not in child.stderr or not other.read_text():
                failures.append(f'{mode}: exit {child.returncode}, stderr {child.stderr!r}')
            else:
                print(f'PASS {mode}: exit 37 with incomplete trace warning; other trace preserved')
    assert not failures, '\n'.join(failures)
