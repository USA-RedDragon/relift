import os
from pathlib import Path
import subprocess
import sys
import tempfile

runtime = Path(__file__).resolve().parents[3]
core = Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory() as directory:
    exe = Path(directory) / 'gb-stop'
    includes = ['core', 'core/include', 'cpus/sm83', 'cpus/sm83/include', 'guests/gb', 'guests/gb/exact/include']
    source = '''
#define _POSIX_C_SOURCE 200809L
#include <stdlib.h>
static void *fail_resize(void *p, size_t n) { return NULL; }
#define realloc fail_resize
#include "guests/gb/exact/gbmain.c"
int main(void) { append(NULL, "input="); return 1; }
'''
    subprocess.run(['clang', '-ffunction-sections', '-fdata-sections', *['-I' + d for d in includes],
                    '-x', 'c', '-', '-x', 'none', core, '-Wl,--gc-sections', '-lm', '-pthread', '-o', exe],
                   cwd=runtime, input=source, text=True, check=True)
    result = subprocess.run([exe], env=dict(os.environ, RELIFT_REPORT_DIR=directory), timeout=5)
    assert result.returncode == 70
    reports = list(Path(directory).glob('relift-stop-*.txt'))
    assert len(reports) == 1, reports
    assert reports[0].read_text().splitlines()[1:3] == ['kind: gb', 'summary: could not grow the case specification']
