import ctypes, struct
from pathlib import Path

query = ctypes.CDLL('./scratch/call.so').query
query.argtypes = [ctypes.c_uint32]*2
query.restype = ctypes.c_uint32

def sample(op, i):
    if op <= 1:
        raw = 0x3f800000 + (i << 9)
    elif op == 2:
        raw = 0x3f800000 + (i << 12)
    else:
        raw = struct.unpack('>I', struct.pack('>f', i * 2**-15))[0]
    result = query(op, raw)
    value = struct.unpack('>f', struct.pack('>I',result))[0]
    units = (value * 2 - 1 if op < 2 else value - (op == 3)) * 2**23
    assert units.is_integer() and 0 <= units <= 2**23, (op,i,hex(result),units)
    return int(units)

note = '// Operation 13, gate 52de4385937471f7bfda173297f7859d60fd40d7. Units: 2^-23; root even then odd.\n'
header = note + '#ifndef VMX_SAMPLES_H\n#define VMX_SAMPLES_H\n#include <stdint.h>\n'
rust = note
for op, (name,n) in enumerate([('recip',16384),('root',32768),('log',2048),('exp',32768)]):
    data = [sample(op,i) for i in range(n)]
    rows = ''.join('    ' + ', '.join(map(str,data[i:i+8])) + ',\n' for i in range(0,n,8))
    header += f'\nstatic const uint32_t sample_{name}[{n}] = {{\n' + rows + '};\n'
    storage = 'const' if name == 'log' else 'static'
    rust += f'\n#[rustfmt::skip]\npub {storage} SAMPLE_{name.upper()}: [u32; {n}] = [\n' + rows + '];\n'
Path('vmx_samples.h').write_text(header+'\n#endif\n')
Path('vmx_samples.rs').write_text(rust)
