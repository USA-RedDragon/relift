from pathlib import Path
import ctypes, struct

def bits(x):
    return struct.unpack('<I',struct.pack('<f',x))[0]

assert Path('vmx_samples.h').exists(), 'Missing sample header'
assert Path('vmx_samples.rs').exists(), 'Missing sample constants'
header = Path('vmx_samples.h').read_text()
rust = Path('vmx_samples.rs').read_text()
gate = ctypes.CDLL('./scratch/call.so')
query = gate.query
query.restype = ctypes.c_uint32
query.argtypes = [ctypes.c_uint32] * 2
for x,expected in [(0x80000000,[0xff800000]*3+[0x3f800000]),
                   (0x7f800000,[0,0,0x7f800000,0x7f800000]),
                   (0xff800000,[0x80000000,0x7fc00000,0x7fc00000,0]),
                   (0x7f800001,[0x7fc00001]*4)]:
    assert [query(op,x) for op in range(4)] == expected, 'operation 13 argument order'
    assert [query(x,op) for op in range(4)] == [0x3f800000]*4, 'reversed arguments'
assert hasattr(gate,'query_nj'), 'NJ probe missing'
nj = gate.query_nj
nj.restype = ctypes.c_uint32
nj.argtypes = [ctypes.c_uint32]*2
for x in (0x007fffff,0x807fffff):
    assert all(nj(op,x)==query(op,x & 0x80000000) for op in range(4))
    assert all(query(op,x)!=nj(op,x) for op in range(3))
for x in (0x7f7fffff,0xff7fffff):
    assert 0 < (query(0,x)&0x7fffffff) < 0x800000
    assert nj(0,x)==x & 0x80000000
print('selector-first, reversed-order controls and NJ input/output checks passed')
for op,(name,n) in enumerate([('recip',16384),('root',32768),('log',2048),('exp',32768)]):
    cs = header.split(f'static const uint32_t sample_{name}[{n}] = {{')[1].split('};')[0]
    storage = 'const' if name == 'log' else 'static'
    rs = rust.split(f'{storage} SAMPLE_{name.upper()}: [u32; {n}] = [')[1].split('];')[0]
    c,r = [[int(v,0) for v in s.split(',') if v.strip()] for s in (cs,rs)]
    assert len(c) == n and c == r
    for i,v in enumerate(c):
        assert 0 <= v <= 2**23
        fraction = v/2**23
        if op == 0:
            x = -4*(1 + (i+1)/16384 - 2**-23)
            y = -(1+fraction)/8
        elif op == 1:
            x = (4 if i < 16384 else 8)*(1 + (i%16384+1)/16384 - 2**-23)
            y = (1+fraction)/4
        elif op == 2:
            x = 2*(1 + (i+1)/2048 - 2**-23)
            y = 1+fraction
        else:
            x = i/32768 - 3
            y = (1+fraction)/8
        actual = query(op,bits(x))
        assert actual == bits(y), (name,i,x,hex(actual),hex(bits(y)))
    print(name,n,'C/Rust equal, alternate gate probes passed')
