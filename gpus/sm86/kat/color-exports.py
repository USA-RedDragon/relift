"""Compare R141's translated partial exports against a synthetic reference draw.

Run `cargo test -p relift-gpu-sm86 --test translate fragment_partial_exports_supply_typed_defaults`
with RELIFT_SM86_DUMP set to the work directory first. Then run this script
with that directory, a Vulkan driver (MRUN_DEV defaults to llvmpipe), and
an installed C compiler, Vulkan headers, and glslangValidator.
"""
import os
from pathlib import Path
import struct
import subprocess
import sys


def main():
    work = Path(sys.argv[1]).resolve(strict=True)
    mrun = Path(__file__).resolve().parent / 'mesh' / 'mrun.c'

    def run(*args):
        subprocess.run(args, cwd=work, check=True,
                       env=dict(os.environ, MRUN_DEV=os.environ.get('MRUN_DEV', 'llvmpipe')))

    includes = ['-I' + i for i in os.environ.get('KAT_VK_INCLUDE', '').split()]
    run('cc', '-O1', *includes, mrun, '-o', 'mrun', '-lvulkan')
    for file, source in {
        'full.vert': 'void main() {\n'
                     '  vec2 p[3] = vec2[3](vec2(-1,-1), vec2(3,-1), vec2(-1,3));\n'
                     '  gl_Position = vec4(p[gl_VertexIndex], 0, 1);\n}',
        'background.frag': 'layout(location=0) out vec4 c;\n'
                           'void main() { c = vec4(0.5, 0.5, 0.5, 0.25); }',
        'reference.frag': 'layout(location=0) out vec4 c;\n'
                          'void main() { c = vec4(0.25, 0, 0.75, 1); }',
    }.items():
        (work / file).write_text('#version 460\n' + source + '\n')
        run('glslangValidator', '-V', '-o', file + '.spv', file)

    for mask, pixels in [(0xf, (0.25, 0, 0.75, 1)), (0xb, (0.25, 0, 0.5, 1))]:
        seen = []
        for frag in ['reference.frag.spv', 'fragment_partial_exports.spv']:
            (work / 'draw.txt').write_text(
                'size 2 2\ndraw full.vert.spv background.frag.spv tri 3\n'
                f'blend src-alpha\ncolor-mask {mask}\ndraw full.vert.spv {frag} tri 3\nout pixels.raw\n')
            run('./mrun', 'draw.txt')
            seen.append(tuple(struct.iter_unpack('<4f', (work / 'pixels.raw').read_bytes())))
        if seen[0] != (pixels,) * 4 or seen[1] != seen[0]:
            sys.exit(f'mask {mask:#x}: translated {seen[1]}, reference {seen[0]}, expected {pixels}')
        print(f'mask {mask:#x}: all four translated pixels match reference {pixels}')


if __name__ == '__main__':
    main()
