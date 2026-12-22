import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

runtime = Path(__file__).resolve().parents[3]
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'stop'
    subprocess.run([*shlex.split(os.environ.get('CC', 'cc')), '-std=c11', '-D_GNU_SOURCE',
                    *(['-mcx16'] if os.uname().machine == 'x86_64' else []),
                    '-Icore/include', '-Icore', '-Icpus/arm64/include', '-Icpus/arm64',
                    '-Iguests/switch', '-Igpuapi/vk', '-Igpuapi/vk/gen', '-ffunction-sections', '-fdata-sections',
                    'gpuapi/vk/tests/stop.c', 'gpuapi/i386/tg.c', 'gpuapi/lp64/tg64.c',
                    sys.argv[1], '-Wl,--gc-sections', '-pthread', '-lm', '-o', exe], cwd=runtime, check=True)
    failures = []
    for kind, summary in [('vk', 'cannot allocate callback record'),
                          ('gpu-i386', 'thunk glReadPixels: conversion failed'),
                          ('gpu-lp64', 'glReadPixels: conversion failed')]:
        reports = Path(tmp) / kind
        reports.mkdir()
        result = subprocess.run([exe, kind], env=dict(os.environ, RELIFT_REPORT_DIR=str(reports)), timeout=10)
        files = list(reports.iterdir())
        if (result.returncode != 70 or len(files) != 1 or
                f'kind: {kind}\nsummary: {summary}\n' not in files[0].read_text()):
            failures.append(f'{kind}: exit {result.returncode}, reports {files}')
    if failures:
        raise SystemExit('\n'.join(failures))
