import re
import struct
import sys
from pathlib import Path


def bits(x):
    return struct.unpack('<I', struct.pack('<f', x))[0]


def scale(g, i):
    op = [0x103, 0x104, 0x105, 0x108, 0x10d, 0x10e, 0x10f, 0x110][g // 2]
    sign = 0 if g & 1 else 0x80000000
    x = sign | 0x800000
    a, b = [(x, 0), (x, 0), (0, x), (x, bits(1)), (x, bits(1)), (x, bits(-1)),
            (x, bits(1)), (x, bits(-1))][g // 2]
    result = 0 if sign and i >= 4 else sign | [0x800000, 0x1000000, 0x1800000, 0][i % 4]
    return [op, a, b, 0, i], result, result, 0 if i == 3 else result, 'Sea-Islands-2361,2550;single.rs:scale'


def vectors(g, i):
    if g < 4:
        x, y, z = [(1, .25, .5), (-1, 0, -0.), (-0., 1, 0), (0, -1, 0),
                   (0, -0., 1), (0, 0, -1), (1, -1, 0), (1, -1, 1)][i]
        def cube(axis):
            if axis == 2:
                row = [5 if z < 0 else 4, -float(x) if z < 0 else x, -float(y), 2*z]
            elif axis == 1:
                row = [3 if y < 0 else 2, x, -float(z) if y < 0 else z, 2*y]
            else:
                row = [1 if x < 0 else 0, z if x < 0 else -float(z), -float(y), 2*x]
            return bits(row[g])
        mag = [abs(x), abs(y), abs(z)]
        main = cube(max(range(3), key=lambda k: (mag[k], k)))
        alt = cube(max(range(3), key=mag.__getitem__))
        return [0x144 + g, bits(x), bits(y), bits(z), 0], None, main, alt, 'Sea-Islands-10908:11018;alternate-X-first'
    if g < 6:
        x = [bits(1), 0x80800000, 0, bits(-0.), bits(-1), 0x800000, bits(-.75), bits(.75)][i]
        answer = [0, bits(1), 0, 0, 0, 0x800000, bits(.25), bits(.75)][i]
        return [0x20 if g == 4 else 0x1a0, x, 0, 0, 0], answer, answer, 0x3f7fffff if i == 1 else answer, 'Sea-Islands-14216,14643;gfx1036-GAPS'
    x = [1, 1, 1, 1, -1, -0., -0., -0.][i]
    z = [1, 0, -0., -1, 1, 1, 1, 1][i]
    mode = [0, 0, 0, 0, 0, 0, 1, 3][i]
    return [0x150, bits(x), bits(2), bits(z), mode], None, bits(2*x) if x else 0, bits(2*x) if z > 0 else 0, 'Sea-Islands-11976:11984;alternate-positive-Z-IEEE'


def require(cond, message):
    if not cond:
        raise ValueError(message)


def report(prefix, root):
    require(prefix in ('scale', 'vectors'), 'unknown test')
    groups = 16 if prefix == 'scale' else 7
    status = (root / (prefix + '-status.txt')).read_bytes()
    data = (root / (prefix + '-results.txt')).read_bytes()
    require(status == b'pending\nsaved\n' * groups + b'ok\n', 'incomplete or failed status')
    require(len(data) == groups * 8 * 117 + 18 and data.endswith(b'454e4421 00000000\n'), 'length/footer')
    rows = []
    for n, raw in enumerate(data[:-18].split(b'\n')[:-1]):
        require(re.fullmatch(rb'(?:[0-9a-f]{8} ){12}[0-9a-f]{8}', raw), 'format')
        row = [int(s, 16) for s in raw.split()]
        g, i = divmod(n, 8)
        inputs, relift, primary, alt, source = (scale if groups == 16 else vectors)(g, i)
        require(row[:10] == [n, *inputs, 0x61420000 + g, 0x62430000 + g, 0xa5a55a5a, 0xa5a55a5a], f'{n}: metadata/marker/control/guard')
        result = row[10]
        require(row[11:] == [result ^ 0xffffffff, groups], f'{n}: altered record')
        require(i or result == primary, f'{n}: baseline failed before scaling; cannot distinguish input from output flush')
        finding = 'other' if result not in (primary, alt) else 'observed'
        if groups == 16 and i == 3:
            finding = {0: 'scale-flush-positive-zero', 0x80000000: 'scale-flush-negative-zero',
                       0x400000: 'subnormal', 0x80400000: 'negative-subnormal'}.get(result, 'other')
        rows.append([*raw.decode().split()[:6], f'{result:08x}', 'n/a' if relift is None else str(result == relift),
                     f'{primary:08x}', str(result == primary), f'{alt:08x}', str(result == alt), finding, source])
    require(len(rows) == 8 * groups, 'row count')
    print('index op x y z mode measured matches_relift reading_X matches_X reading_Y matches_Y finding source'.replace(' ', '\t'))
    for row in rows:
        print(*row, sep='\t')


if __name__ == '__main__':
    try:
        report(sys.argv[1], Path(sys.argv[2]))
    except (IndexError, ValueError, OSError) as error:
        raise SystemExit(str(error))
