import argparse
import bisect
import pathlib
import re
import runpy
import struct
import sys

MASK = (1 << 32) - 1
WIDTH = 1 << 23
PROD = b'RZ2TAB1\0'
TEST = b'RTEST1\0\0'
HEADER = struct.Struct('<8sI32sIII')
PAIR = struct.Struct('<II')
RUN = struct.Struct('<III')
DELTA = struct.Struct('<IIII')


class Builder:
    def __init__(self):
        self.current = [[], []]
        self.index = [[], []]
        self.tables = []
        self.interned = {}
        self.overrides = [[] for _ in range(40)]

    @staticmethod
    def append(runs, first, n, value, step):
        if runs:
            lo, length, initial, slope = runs[-1]
            if lo + length == first and length + n <= MASK:
                slope = slope if length > 1 else (value - initial) & MASK
                if (n == 1 or slope == step) and (initial + length * slope) & MASK == value:
                    runs[-1] = lo, length + n, initial, slope
                    return
        runs.append((first, n, value, step if n > 1 else 0))

    def add(self, kind, tag, mode, first, n, value, step):
        if kind == b'D':
            self.append(self.overrides[tag * 4 + mode], first, n, value, step)
            return
        while n:
            off = first % WIDTH
            take = min(n, WIDTH - off)
            self.append(self.current[tag], off, take, value, step)
            if off + take == WIDTH:
                table = self.current[tag]
                base = table[0][2]
                key = tuple((a, (v - base) & MASK, d) for a, _, v, d in table)
                idx = self.interned.setdefault(key, len(self.tables))
                if idx == len(self.tables):
                    self.tables.append(key)
                self.index[tag].append((idx, base))
                self.current[tag] = []
            value = (value + take * step) & MASK
            first += take
            n -= take

    def encode(self, magic, signature, digest):
        if [len(i) for i in self.index] != [512, 512] or any(self.current):
            raise ValueError('model does not cover the full domain')
        words = sum(map(len, self.tables))
        overrides = sum(map(len, self.overrides))
        yield HEADER.pack(magic, signature, bytes.fromhex(digest), len(self.tables), words, overrides)
        for row in self.index[0] + self.index[1]:
            yield PAIR.pack(*row)
        offset = 0
        for table in self.tables:
            yield PAIR.pack(offset, len(table))
            offset += len(table)
        for table in self.tables:
            for row in table:
                yield RUN.pack(*row)
        offset = 0
        for group in self.overrides:
            yield PAIR.pack(offset, len(group))
            offset += len(group)
        for group in self.overrides:
            for row in group:
                yield DELTA.pack(*row)


class Table:
    def __init__(self, data, magic):
        found, self.signature, self.raw_digest, tables, rows, overrides = HEADER.unpack_from(data)
        if found != magic:
            raise ValueError('table has wrong identity')
        pos = HEADER.size

        def unpack(count, kind):
            nonlocal pos
            end = pos + count * kind.size
            out = list(kind.iter_unpack(data[pos:end]))
            if len(out) != count:
                raise ValueError('short table')
            pos = end
            return out

        self.index = unpack(1024, PAIR)
        directory = unpack(tables, PAIR)
        runs = unpack(rows, RUN)
        self.tables = [runs[a:a+n] for a, n in directory]
        self.starts = [[r[0] for r in t] for t in self.tables]
        self.delta_dir = unpack(40, PAIR)
        overrides = unpack(overrides, DELTA)
        self.overrides = [overrides[a:a+n] for a, n in self.delta_dir]
        self.delta_starts = [[r[0] for r in t] for t in self.overrides]
        if pos != len(data):
            raise ValueError('unexpected trailing table data')

    def baseline_run(self, tag, word):
        exp = word // WIDTH
        off = word % WIDTH
        table, base = self.index[tag * 512 + exp]
        runs = self.tables[table]
        j = bisect.bisect_right(self.starts[table], off) - 1
        first, result, step = runs[j]
        end = runs[j+1][0] if j + 1 < len(runs) else WIDTH
        return (result + (off - first) * step + base) & MASK, step, end - off

    def delta_run(self, tag, mode, word):
        k = tag * 4 + mode
        j = bisect.bisect_right(self.delta_starts[k], word) - 1
        if j < 0:
            return None
        lo, n, result, step = self.overrides[k][j]
        if word >= lo + n:
            return None
        return (result + (word - lo) * step) & MASK, step, lo + n - word

    def compare(self, kind, tag, mode, first, n, value, step):
        get = self.baseline_run if kind == b'R' else lambda a, b: self.delta_run(a, mode, b)
        while n:
            run = get(tag, first)
            if run is None:
                raise ValueError('decoded overlay is missing')
            got, slope, left = run
            take = min(n, left)
            if got != value or (take > 1 and slope != step):
                raise ValueError('decoded run differs from capture')
            value = (value + take * step) & MASK
            first += take
            n -= take


