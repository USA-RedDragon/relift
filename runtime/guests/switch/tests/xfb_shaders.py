"""Regenerate both XFB headers: small real shader tables for transform feedback tests."""

from hashlib import sha256
from pathlib import Path
from struct import pack
from subprocess import check_output, run


def program(tag):
    # A distinct self-branch for nvn_shader_key; no title code or translator needed.
    return sha256(bytes.fromhex('47790000f0ffffffffff8303') + pack('<I', tag)).digest()


vertex = '''
layout(location=0) flat out uint value;
void main() {
    value = 100u * gl_InstanceIndex + gl_VertexIndex;
    gl_Position = vec4(0,0,0,1);
}
'''
geometry = '''
#extension GL_EXT_buffer_reference : require
layout(triangles) in;
layout(line_strip, max_vertices=3) out;
layout(location=0) flat in uint value[];
layout(buffer_reference, std430, buffer_reference_align=4) buffer Scratch { uvec2 rows[]; };
layout(push_constant) uniform Push { layout(offset=24) Scratch scratch; };
void main() {
    for (int i=0; i<3; i++) {
        scratch.rows[3*gl_PrimitiveIDIn+i] = uvec2(value[i], i+1);
        gl_Position = gl_in[i].gl_Position;
        EmitVertex();
    }
    EndPrimitive();
}
'''
# Interface records: buffer 0, stride 4; scratch bytes, slots, line strip; select word 0.
memory = [(15, 0, 4, 0), (16, 8, 3, 6), (17, 0, 0, 0xffffff00)]
lines = geometry.replace('triangles', 'lines').replace('i<3', 'i<2')
stash = '''
#extension GL_EXT_buffer_reference : require
layout(buffer_reference, std430, buffer_reference_align=4) buffer Words { uint w[]; };
layout(push_constant) uniform Push { layout(offset=32) Words records; layout(offset=48) uint first; };
void main() {
    records.w[256*(gl_VertexIndex-first)] = 100u * gl_InstanceIndex + gl_VertexIndex;
    gl_Position = vec4(0,0,0,1);
    gl_PointSize = 1;
}
'''
compute = '''
#extension GL_EXT_buffer_reference : require
layout(local_size_x=64) in;
layout(buffer_reference, std430, buffer_reference_align=4) buffer Words { uint w[]; };
layout(push_constant) uniform Push { layout(offset=24) Words scratch; Words records; Words indices; uint count; };
void main() {
    uint p = gl_GlobalInvocationID.x;
    if (p >= count) return;
    for (uint i=0; i<3; i++) {
        uint k = 3*p+i;
        scratch.w[2*k] = records.w[256*indices.w[k]];
        scratch.w[2*k+1] = i+1;
    }
}
'''
passthrough = 'void main() { gl_Position = vec4(0,0,0,1); }'
native = '''
layout(triangles) in;
layout(line_strip, max_vertices=3) out;
layout(location=0) flat in uint value[];
layout(location=0, xfb_buffer=0, xfb_stride=4, xfb_offset=0) flat out uint captured;
void main() {
    for (int i=0; i<3; i++) {
        captured = value[i];
        gl_Position = gl_in[i].gl_Position;
        EmitVertex();
    }
    EndPrimitive();
}
'''
integer = 'layout(location=0) in vec4 attr;\n' + vertex.replace(
    '100u * gl_InstanceIndex + gl_VertexIndex', 'floatBitsToUint(attr.x)')
shaders = [(program(5), 'vert', integer, []),
           (program(1), 'vert', vertex, []), (program(2), 'geom', geometry, memory),
           (program(4), 'geom', native, [(15, 0, 4, 0)]),
           (sha256(b'relift gs input lines' + program(2)).digest(), 'geom', lines, memory),
           (program(3), 'comp', compute, memory + [(21, 4, 3, 6 | 1 << 8)]),
           (sha256(b'relift vs stash' + program(1)).digest(), 'vert', stash, []),
           (sha256(b'relift gs pass' + program(3)).digest(), 'vert', passthrough, [])]


point = '''
void main() { gl_Position = vec4(0,0,0,1); gl_PointSize = 1.0; }
'''
redirect = '''
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_buffer_reference_uvec2 : require
layout(local_size_x=1) in;
layout(buffer_reference, std430, buffer_reference_align=4) buffer Word {uint x;};
layout(set=1,binding=1,std140) uniform Address { uvec4 args; };
void main() { Word(args.xy).x = args.z; }
'''
replay = [(program(6), 'vert', point, []),
          (program(7), 'comp', redirect, [(7, 0, 1, 1), (19, 0x10010, 0, 0x3fffd)])]


def table(shaders):
    v = b'RLSPV002' + pack('<I', len(shaders))
    i = b'RLSPI006' + pack('<I', len(shaders))
    frames = records = b''
    for key, stage, source, iface in sorted(shaders):
        spv = check_output(['glslang', '--quiet', '-V', '--target-env', 'vulkan1.2', '-g0',
                            '--stdin', '-S', stage, '-o', '/dev/stdout'], input=('#version 460\n' + source).encode())
        run(['spirv-val', '--target-env', 'vulkan1.2', '-'], input=spv, check=True)
        frame = check_output(['zstd', '-q', '-c'], input=spv)
        v += key + pack('<QII', 12 + 48 * len(shaders) + len(frames), len(frame), len(spv) // 4)
        i += key + pack('<II', len(records) // 16, len(iface))
        frames += frame
        records += b''.join(pack('<IIII', *rec) for rec in iface)
    return v + frames, i + records


def emit(out, shaders):
    for name, data in zip(('spv', 'spi'), table(shaders)):
        print(f'static const uint8_t xfb_{name}[] = {{', file=out)
        for at in range(0, len(data), 16):
            print('    ' + ', '.join(f'0x{x:02x}' for x in data[at:at+16]) + ',', file=out)
        print('};', file=out)


with Path(__file__).with_suffix('.h').open('w') as out:
    print('/* Generated by xfb_shaders.py. */', file=out)
    emit(out, shaders)
with Path(__file__).with_name('xfb_replay_shaders.h').open('w') as out:
    emit(out, replay)