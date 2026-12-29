"""Author an MBC6 cartridge that colors its first frame by flash state."""

import runpy
import sys
from pathlib import Path

root = Path(__file__).resolve().parents[3]
gen = runpy.run_path(str(root / 'runtime/guests/gb/devtests/gen_roms.py'))
code = bytearray.fromhex('f3 af e040 ea0098 ea0080 ea0180')


def store(address, value):
    code.extend((0x3e, value, 0xea, address & 255, address >> 8))


for address, value in [(0x0c00, 1), (0x1000, 1), (0x2000, 1), (0x2800, 8), (0x3000, 2), (0x3800, 8)]:
    store(address, value)
code.extend((0x06, 0, 0xfa, 0x37, 0x40, 0xfe, 0x6c, 0x28, 32, 0x06, 3))
for address, value in [(0x7555, 0xaa), (0x4aaa, 0x55), (0x7555, 0xa0), (0x4037, 0x6c), (0x4037, 0), (0x4000, 0xf0)]:
    store(address, value)
code.extend((0xfa, 0x37, 0x40, 0xfe, 0x6c, 0x28, 2, 0x06, 1, 0x78, 0xe0, 0x47, 0x3e, 0x91, 0xe0, 0x40, 0x18, 0xfe))
Path(sys.argv[1]).write_bytes(gen['cartridge']([(0, bytes([0xd3]) * 0x100), (0x150, code)], cart_type=0x20, ram_size=3))
