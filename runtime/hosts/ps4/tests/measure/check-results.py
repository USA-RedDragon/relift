"""Check a saved signed-zero capture. Exit 0 complete, 1 invalid, 2 incomplete."""
import re
import sys
from pathlib import Path

NEG = 0x80000000
ONE = 0x3f800000
OPS = [(0x103, NEG, NEG), (0x104, NEG, 0), (0x105, 0, NEG), (0x108, NEG, ONE),
       (0x10d, NEG, ONE), (0x10e, NEG, NEG | ONE), (0x10f, NEG, ONE),
       (0x110, NEG, NEG | ONE), (0x1a1, NEG, 0), (0x1a2, NEG, 0),
       (0x1a3, NEG, 0), (0x1a4, NEG, 0)]


def check(data):
    lines = data.split(b'\n')
    tail = lines.pop()
    n = 0
    signs = []
    for pos, line in enumerate(lines):
        if re.fullmatch(rb'454e4421 [0-9a-f]{8}', line):
            if pos + 1 != len(lines) or tail:
                return 1, 'trailing bytes after status'
            status = int(line[9:], 16)
            if status or n != 96:
                return 2, f'{n}/96: status {status}; no complete verdict'
            return 0, '96/96 complete; signs in OMOD order 1,2,4,0.5 without then with clamp'
        if n == 96 or not re.fullmatch(rb'(?:[0-9a-f]{8} ){8}[0-9a-f]{8}', line):
            return 1, f'{n}/96: malformed line'
        *fields, marker, control, value = [int(x, 16) for x in line.split()]
        op, x, y = OPS[n // 8]
        if fields != [n, op, x, y, n % 4, n // 4 % 2]:
            return 1, f'{n}/96: metadata mismatch'
        if marker != 0x47525000 + n // 8 or control != 0x12345678 + n // 8:
            return 1, f'{n}/96: shader identity mismatch'
        if value not in (0, NEG):
            return 1, f'{n}/96: nonzero result {value:08x}'
        if n % 8 == 0 and value != NEG:
            return 1, f'{n}/96: baseline not negative zero'
        signs.append('-0' if value == NEG else '+0')
        n += 1
        if n % 8 == 0:
            print(f'vop3:0x{op:x}', *signs[:4], '|', *signs[4:])
            signs.clear()
    return 2, f'{n}/96: incomplete, {n//8} full groups; no success footer'


if __name__ == '__main__':
    if len(sys.argv) != 2:
        raise SystemExit('usage: python3 -B check-results.py results.txt')
    try:
        with Path(sys.argv[1]).open('rb') as src:
            rc, message = check(src.read(8192))
    except OSError as error:
        raise SystemExit(str(error)) from error
    print(message)
    raise SystemExit(rc)
