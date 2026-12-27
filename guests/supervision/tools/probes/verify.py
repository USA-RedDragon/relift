#!/usr/bin/env python3
import argparse
from pathlib import Path

from py65.devices.mpu65c02 import MPU

from build import BUS_ROWS


class Memory:
    def __init__(self, rom):
        assert len(rom) == 0x8000
        self.bytes = bytearray([0xCD]) * 0x8000 + rom
        self.io = []

    def __getitem__(self, addr):
        return self.bytes[addr]

    def __setitem__(self, addr, value):
        assert addr < 0x8000, f"write into ROM at ${addr:04x}"
        self.bytes[addr] = value
        if 0x2000 <= addr < 0x2030:
            self.io.append((addr, value))


def open_cart(root, name):
    memory = Memory((root / f"{name}.sv").read_bytes())
    assert memory[0xFFFC] == 0 and memory[0xFFFD] == 0xC0
    for vec in (0xFFFA, 0xFFFE):
        assert memory[memory[vec] | memory[vec + 1] << 8] == 0x40
    return MPU(memory=memory, pc=None), memory


def run_static(root, name):
    cpu, mem = open_cart(root, name)
    for _ in range(120_000):
        start = cpu.pc
        cpu.step()
        if start == cpu.pc:
            assert mem[start] == 0x80 and mem[start + 1] == 0xFE
            assert mem[0x2026] == 8
            return mem
    raise AssertionError(f"{name} never settled")


def verify_bus(root):
    mem = run_static(root, "bus")
    for row, addr in enumerate(BUS_ROWS):
        value = 0x78 if addr == 0xC000 else 0xCD
        indexed = value if addr & 255 != 255 else 0
        repeat = value if addr in (0x2030, 0x6000) else 0
        base = 0x0200 + 4 * row
        assert tuple(mem.bytes[base:base + 4]) == (value, value, indexed, repeat), hex(addr)
        for col in range(4):
            bits = f"{mem[base + col]:08b}"
            expected = bytes(0xFF if bit == "1" else 0x55 for bit in bits)
            for y in range(5):
                start = 0x4000 + (5 + row * 10 + y) * 48 + 1 + col * 10
                assert mem.bytes[start:start + 8] == expected, (hex(addr), col, y)
    assert (mem[0x1F30], mem[0x5F00]) == (0x5A, 0x5A)


def verify_lcd(root):
    for width in (0xA0, 0xC3, 0xC4, 0xFF):
        for x, y in ((0, 0), *((x, 0xA9) for x in (0x1F, 0x23, 0x27, 0xC3))):
            for part in ("low", "high"):
                mem = run_static(root, f"lcd-{width:02x}-{x:02x}-{y:02x}-{part}")
                assert mem.bytes[0x2000:0x2004] == bytes((width, 0xA0, x, y))
                expected = bytes(i & 255 if part == "low" else i >> 8 for i in range(0x2000))
                assert mem.bytes[0x4000:0x6000] == expected


def verify_greys(root):
    for rotation in range(4):
        mem = run_static(root, f"greys-{rotation}")
        expected = b"".join(bytes([((patch + rotation) % 4) * 0x55]) * 10 for patch in range(4))
        for y in range(160):
            start = 0x4000 + y * 48
            assert mem.bytes[start:start + 40] == expected, (rotation, y)


def verify_dma(root, markers):
    for display in ("on", "off"):
        for count in (16, 32):
            stamps = []
            for phase in range(6):
                name = f"dma-{display}-{count}-{phase}"
                cpu, mem = open_cart(root, name)
                for _ in range(250_000):
                    start = cpu.pc
                    cpu.step()
                    if mem[0x200D] == 0x80:
                        assert markers[name] == (start, cpu.pc)
                        assert mem[0x2026] == (8 if display == "on" else 0)
                        assert mem.bytes[0x2008:0x200D] == bytes((0, 0xE0, 0, 0x40, count // 16))
                        assert mem.bytes[0xE000:0xE020] == bytes(range(32))
                        assert mem.bytes[0x4000:0x6000] == bytes([255]) * 0x2000
                        assert mem[0x0300] == 0x86 and mem[0x0301] == 0xCD
                        stamps.append(cpu.processorCycles)
                        cpu.step()
                        cpu.step()
                        assert mem[0x0301] == 0x79
                        break
                else:
                    raise AssertionError(f"{name} never triggered")
            assert [(clock - stamps[0]) % 6 for clock in stamps] == list(range(6)), stamps
            print(f"{display} {count}: phase offsets {[(clock - stamps[0]) for clock in stamps]}")


def verify_sound(root):
    cpu, mem = open_cart(root, "sound")
    events = []
    n = 0
    wanted = [0x6F, 0, *range(0x60, 0x70), 0]
    sequence = [(reg, value) for reg in (0x2016, 0x2012) for value in wanted]
    for _ in range(14_000_000):
        cpu.step()
        if len(mem.io) == n:
            continue
        n = len(mem.io)
        addr, value = mem.io[-1]
        if addr in (0x2016, 0x2012) and (events or value != 0):
            events.append((addr, value, cpu.processorCycles))
            if len(events) == len(sequence):
                break
    assert [(addr, v) for addr, v, _ in events] == sequence
    for a, b in zip(events, events[1:]):
        assert b[2] - a[2] > 300_000, (a, b)
    assert mem.bytes[0x2010:0x2012] == mem.bytes[0x2014:0x2016] == bytes((124, 0))
    assert mem[0x201C] == mem[0x202A] == 0


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Check probe stimuli on the Py65 65C02, not Supervision hardware")
    parser.add_argument("input", type=Path)
    parser.add_argument("markers", type=Path)
    args = parser.parse_args()
    markers = {}
    for line in args.markers.read_text().splitlines():
        name, first, second = line.split()
        markers[name] = (int(first, 16), int(second, 16))
    assert len(markers) == 24
    verify_bus(args.input)
    verify_lcd(args.input)
    verify_greys(args.input)
    verify_dma(args.input, markers)
    verify_sound(args.input)
    print("70 cartridges: CPU stimuli verified, no hardware behavior tested")
