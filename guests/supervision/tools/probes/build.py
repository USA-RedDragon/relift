#!/usr/bin/env python3
import argparse
from pathlib import Path


class Cart:
    def __init__(self):
        self.code = bytearray()
        self.emit(0x78, 0xD8, 0xA2, 0xFF, 0x9A)
        for addr in (0x2026, 0x2012, 0x2013, 0x2016, 0x2017, 0x201C, 0x202A):
            self.set(addr, 0)
        for addr, value in enumerate((0xA0, 0xA0, 0, 0), 0x2000):
            self.set(addr, value)

    def pc(self):
        return 0xC000 + len(self.code)

    def emit(self, *data):
        self.code.extend(data)

    def absolute(self, opcode, addr):
        self.emit(opcode, addr & 255, addr >> 8)

    def branch(self, opcode, target):
        offset = target - self.pc() - 2
        if not -128 <= offset <= 127:
            raise ValueError(f"branch at {self.pc():04x} is out of range")
        self.emit(opcode, offset & 255)

    def set(self, addr, value):
        self.emit(0xA9, value)
        self.absolute(0x8D, addr)

    def display(self):
        self.set(0x2026, 8)

    def fill(self, inner):
        self.set(0, 0)
        self.set(1, 0x40)
        self.emit(0xA0, 0)
        loop = self.pc()
        inner()
        self.emit(0x91, 0, 0xC8)
        self.branch(0xD0, loop)
        self.emit(0xE6, 1, 0xA5, 1, 0xC9, 0x60)
        self.branch(0xD0, loop)

    def wait_routine(self):
        body = (0xA2, 0, 0xCA, 0xD0, 0xFD, 0x88, 0xD0, 0xFA, 0x60)
        self.absolute(0x4C, self.pc() + 3 + len(body))
        start = self.pc()
        self.emit(*body)
        return start

    def wait(self, routine, pages):
        self.emit(0xA0, pages)
        self.absolute(0x20, routine)

    def image(self):
        self.emit(0x80, 0xFE)
        irq = self.pc()
        self.emit(0x40)
        if len(self.code) > 0x3FFA:
            raise ValueError("diagnostic does not fit its bank")
        rom = bytearray([0xFF]) * 0x8000
        rom[0x4000:0x4000 + len(self.code)] = self.code
        rom[0x7FFA:] = irq.to_bytes(2, "little") + b"\x00\xC0" + irq.to_bytes(2, "little")
        return rom


BUS_ROWS = (0x2020, 0x202F, 0x2030, 0x2040, 0x2060, 0x2120, 0x3020,
            0x3000, 0x3FFF, 0x6000, 0x6020, 0x6120, 0x7000, 0x7FFF, 0xC000)


def bus(c):
    c.fill(lambda: c.emit(0xA9, 0))
    c.set(0x1F30, 0xA5)
    c.set(0x5F00, 0xA5)
    for row, addr in enumerate(BUS_ROWS):
        base = 0x0200 + row * 4
        c.absolute(0xAD, addr)
        c.absolute(0x8D, base)
        c.emit(0xA2, min(addr & 255, 7))
        c.absolute(0xBD, addr - min(addr & 255, 7))
        c.absolute(0x8D, base + 1)
        if addr & 255 != 255:
            c.emit(0xA2, (addr & 255) + 1)
            c.absolute(0xBD, addr - (addr & 255) - 1)
            c.absolute(0x8D, base + 2)
        else:
            c.set(base + 2, 0)
        if addr in (0x2030, 0x6000):
            c.set((addr & 255) | ((addr - 0x100) & 0xFF00), 0x5A)
            c.emit(0xA2, (addr & 255) + 1)
            c.absolute(0xBD, addr - (addr & 255) - 1)
            c.absolute(0x8D, base + 3)
        else:
            c.set(base + 3, 0)
    for row, _ in enumerate(BUS_ROWS):
        for col in range(4):
            vram = 0x4000 + (5 + row * 10) * 48 + 1 + col * 10
            c.absolute(0xAD, 0x0200 + row * 4 + col)
            c.emit(0x85, 2, 0xA2, 0)
            loop = c.pc()
            c.emit(0x06, 2, 0xA9, 0x55, 0x90, 2, 0xA9, 0xFF)
            for y in range(5):
                c.absolute(0x9D, vram + 48 * y)
            c.emit(0xE8, 0xE0, 8)
            c.branch(0xD0, loop)
    c.display()


