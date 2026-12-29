import re
import struct
import subprocess
import sys
from pathlib import Path

from check_readings import SUITES


OPS = {0x103: 'add', 0x104: 'sub', 0x105: 'subrev', 0x108: 'mul', 0x10d: 'min_legacy',
       0x10e: 'max_legacy', 0x10f: 'min', 0x110: 'max', 0x144: 'cubeid', 0x145: 'cubesc',
       0x146: 'cubetc', 0x147: 'cubema', 0x150: 'mullit', 0x1a0: 'fract'}


def disassemble(lo, hi):
    if lo == 0x7e004101:
        assert hi == 0xbf800000
        return 'v_fract_f32_e32 v0, v1', 4
    op = (lo >> 17) & 0x1ff
    count = 1 if op == 0x1a0 else 2 if op < 0x144 else 3
    regs = [(hi >> (9 * k)) & 511 for k in range(count)]
    assert all(256 <= r < 512 for r in regs)
    inst = 'v_' + OPS[op] + '_f32' + ('_e64' if count < 3 else '')
    sources = ', '.join(f'v{r - 256}' for r in regs)
    clamp = ' clamp' if lo & 2048 else ''
    omod = ['', ' mul:2', ' mul:4', ' div:2'][(hi >> 27) & 3]
    return f'{inst} v{lo & 255}, {sources}{clamp}{omod}', 8


def audit(prefix):
    groups, case = SUITES[prefix]
    data = Path('slots.bin').read_bytes()
    assert len(data) == groups * 512
    lines, binary = [], []
    for g in range(groups):
        words = struct.unpack_from('<128I', data, g * 512)
        for i in range(8):
            c = case(g, i)[0]
            if prefix == 'unordered':
                start = 5 + i * 14
                assert words[start:start+6] == (0x7e000280, 0x7e0202ff, c[1], 0x7e040280, 0x7e0602ff, c[2])
                wide = g >= 4
                ext = 'x' if g & 2 else ''
                pred = 'u' if i else 'eq'
                regs = 'v[0:1], v[2:3]' if wide else 'v1, v3'
                lines.append(f'v_cmp{ext}_{pred}_f{64 if wide else 32}_e{64 if g & 1 else 32} vcc, {regs}')
                binary.append(struct.pack('<II', *words[start+6:start+8])[:8 if g & 1 else 4])
                assert g & 1 or words[start+7] == 0xbf800000
                assert words[start+8:start+14] == (0xbf800004, 0xbefe0481, 0x7e00026a, 0xe0700000 + i*4, 0x80000000, 0xbf8c0000)
                continue
            start = 5 + i * 11
            assert list(words[start:start+6]) == [0x7e0202ff, c[1], 0x7e0402ff, c[2], 0x7e0602ff, c[3]]
            lo, hi = words[start+6:start+8]
            inst, size = disassemble(lo, hi)
            assert (0x20 if size == 4 else (lo >> 17) & 511) == c[0]
            assert size == 4 or ((hi >> 27) & 3) + ((lo >> 9) & 4) == c[4]
            assert words[start+8:start+11] == (0xe0700000 + i*4, 0x80000000, 0xbf8c0000)
            lines.append(inst)
            binary.append(struct.pack('<II', lo, hi)[:size])
    asm = subprocess.check_output(['llvm-mc', '-triple=amdgcn', '-mcpu=bonaire', '-show-encoding'],
                                  input='\n'.join(lines) + '\n', text=True)
    encoded = [bytes(int(x, 16) for x in line.split(',')) for line in re.findall(r'encoding: \[([^]]+)\]', asm)]
    assert binary == encoded
    Path('gfx7.txt').write_text(asm)
    print(f'{len(lines)} GFX7 instructions disassembled and reassembled exactly with llvm-mc bonaire')


if __name__ == '__main__':
    audit(sys.argv[1])
