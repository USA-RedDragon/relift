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


def nan(word):
    return (word & 0x7fffffff) > 0x7f800000


def same(a, b):
    return a == b or (nan(a) and nan(b))


def value(word):
    return struct.unpack('<f', struct.pack('<I', word))[0]


def rounded(x):
    try:
        return bits(x)
    except OverflowError:
        return bits(float('-inf') if x < 0 else float('inf'))


def modified(word, mode, normalize=True):
    if mode & 3:
        word = rounded(value(word) * [1, 2, 4, .5][mode & 3])
        if normalize and value(word) == 0:
            word = 0
    if mode >= 4 and not nan(word):
        word = bits(min(1., max(0., value(word))))
    return word


def lighting(g, i):
    one, two, half = bits(1), bits(2), bits(.5)
    if not i:
        return [0x150, one, two, one, 0], None, two, two, 'measured-control'
    if g < 24:
        inf, neginf, maximum, low = 0x7f800000, 0xff800000, 0x7f7fffff, 0xff7fffff
        q, s = 0x7fc12345, 0x7f812345
        cases = [(half, y, one) for y in (low, neginf, q, s, low - 1)]
        cases += [(one, two, z) for z in (q, q | 2**31, s, s | 2**31, inf, neginf, 0x00800000, 0x80800000)]
        cases += [(maximum, two, one), (low, two, one), (0, inf, one), (0, neginf, one),
                  (inf, 0, one), (neginf, 0, one), (one, inf, one), (q, 0, one)]
        a, b, c = cases[g % 3 * 7 + i - 1]
        mode = g // 3
        x, y, z = map(value, (a, b, c))
        prod = rounded(x * y)
        legacy = 0 if x == 0 or y == 0 else prod
        sentinel = b in (low, neginf) or nan(b) or not z > 0
        primary = modified(low if sentinel else legacy, mode)
        other = modified(prod, mode, False)
        return [0x150, a, b, c, mode], None, primary, other, 'Evergreen-9-152+CI-zero;IEEE-product'
    if g < 26:
        a = [0x80800001, 0x81000000, 0xb2ffffff, 0xb3000000, 0xb3000001, 0xb3800000, 0x807fffff][i-1]
        diff = 0 if a == 0x807fffff else bits(1 + value(a))
        cap = min(diff, 0x3f7fffff)
        return [0x20 if g == 24 else 0x1a0, a, 0, 0, 0], cap, cap, diff, 'PS4-endpoint;CI-subtraction'
    x = one if g == 26 else 0
    z = [0, bits(-1), bits(-1), bits(-0.)][g-26]
    raw = 0 if g == 26 else bits(-0.)
    main = modified(raw, i)
    alt = modified(raw, i, False)
    return [0x144 + g - 26, x, 0, z, i], main, main, alt, 'CI-CUBE+PS4-zero;IEEE-scale'


def unordered(g, i):
    one, two, quiet, signaling = ((0x3ff00000, 0x40000000, 0x7ff81234, 0x7ff01234) if g >= 4 else
                                  (0x3f800000, 0x40000000, 0x7fc12345, 0x7f812345))
    a, b = [(one, one), (one, two), (quiet, one), (one, quiet), (signaling, one),
            (one, signaling), (quiet, quiet), (signaling, quiet)][i]
    op = (g // 2) * 16 + (8 if i else 2)
    return [op, a, b, 0, g % 2], None, int(i != 1), int(i < 6), 'Sea-Islands-ch6-vs-12-109'


SUITES = {'unordered': (8, unordered), 'scale': (16, scale), 'vectors': (7, vectors), 'lighting': (30, lighting)}


def require(cond, message):
    if not cond:
        raise ValueError(message)


def report(prefix, root):
    require(prefix in SUITES, 'unknown test')
    groups, case = SUITES[prefix]
    status = (root / (prefix + '-status.txt')).read_bytes()
    data = (root / (prefix + '-results.txt')).read_bytes()
    require(status == b'pending\nsaved\n' * groups + b'ok\n', 'incomplete or failed status')
    require(len(data) == groups * 8 * 117 + 18 and data.endswith(b'454e4421 00000000\n'), 'length/footer')
    rows = []
    for n, raw in enumerate(data[:-18].split(b'\n')[:-1]):
        require(re.fullmatch(rb'(?:[0-9a-f]{8} ){12}[0-9a-f]{8}', raw), 'format')
        row = [int(s, 16) for s in raw.split()]
        g, i = divmod(n, 8)
        inputs, relift, primary, alt, source = case(g, i)
        require(row[:10] == [n, *inputs, 0x61420000 + g, 0x62430000 + g, 0xa5a55a5a, 0xa5a55a5a], f'{n}: metadata/marker/control/guard')
        result = row[10]
        require(row[11:] == [result ^ 0xffffffff, groups], f'{n}: altered record')
        require(i or result == primary, f'{n}: baseline failed')
        finding = 'other' if not (same(result, primary) or same(result, alt)) else 'observed'
        if prefix == 'unordered' and finding != 'other':
            finding = 'control' if not i else 'both' if primary == alt else 'ch6' if result == primary else '12-109'
        if groups == 16 and i == 3:
            finding = {0: 'scale-flush-positive-zero', 0x80000000: 'scale-flush-negative-zero',
                       0x400000: 'subnormal', 0x80400000: 'negative-subnormal'}.get(result, 'other')
        rows.append([*raw.decode().split()[:6], f'{result:08x}', 'n/a' if relift is None else str(same(result, relift)),
                     f'{primary:08x}', str(same(result, primary)), f'{alt:08x}', str(same(result, alt)), finding, source])
    require(len(rows) == 8 * groups, 'row count')
    print('index op x y z mode measured matches_relift reading_X matches_X reading_Y matches_Y finding source'.replace(' ', '\t'))
    for row in rows:
        print(*row, sep='\t')


if __name__ == '__main__':
    try:
        report(sys.argv[1], Path(sys.argv[2]))
    except (IndexError, ValueError, OSError) as error:
        raise SystemExit(str(error))