def lcd(c, width, x, y, part):
    if part == "low":
        c.fill(lambda: c.emit(0x98))
    else:
        c.fill(lambda: c.emit(0xA5, 1, 0x29, 31))
    c.set(0x2000, width)
    c.set(0x2002, x)
    c.set(0x2003, y)
    c.display()


def greys(c, rotation):
    c.set(0, 0)
    c.set(1, 0x40)
    line = c.pc()
    c.emit(0xA0, 0)
    for patch in range(4):
        c.emit(0xA9, ((patch + rotation) % 4) * 0x55, 0xA2, 10)
        paint = c.pc()
        c.emit(0x91, 0, 0xC8, 0xCA)
        c.branch(0xD0, paint)
    c.emit(0xA5, 0, 0x18, 0x69, 48, 0x85, 0)
    c.branch(0x90, c.pc() + 4)
    c.emit(0xE6, 1, 0xA5, 1, 0xC9, 0x5E)
    c.branch(0x90, line)
    c.display()


def dma(c, on, phase, length):
    wait = c.wait_routine()
    c.fill(lambda: c.emit(0xA9, 0xFF))
    if on:
        c.display()
    c.wait(wait, 255)
    loop = c.pc()
    for addr, value in enumerate((0, 0xE0, 0, 0x40, length), 0x2008):
        c.set(addr, value)
    c.emit(0xA9, 0x86)
    c.absolute(0x8D, 0x0300)
    if phase in (1, 3, 5):
        c.emit(0x24, 0)
    for _ in range((0, 2, 1, 0, 2, 1)[phase]):
        c.emit(0xEA)
    c.emit(0xA9, 0x80)
    trigger = c.pc()
    c.absolute(0x8D, 0x200D)
    c.set(0x0301, 0x79)
    c.wait(wait, 3)
    c.absolute(0x4C, loop)
    rom = c.image()
    rom[0x6000:0x6020] = bytes(range(32))
    return rom, trigger


def sound(c):
    wait = c.wait_routine()
    for reg in (0x2010, 0x2014):
        c.set(reg, 124)
        c.set(reg + 1, 0)
    restart = c.pc()
    for reg in (0x2016, 0x2012):
        c.set(reg, 0x6F)
        c.wait(wait, 255)
        c.wait(wait, 255)
        c.set(reg, 0)
        c.wait(wait, 255)
        for level in range(16):
            c.set(reg, 0x60 | level)
            c.wait(wait, 255)
            c.wait(wait, 255)
        c.set(reg, 0)
        for _ in range(5):
            c.wait(wait, 255)
    c.absolute(0x4C, restart)


def build(output):
    output.mkdir(parents=True, exist_ok=True)

    def write(name, rom):
        (output / f"{name}.sv").write_bytes(rom)

    c = Cart()
    bus(c)
    write("bus", c.image())
    for width in (0xA0, 0xC3, 0xC4, 0xFF):
        for x, y in ((0, 0), *((x, 0xA9) for x in (0x1F, 0x23, 0x27, 0xC3))):
            for part in ("low", "high"):
                c = Cart()
                lcd(c, width, x, y, part)
                write(f"lcd-{width:02x}-{x:02x}-{y:02x}-{part}", c.image())
    for rotation in range(4):
        c = Cart()
        greys(c, rotation)
        write(f"greys-{rotation}", c.image())
    for on in (False, True):
        for length in (1, 2):
            for phase in range(6):
                rom, trigger = dma(Cart(), on, phase, length)
                name = f"dma-{'on' if on else 'off'}-{length * 16}-{phase}"
                write(name, rom)
                print(f"{name}\t{trigger:04X}\t{trigger + 3:04X}")
    c = Cart()
    sound(c)
    write("sound", c.image())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Build original Watara Supervision measurement cartridges")
    parser.add_argument("output", type=Path)
    build(parser.parse_args().output)
