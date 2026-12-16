"""Compile only the shared Flipper shaders; no guest inputs or traces."""
from pathlib import Path
from subprocess import run
import sys

source = Path(__file__).resolve().parent
build = Path(sys.argv[1])
compiler = sys.argv[2]
output = ['#include "gxkeys.h"']
for name, stage, symbol in [('pull.vert', 'vertex', 'gx_vs'), ('uber.frag', 'fragment', 'gx_uber_frag')]:
    spv = build / (name + '.spv')
    shader = build / (name + '.sb')
    run(['glslangValidator', '-V', '--target-env', 'vulkan1.2', source / name, '-o', spv], check=True)
    run(['spirv-val', '--target-env', 'vulkan1.2', spv], check=True)
    shader.unlink(missing_ok=True)
    run([compiler, '-4', '-s', stage, '-f', spv, '-o', shader], check=True)
    data = shader.read_bytes()
    if not data:
        raise ValueError(f'empty shader: {name}')
    output.append(f'_Alignas(16) const unsigned char {symbol}[] = {{')
    for start in range(0, len(data), 24):
        output.append(','.join(map(str, data[start:start + 24])) + ',')
    output.extend(['};', f'const size_t {symbol}_len = sizeof {symbol};'])
(build / 'shaders.c').write_text('\n'.join(output) + '\n')
