import pathlib
import struct
import subprocess
import tempfile

out = pathlib.Path(__file__).with_name('pixel_snapshot_spv.inc')
with tempfile.TemporaryDirectory() as tmp:
    src = pathlib.Path(tmp) / 'snapshot.frag'
    spv = src.with_suffix('.spv')
    with out.open('w') as f:
        for count in range(5):
            prefix = '''#version 450
layout(std430, set = 1, binding = 7) readonly buffer Snapshot { uint words[128]; } snapshot;
layout(location = 0) out vec4 color;
'''
            for slot in range(count):
                prefix += f'layout(set = 1, binding = {3 + slot}) uniform sampler2D image{slot};\n'
            body = 'color = vec4(0.0, 0.0, 0.0, uintBitsToFloat(snapshot.words[0]));\n'
            if count == 0:
                body += 'color.g = color.a;\n'
            for slot in range(count):
                get = (f'texelFetch(image{slot}, ivec2(0), 0)' if slot == count - 1 else
                       f'textureLod(image{slot}, vec2(0.5), 0.0)')
                op = '*=' if slot == 3 else '='
                body += f'color[{slot}] {op} {get}.r;\n'
            src.write_text(prefix + 'void main() {\n' + body + '}\n')
            subprocess.run(['glslangValidator', '-q', '-V', '--target-env', 'vulkan1.1', '-o', spv, src], check=True)
            subprocess.run(['spirv-val', '--target-env', 'vulkan1.1', spv], check=True)
            words = [w[0] for w in struct.iter_unpack('<I', spv.read_bytes())]
            print(f'static const uint32_t SnapshotPixel{count}[] = {{', file=f)
            for i in range(0, len(words), 8):
                print('    ' + ', '.join(f'0x{w:08x}' for w in words[i:i + 8]) + ',', file=f)
            print('};', file=f)