class Compact:
    def __init__(self, source):
        self.curves = []
        for tag, exponent in ((0, 1), (1, 1), (1, 2)):
            base = source.baseline_run(tag, exponent * WIDTH)[0]
            values = []
            for slot in range(4096):
                word = exponent * WIDTH + slot * 2048
                value = source.baseline_run(tag, word)[0]
                diff = base - value
                if diff < 0 or diff % 2048 or diff // 2048 >= 65536:
                    raise ValueError('mantissa curve does not fit the compact encoding')
                values.append(diff // 2048)
            self.curves.append(values)

    def run(self, tag, x):
        sign = x & 0x80000000
        exponent = (x >> 23) & 255
        mantissa = x & 0x7fffff
        left = WIDTH - mantissa
        if exponent == 0:
            return sign | 0x7f800000, 0, left
        if exponent == 255:
            if tag and sign:
                return 0xffc00000 | mantissa, 1, (mantissa | 0x3fffff) - mantissa + 1
            if mantissa == 0:
                return sign, 0, 1
            return sign | 0x7fc00000 | mantissa, 1, (mantissa | 0x3fffff) - mantissa + 1
        if tag and sign:
            return 0xffc00000, 0, left
        if not tag and exponent >= 253:
            return sign, 0, left
        if not tag:
            curve, base = 0, 0x7efff000 - (exponent << 23)
        elif exponent & 1:
            curve, base = 1, 0x5efff800 - (exponent // 2 << 23)
        else:
            curve, base = 2, 0x5f350000 - (exponent // 2 << 23)
        return sign | (base - self.curves[curve][mantissa >> 11] * 2048), 0, 2048 - (mantissa & 2047)

    def compare(self, kind, tag, mode, first, n, value, step):
        if kind != b'R' or mode != 0:
            raise ValueError('compact encoding requires all forms and modes to agree')
        while n:
            got, slope, left = self.run(tag, first)
            take = min(n, left)
            if got != value or (take > 1 and slope != step):
                raise ValueError(f'compact table differs from capture at op {tag} word {first:08x}')
            n -= take
            first += take
            value = (value + take * step) & MASK

    def c_header(self):
        out = ['static const uint16_t zen2_approx_curves[3][4096] = {\n']
        for curve in self.curves:
            out.append('    {\n')
            for i in range(0, len(curve), 16):
                out.append('        ' + ', '.join(map(str, curve[i:i+16])) + ',\n')
            out.append('    },\n')
        out.append('};\n')
        return ''.join(out)


def validate_path(p, test, callback):
    local = pathlib.Path(__file__).with_name('audit-zen2-capture.py')
    validate = runpy.run_path(str(local))['validate']
    with p.open('rb') as f:
        return validate(f, test, callback)


def main():
    p = argparse.ArgumentParser()
    p.add_argument('input', type=pathlib.Path, help='uncompressed captured stdout')
    p.add_argument('output', type=pathlib.Path, help='new table; refuses to overwrite')
    p.add_argument('--signature', required=True, help='exact CPUID EAX, hexadecimal')
    p.add_argument('--sha256', required=True, help='SHA-256 of uncompressed stdout')
    p.add_argument('--c-header', type=pathlib.Path, help='also generate the compact production C coefficients')
    p.add_argument('--test-table', action='store_true', help='accept only test-build output and make a non-production table')
    opts = p.parse_args()
    if not re.fullmatch(r'[0-9a-fA-F]{8}', opts.signature) or not re.fullmatch(r'[0-9a-fA-F]{64}', opts.sha256):
        raise ValueError('invalid signature or checksum format')
    if opts.output.exists():
        raise ValueError('output already exists')
    if opts.test_table and not opts.output.name.endswith('.test.bin'):
        raise ValueError('test output must use .test.bin')
    if opts.c_header and (opts.test_table or opts.c_header.exists() or opts.c_header == opts.output):
        raise ValueError('production header output must be a distinct new path, not from test data')
    b = Builder()
    signature, count, _, sse, _, digest = validate_path(opts.input, opts.test_table, b.add)
    if signature != int(opts.signature, 16) or digest != opts.sha256.lower():
        raise ValueError('capture differs from expected signature or checksum')
    magic = TEST if opts.test_table else PROD
    data = b''.join(b.encode(magic, signature, digest))
    verification = Table(data, magic)
    compact = Compact(verification) if opts.c_header else None

    def compare(*args):
        verification.compare(*args)
        if compact:
            compact.compare(*args)

    checked = validate_path(opts.input, opts.test_table, compare)
    if checked[0] != signature or checked[-1] != digest:
        raise ValueError('capture changed during verification')
    with opts.output.open('xb') as target:
        target.write(data)
    if compact:
        with opts.c_header.open('x', encoding='ascii', newline='\n') as target:
            target.write(compact.c_header())
    print(f"{'TEST ONLY' if opts.test_table else 'Zen 2'}: {count} inputs, {len(b.tables)} unique exponent tables, {sse} SSE4a overrides, {len(data)} bytes")


if __name__ == '__main__':
    try:
        main()
    except (StopIteration, ValueError, OSError) as exc:
        sys.exit(f'cannot generate table: {exc}')
