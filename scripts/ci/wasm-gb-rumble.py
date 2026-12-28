"""Build a lifted MBC5 program and check its WASI rumble transport."""

from pathlib import Path
import runpy
import subprocess
import sys

from check_gb_device_symbols import check_wasm

root = Path(__file__).resolve().parents[2]
gen = runpy.run_path(str(root / 'runtime/guests/gb/devtests/gen_roms.py'))
write, load = gen['write'], gen['load']

def check(address, value):
    return load(address) + bytes((0xFE, value, 0xC2, 0, 3))

def idle(palette):
    return write(0xFF47, palette) + write(0xFF40, 0x91) + bytes.fromhex('18fe')

code = bytes.fromhex('f3') + write(0xFF40, 0) + write(0, 0x0A)
for address in range(0x8000, 0x8010):
    code += write(address, 0xF0)
code += write(0x9800, 0)
code += write(0x4000, 2) + write(0xA000, 0x62)
code += write(0x4000, 3) + write(0xA000, 0x73)
code += write(0x4000, 0x0B) + check(0xA000, 0x73)
code += write(0x5FFF, 0x0A) + check(0xA000, 0x62)
code += write(0x4000, 2) + check(0xA000, 0x62)
code += write(0x4000, 3) + check(0xA000, 0x73)
assert 0x150 + len(code) + len(idle(0xE4)) < 0x300
rom = bytearray(gen['cartridge']([(0x150, code + idle(0xE4)), (0x300, idle(0))]))
rom[0x147] = 0x1D
rom[0x149] = 3
rom[0x14D] = (-sum(rom[0x134:0x14D]) - 0x19) & 0xFF
work = Path(sys.argv[2]).resolve()
work.mkdir(parents=True, exist_ok=True)
source = work / 'rumble.gb'
source.write_bytes(rom)
cli = [str(Path(sys.argv[1]).resolve()), '--runtime-dir', str(root / 'runtime'), '--cache-dir', str(work / 'cache')]
for args in [('import', str(source)), ('build', '--target', 'wasm32-wasip1')]:
    subprocess.run(cli + list(args), cwd=work, check=True)
module = work / 'program.wasm'
check_wasm(module)
subprocess.run(['node', str(root / 'runtime/host/wasm/tests/gb-rumble.mjs'), str(module)], check=True)
