#!/usr/bin/env python3
"""Writes the ROMs of the local cases of ci_cases.toml into a directory.

  python3 -I gen_roms.py DIR

Each ROM is a few hundred bytes of hand-assembled SM83 on a 32 KiB cartridge
with no mapper, ending in the mooneye pass protocol (B, C, D, E, H, L =
3, 5, 8, 13, 21, 34 at an LD B,B). Standard library only.
"""

import os
import struct
import sys
import zlib


def cartridge(code, *, cgb=False, sgb_flag=0, licensee=0, cart_type=0, ram_size=0, title=b"RELIFTCB"):
    rom = bytearray(0x8000)
    rom[0x100:0x104] = bytes([0x00, 0xC3, 0x50, 0x01])
    assert len(title) == 8
    rom[0x134:0x13C] = title
    rom[0x143] = 0x80 if cgb else 0
    rom[0x146] = sgb_flag
    rom[0x147] = cart_type
    rom[0x148] = 0
    rom[0x149] = ram_size
    rom[0x14B] = licensee
    for at, blob in code:
        rom[at : at + len(blob)] = blob
    sum_ = 0
    for b in rom[0x134:0x14D]:
        sum_ = (sum_ - b - 1) & 0xFF
    rom[0x14D] = sum_
    total = (sum(rom) - rom[0x14E] - rom[0x14F]) & 0xFFFF
    rom[0x14E] = total >> 8
    rom[0x14F] = total & 0xFF
    return bytes(rom)


PASS = bytes([0x06, 3, 0x0E, 5, 0x16, 8, 0x1E, 13, 0x26, 21, 0x2E, 34, 0x40, 0x18, 0xFE])


def copy(src, dst, count):
    return bytes(
        [0x21, src & 0xFF, src >> 8, 0x11, dst & 0xFF, dst >> 8, 0x01, count & 0xFF, count >> 8]
        + [0x2A, 0x12, 0x13, 0x0B, 0x78, 0xB1, 0x20, 0xF8]
    )


def fill_pairs(dst, count, first, second):
    return bytes(
        [0x21, dst & 0xFF, dst >> 8, 0x06, count, 0x3E, first, 0x22, 0x3E, second, 0x22, 0x05, 0x20, 0xF7]
    )


def cb_fetch_during_dma():
    """CB CB pairs in work RAM (SET 1,E) run while an OAM DMA copies a page of
    work RAM that alternates CB and 37: the bus gives CB 37 (SWAP A) for each
    instruction, whatever the memory at its two bytes holds. The NOP before
    the call sets which of the two bytes the first fetch of the run sees."""
    ram = bytes([0xCB, 0xCB] * 127 + [0xC9, 0x00])
    hram = bytes([0x3E, 0xC2, 0xE0, 0x46] + [0x00] + [0xCD, 0x00, 0xC0, 0xC9])
    main = (
        bytes([0xF3, 0x31, 0xFE, 0xFF])
        + copy(0x200, 0xC000, 0x100)
        + fill_pairs(0xC200, 0x50, 0xCB, 0x37)
        + copy(0x300, 0xFF80, len(hram))
        + bytes([0x3E, 0x5A, 0xCD, 0x80, 0xFF])
        + PASS
    )
    return cartridge([(0x150, main), (0x200, ram), (0x300, hram)])


FAIL_AT = 0x3F00
FAIL = bytes([0x01, 0xFF, 0xFF, 0x11, 0xFF, 0xFF, 0x21, 0xFF, 0xFF, 0x40, 0x18, 0xFE])


def write(addr, value):
    return bytes([0x3E, value, 0xEA, addr & 0xFF, addr >> 8])


def check(value):
    return bytes([0xFE, value, 0xC2, FAIL_AT & 0xFF, FAIL_AT >> 8])


def load(addr):
    return bytes([0xFA, addr & 0xFF, addr >> 8])


def interrupt_setup(mask):
    return (
        bytes([0xF3, 0x31, 0xFE, 0xDF]) + wait_stat(1) + write(0xFF40, 0)
        + write(0xFFFF, mask) + write(0xFF0F, mask)
    )


def interrupt_check(markers):
    return (
        bytes([0xF3, 0x7D]) + check(len(markers))
        + b"".join(load(0xC000 + i) + check(v) for i, v in enumerate(markers))
        + bytes([0x21, 0x02, 0x20, 0x39, 0x7C, 0xB5]) + check(0)
        + PASS
    )


def irq_priority_ladder():
    vectors = (0x40, 0x48, 0x50, 0x58, 0x60)
    main = interrupt_setup(0x1F) + bytes([0x21, 0, 0xC0, 0xFB, 0]) + interrupt_check(vectors)
    code = [(0x150, main), (FAIL_AT, FAIL)]
    for i, vec in enumerate(vectors):
        handler = 0x300 + 0x20 * i
        pending = 0x1F & ~((1 << (i + 1)) - 1)
        code += [
            (vec, bytes([0xC3, handler & 0xFF, handler >> 8])),
            (handler, bytes([0x3E, vec, 0x22, 0xF0, 0x0F, 0xE6, 0x1F]) + check(pending) + bytes([0xD9])),
        ]
    return cartridge(code, cgb=True)


def irq_nested():
    main = interrupt_setup(0x09) + bytes([0x21, 0, 0xC0, 0xFB, 0]) + interrupt_check((0x40, 0x58, 0x41))
    outer = (
        bytes([0x7D]) + check(0) + bytes([0x3E, 0x40, 0x22, 0xFB, 0, 0x7D])
        + check(2) + bytes([0x3E, 0x41, 0x22, 0xD9])
    )
    inner = bytes([0x3E, 0x58, 0x22, 0xD9])
    return cartridge([(0x150, main), (0x40, bytes([0xC3, 0, 3])), (0x300, outer), (0x58, inner), (FAIL_AT, FAIL)], cgb=True)


def wait_stat(mode):
    return bytes([0xF0, 0x41, 0xE6, 3, 0xFE, mode, 0x20, 0xF8])


def vram_mode_access():
    failures = []

    def checkpoint(value):
        i = len(failures) + 1
        addr = FAIL_AT + 16 * i
        failures.append((addr, bytes([0x47, 0x16, i, 0x40, 0x18, 0xFE])))
        return bytes([0xFE, value, 0xC2, addr & 0xFF, addr >> 8])

    main = (
        bytes([0xF3]) + wait_stat(1) + write(0xFF40, 0) + write(0x8000, 0x52) + write(0xFF40, 0x91)
        + wait_stat(0) + wait_stat(3) + load(0x8000) + checkpoint(0xFF)
        + wait_stat(0) + wait_stat(3) + write(0x8000, 0xDD)
        + wait_stat(0) + load(0x8000) + checkpoint(0x52) + write(0x8000, 0x6B)
        + wait_stat(2) + load(0x8000) + checkpoint(0x6B)
        + wait_stat(0) + wait_stat(2) + write(0x8000, 0x98)
        + wait_stat(1) + load(0x8000) + checkpoint(0x98) + write(0x8000, 0xA5)
        + load(0x8000) + checkpoint(0xA5) + PASS
    )
    return cartridge([(0x150, main), *failures], cgb=True)


def lcdc_mode3_write():
    def trial(value):
        return (
            wait_stat(0) + wait_stat(3) + write(0xFF40, value) + load(0xFF40) + check(value)
            + bytes([0xF0, 0x41, 0xE6, 3]) + check(3)
        )

    main = bytes([0xF3]) + trial(0x80) + trial(0xFF) + PASS
    return cartridge([(0x150, main), (FAIL_AT, FAIL)], cgb=True)


def sgb_packet(payload):
    assert len(payload) == 16
    values = [0x00, 0x30]
    for byte in payload:
        for bit in range(8):
            values.extend((0x10 if byte & 1 << bit else 0x20, 0x30))
    values.extend((0x20, 0x30))
    return b"".join(bytes([0x3E, value, 0xE0, 0]) for value in values)


def sgb_header_gate(flag=3, licensee=0x33):
    packet = sgb_packet(bytes([0x89, 0x01] + [0] * 14))
    next_pad = write(0xFF00, 0x10) + write(0xFF00, 0x30) + bytes([0xF0, 0, 0xE6, 0x0F])
    main = (
        bytes([0xF3]) + write(0xC100, 0) + packet + next_pad + bytes([0xCB, 0x37, 0x47])
        + next_pad + bytes([0xB0, 0xEA, 0, 0xC1, 0x18, 0xFE])
    )
    return cartridge([(0x150, main)], sgb_flag=flag, licensee=licensee)


def nr52_power_cycle():
    def mask_status():
        return load(0xFF26) + bytes([0xE6, 0x8F])

    def pulse():
        return write(0xFF12, 0xF0) + write(0xFF14, 0x80)

    main = (
        bytes([0xF3]) + write(0xFF26, 0) + mask_status() + check(0)
        + write(0xFF26, 0x80) + pulse() + mask_status() + check(0x81)
        + write(0xFF26, 0) + mask_status() + check(0) + load(0xFF12) + check(0)
        + pulse() + mask_status() + check(0) + load(0xFF12) + check(0)
        + write(0xFF26, 0x80) + mask_status() + check(0x80)
        + pulse() + mask_status() + check(0x81) + PASS
    )
    return cartridge([(0x150, main), (FAIL_AT, FAIL)], cgb=True)


def cgb_video_gate(cgb):
    main = (
        bytes([0xF3]) + wait_stat(1) + write(0xFF40, 0)
        + write(0xFF4F, 0) + load(0xFF4F) + check(0xFE) + write(0x8000, 0x4E)
        + write(0xFF4F, 1) + load(0xFF4F) + check(0xFF if cgb else 0xFE) + write(0x8000, 0xDA)
        + write(0xFF4F, 0) + load(0xFF4F) + check(0xFE) + load(0x8000) + check(0x4E if cgb else 0xDA)
        + write(0xFF4F, 1) + load(0x8000) + check(0xDA) + PASS
    )
    return cartridge([(0x150, main), (FAIL_AT, FAIL)], cgb=cgb)


def apu_channel_ports(overflow_boundary=False):
    """Pan Docs and GBDev Sound Hardware: sweep, wave DAC, and noise register masks."""
    failures = []

    def check_port(address, expected, mask=None):
        index = len(failures) + 1
        pc = 0x3400 + 8 * index
        failures.append((pc, bytes([0x47, 0x0E, expected, 0x16, index, 0x40, 0x18, 0xFE])))
        code = load(address)
        if mask is not None:
            code += bytes([0xE6, mask])
        return code + bytes([0xFE, expected, 0xC2, pc & 255, pc >> 8])

    def status(value):
        return check_port(0xFF26, value, 15)

    def square(sweep, period):
        return (write(0xFF10, sweep) + write(0xFF12, 8) + write(0xFF13, period & 255)
                + write(0xFF14, 0x80 | period >> 8))

    reset = write(0xFF26, 0) + write(0xFF04, 0) + write(0xFF26, 0x80)
    main = bytes([0xF3, 0x31, 0xFE, 0xDF]) + reset
    main += square(1, 0x555 + int(overflow_boundary)) + bytes(16) + status(1)
    main += reset + square(1, 0x556) + bytes(16) + status(0)
    main += reset + square(0, 0x556) + bytes(16) + status(1)
    main += reset + square(0x18, 0x400) + bytes(16) + write(0xFF10, 0x10) + status(1)
    main += reset + square(0x19, 0x400) + bytes(16) + status(1)
    main += write(0xFF10, 0x11) + status(0) + write(0xFF14, 0x84) + status(1)
    main += reset
    mask_writes = [0, 255] + [v for bit in range(8) for v in (1 << bit, 255 ^ (1 << bit))]
    for port, read_mask, fixed in ((0xFF10, 0x7F, 0x80), (0xFF1A, 0x80, 0x7F), (0xFF22, 0xFF, 0)):
        for value in mask_writes:
            main += write(port, value) + check_port(port, (value & read_mask) | fixed)
    main += reset + fill_pairs(0xFF30, 8, 0x77, 0x77) + write(0xFF1A, 0x7F)
    main += write(0xFF1C, 0x20) + write(0xFF1D, 0xF0) + write(0xFF1E, 0x87) + status(0)
    main += write(0xFF1A, 0x80) + status(0) + write(0xFF1E, 0x87) + bytes(160) + status(4)
    main += load(0xFF4D) + bytes([0xFE, 0xFF, 0xCA, 0, 0x20])
    main += check_port(0xFF77, 7, 15) + write(0xFF1A, 0x7F) + status(0) + check_port(0xFF77, 0, 15) + PASS
    dmg = write(0xFF1A, 0x7F) + status(0) + PASS
    return cartridge([(0x150, main), (0x2000, dmg), *failures], cgb=True)


def divider_lcd_stop(shift_rate=False, stop_only=False):
    """Pan Docs: DIV clocks at 16384/32768 Hz, resets on STOP, and waits for wake."""
    results = []

    def expect(value):
        stage = len(results) + 1
        pc = 0x3400 + 8 * stage
        results.append((pc, bytes([0x3E, stage, 0xC3, 0, 0x32])))
        return bytes([0xFE, value, 0xC2, pc & 255, pc >> 8])

    def rate(want):
        return bytes.fromhex("cd 00 30") + write(0xFF04, 0xAA) + bytes.fromhex("06 10 cd 00 30 05 20 fa") + bytes(32) + load(0xFF04) + expect(want)

    enter = bytes.fromhex("f3 31 fe df") + write(0xFFFF, 0) + write(0xFF0F, 0) + write(0xFF40, 0x91)
    done = bytes.fromhex("3e a5 c3 00 32")
    if stop_only:
        enter += bytes.fromhex("c3 00 20")
    else:
        enter += rate(37) + load(0xFF4D) + bytes.fromhex("fe ff ca 00 20")
        enter += write(0xFF00, 0x30) + write(0xFF4D, 1) + bytes.fromhex("10 00")
        enter += load(0xFF4D) + bytes.fromhex("e6 81") + expect(0x80) + rate(74 - int(shift_rate))
        enter += done
    stop = write(0xFF00, 0x20) + load(0xFF00) + bytes.fromhex("e6 0f") + expect(15)
    stop += write(0xFF04, 0) + bytes([0x06, 16, 0x05, 0x20, 0xFD])
    stop += load(0xFF04) + expect(1) + bytes.fromhex("10 00") + load(0xFF04) + expect(0)
    stop += load(0xFF00) + bytes.fromhex("e6 0f") + expect(11)
    stop += bytes([0x06, 32, 0x05, 0x20, 0xFD]) + load(0xFF04) + expect(2)
    stop += done
    if not stop_only:
        stop = done
    next_vblank = bytes.fromhex("f0 44 fe 90 28 fa f0 44 fe 90 20 fa c9")
    report = bytes([0xF5]) + wait_stat(1) + write(0xFF40, 0) + fill_pairs(0xFE00, 80, 0, 0)
    report += bytes.fromhex("f1 ea 00 fe 18 fe")
    return cartridge([(0x150, enter), (0x2000, stop), (0x3000, next_vblank), (0x3200, report), *results], cgb=True)


def apu_trigger_ports(skip_extra_length=False):
    """GBDev Sound Hardware: register reading, extra length clocking, and live add-mode envelope writes."""
    failures = []

    def check(address, wanted, mask=None):
        ordinal = len(failures) + 1
        pc = 0x3400 + 8 * ordinal
        failures.append((pc, bytes([0x47, 0x0E, wanted, 0x16, ordinal, 0x40, 0x18, 0xFE])))
        return (load(address) + (bytes([0xE6, mask]) if mask is not None else b"")
                + bytes([0xFE, wanted, 0xC2, pc & 255, pc >> 8]))

    def status(wanted):
        return check(0xFF26, wanted, 15)

    reset = write(0xFF26, 0) + write(0xFF04, 0) + write(0xFF26, 0x80)
    fall = bytes.fromhex("cd 00 30")
    main = bytes.fromhex("f3 31 fe df") + reset
    for i, (length, trigger, seed, dac) in enumerate(((0xFF11, 0xFF14, 0x3F, 0xFF12),
            (0xFF16, 0xFF19, 0x3F, 0xFF17), (0xFF1B, 0xFF1E, 0xFF, 0xFF1A),
            (0xFF20, 0xFF23, 0x3F, 0xFF21))):
        for value in (0, 255, 0x80, 0x40, 0x3F, 1, 2, 4):
            main += write(trigger, value) + check(trigger, 0xBF | value & 0x40)
        for immediate in (False, True):
            first, next_ = (0, 7) if i != 3 else (0, 0)
            main += reset + write(length, seed) + write(dac, 0x80)
            main += write(trigger, 0x80 | first) + status(1 << i)
            if immediate:
                main += fall + status(1 << i)
            main += write(trigger, next_ | (0 if immediate and i == 0 and skip_extra_length else 0x40))
            main += status(0 if immediate else 1 << i)
            if not immediate:
                main += fall + status(0)
    for env in (0xFF12, 0xFF17, 0xFF21):
        main += reset
        for value in (0, 255, 1, 2, 4, 8, 16, 32, 64, 128):
            main += write(env, value) + check(env, value)
    main += load(0xFF4D) + bytes.fromhex("fe ff ca 00 20")
    for env, trigger, pcm, mask, shift in ((0xFF12, 0xFF14, 0xFF76, 15, 0),
            (0xFF17, 0xFF19, 0xFF76, 0xF0, 4), (0xFF21, 0xFF23, 0xFF77, 0xF0, 4)):
        main += reset
        if env != 0xFF21:
            main += write(env - 1, 0xC0) + write(env + 1, 0xC0)
        else:
            main += write(0xFF22, 0x41)
        main += write(env, 0xE8) + write(trigger, 0x87 if env != 0xFF21 else 0x80)
        main += bytes(75) if env != 0xFF21 else bytes([0x06, 17]) + bytes(60) + bytes.fromhex("05 20 c1")
        main += check(pcm, 14 << shift, mask)
        for volume in (15, 0, 1):
            main += write(env, 0x08) + check(env, 0x08) + check(pcm, volume << shift, mask)
    main += PASS
    return cartridge([(0x150, main), (0x2000, PASS),
                      (0x3000, bytes.fromhex("f0 04 cb 67 28 fa f0 04 cb 67 20 fa c9")), *failures], cgb=True)


def apu_noise_shift_stop(enable_frozen_shift=False):
    """Pan Docs AUD4POLY: no LFSR clocks at shifts 14 or 15, regardless of output bit."""
    failures = []
    main = bytes.fromhex("f3 31 fe df")
    for shift in (14, 15):
        for value in (0xB0, 0):
            stage = len(failures) + 1
            pc = 0x3400 + 8 * stage
            failures.append((pc, bytes([0x47, 0x0E, value, 0x16, stage, 0x40, 0x18, 0xFE])))
            pcm = bytes.fromhex("f0 77 e6 f0")
            main += write(0xFF26, 0) + write(0xFF04, 0) + write(0xFF26, 0x80)
            main += write(0xFF21, 0xB0) + write(0xFF22, 0x48) + write(0xFF23, 0x80)
            main += pcm + bytes.fromhex("fe b0 20 f8")
            if value == 0:
                main += pcm + bytes.fromhex("fe 00 20 f8")
            live = enable_frozen_shift and shift == 15 and value != 0
            main += write(0xFF22, (4 if live else shift) << 4 | 8)
            verify = pcm + bytes([0xFE, value, 0xC2, pc & 255, pc >> 8, 0x0B, 0x78, 0xB1])
            main += bytes.fromhex("01 00 80") + verify + bytes([0x20, -(len(verify) + 2) & 255])
    return cartridge([(0x150, main + PASS), *failures], cgb=True)


def apu_length_trigger():
    """Pan Docs Audio: length maxima, DAC trigger gating, wave shifts and LFSR lock-up."""
    status = load(0xFF26) + bytes([0xE6, 0x8F])

    def record(bit, value):
        return status + bytes([0xFE, value, 0x20, 2, 0xCB, 0xC2 + 8 * bit])

    def save(addr):
        return bytes([0x7A, 0xEA, addr & 0xFF, addr >> 8])

    def ticks(count):
        return bytes([0x01, count & 0xFF, count >> 8, 0xCD, 0, 4])

    dacs = (0xFF12, 0xFF17, 0xFF1A, 0xFF21)
    triggers = (0xFF14, 0xFF19, 0xFF1E, 0xFF23)
    reset = write(0xFF26, 0) + write(0xFF04, 0) + write(0xFF26, 0x80)
    enable = b"".join(write(addr, 0x80 if addr == 0xFF1A else 8) for addr in dacs)
    disabled = b"".join(write(addr, 0) for addr in dacs)
    no_length = b"".join(write(addr, 0x80) for addr in triggers)
    at_maximum = b"".join(write(addr, 0) for addr in (0xFF11, 0xFF16, 0xFF1B, 0xFF20))
    with_length = b"".join(write(addr, 0xC0) for addr in triggers)
    main = (
        bytes([0xF3, 0x31, 0xFE, 0xDF, 0xEA, 0x22, 0xC1, 0x16, 0]) + write(0xC120, 0) + write(0xC121, 0)
        + reset + disabled + no_length + record(0, 0x80)
        + enable + record(1, 0x80) + no_length + record(2, 0x8F)
        + disabled + record(3, 0x80) + save(0xC120) + bytes([0x16, 0])
        + reset + enable + at_maximum + with_length + record(0, 0x8F)
        + ticks(126) + record(1, 0x8F)
        + ticks(2) + record(2, 0x84)
        + ticks(382) + record(3, 0x84)
        + ticks(2) + record(4, 0x80) + save(0xC121) + load(0xC122) + bytes([0xFE, 0x11, 0xCA, 0, 5, 0x18, 0xFE])
    )
    wave = reset + fill_pairs(0xFF30, 8, 0xDD, 0xDD) + write(0xFF1A, 0x80)
    wave += write(0xFF1C, 0x20) + write(0xFF1D, 0xFE) + write(0xFF1E, 0x87) + bytes(128)
    for level, value in ((0x20, 13), (0x40, 6), (0x60, 3), (0, 0)):
        wave += write(0xFF1C, level) + bytes(16) + load(0xFF77) + bytes([0xE6, 15]) + check(value)
    wave += PASS[:-2] + bytes([0xC3, 0, 7])

    def repeat(count, body):
        return bytes([0x06, count]) + body + bytes([0x05, 0x20, -(len(body) + 3) & 0xFF])

    noise_out = load(0xFF77) + bytes([0xE6, 0xF0])
    noise = write(0xC123, 0) + reset + write(0xFF21, 0xB0) + write(0xFF22, 0x41) + write(0xFF23, 0x80)
    noise += repeat(17, bytes(60)) + noise_out + check(0xB0) + write(0xFF22, 0x49)
    noise += repeat(0, bytes(49) + noise_out + check(0xB0))
    noise += write(0xFF23, 0x80) + noise_out + check(0)
    noise += repeat(9, bytes(60)) + noise_out + check(0xB0)
    noise += write(0xC123, 1) + bytes([0x18, 0xFE])
    wait_div_falls = bytes([
        0xF0, 0x04, 0xCB, 0x67, 0x28, 0xFA,
        0xF0, 0x04, 0xCB, 0x67, 0x20, 0xFA,
        0x0B, 0x78, 0xB1, 0x20, 0xEF, 0xC9,
    ])
    assert len(main) <= 0x400 - 0x150
    return cartridge([(0x150, main), (0x400, wait_div_falls), (0x500, wave), (0x700, noise), (FAIL_AT, FAIL)], cgb=True)


def apu_programmed_lengths(long_length=False):
    """Pan Docs: NRx1 length loads, duty readback, and monochrome writes while off."""
    init = bytes([0xF3, 0x31, 0xFE, 0xDF])
    regs = (0xFF11, 0xFF16, 0xFF1B, 0xFF20)
    high = (0xFF14, 0xFF19, 0xFF1E, 0xFF23)
    off = write(0xFF26, 0) + write(0xFF04, 0)
    on = write(0xFF26, 0x80)
    enable = write(0xFF12, 8) + write(0xFF17, 8) + write(0xFF1A, 0x80) + write(0xFF21, 8)
    start = b"".join(write(r, 0xC0) for r in high)
    failures = []

    def assert_a(value):
        index = len(failures) + 1
        pc = 0x3400 + 8 * index
        failures.append((pc, bytes([0x47, 0x0E, value, 0x16, index, 0x40, 0x18, 0xFE])))
        return bytes([0xFE, value, 0xC2, pc & 255, pc >> 8])

    def expect(r, value):
        return load(r) + assert_a(value)

    def status(mask):
        return load(0xFF26) + bytes([0xE6, 0x8F]) + assert_a(0x80 | mask)

    def program(lengths, lengthen=False):
        values = [0x40 - lengths[0], 0x80 | (0x40 - lengths[1] - int(lengthen)),
                  0x100 - lengths[2], 0xC0 | (0x40 - lengths[3])]
        return b"".join(write(r, v) for r, v in zip(regs, values, strict=True))

    def trace(lengths):
        code = status(15)
        for tick in range(1, 9):
            code += bytes([0x01, 2, 0, 0xCD, 0, 0x30])
            code += status(sum(1 << channel for channel, length in enumerate(lengths) if length > tick))
        return code

    main = init + off + on
    for register in regs:
        for hi_bits in (0, 0x40, 0x80, 0xC0):
            for low_bits in (0, 0x3F):
                main += write(register, hi_bits | low_bits)
                main += expect(register, hi_bits | 0x3F if register in regs[:2] else 0xFF)
    lengths = (2, 4, 6, 8)
    main += off + on + enable + program(lengths, long_length) + start + trace(lengths)
    main += off + on + enable + b"".join(write(r, 0) for r in regs) + start
    main += program(lengths) + trace(lengths)
    off_lengths = (8, 6, 4, 2)
    main += off + program(off_lengths)
    for register in regs:
        main += expect(register, 0x3F if register in regs[:2] else 0xFF)
    main += on + enable + start + load(0xFF4D) + bytes([0xFE, 0xFF, 0xCA, 0, 0x20])
    main += trace((64, 64, 256, 64)) + PASS
    wait = bytes([0xF0, 0x04, 0xCB, 0x67, 0x28, 0xFA,
                  0xF0, 0x04, 0xCB, 0x67, 0x20, 0xFA,
                  0x0B, 0x78, 0xB1, 0x20, 0xEF, 0xC9])
    return cartridge([(0x150, main), (0x2000, trace(off_lengths) + PASS),
                      (0x3000, wait), *failures], cgb=True)


def ppu_oam_mode_access():
    """Pan Docs: CPU OAM reads and writes during all four LCD modes."""
    failures = []
    oam = 0xFE9E

    def expect(value):
        i = len(failures) + 1
        addr = FAIL_AT + 8 * i
        failures.append((addr, bytes([0x47, 0x16, i, 0x40, 0x18, 0xFE])))
        return load(oam) + bytes([0xFE, value, 0xC2, addr & 0xFF, addr >> 8])

    main = bytes([0xF3]) + wait_stat(0) + wait_stat(1) + write(oam, 0x52) + expect(0x52)
    main += wait_stat(2) + write(oam, 0x87) + wait_stat(0) + expect(0x52)
    main += wait_stat(2) + expect(0xFF)
    main += wait_stat(3) + write(oam, 0x4D) + wait_stat(0) + expect(0x52)
    main += wait_stat(3) + expect(0xFF)
    main += wait_stat(0) + write(oam, 0x75) + expect(0x75)
    main += wait_stat(1) + expect(0x75) + write(0xFF40, 0)
    main += write(oam, 0xA3) + expect(0xA3)
    main += PASS[:-2] + bytes([0xC3, 0, 4])

    def vblanks(count):
        wait = wait_stat(0) + wait_stat(1)
        return bytes([0x06, count]) + wait + bytes([0x05, 0x20, -(len(wait) + 3) & 0xFF])

    window = write(0xFF47, 0xE4) + write(0xFF42, 0) + write(0xFF43, 0)
    window += fill_pairs(0x8000, 8, 0, 0) + fill_pairs(0x8010, 8, 0xFF, 0xFF)
    window += b"".join(fill_pairs(a, 0, 0, 0) for a in (0x9800, 0x9A00))
    window += b"".join(fill_pairs(a, 0, 1, 1) for a in (0x9C00, 0x9E00))
    window += write(0xFF4B, 7) + write(0xFF4A, 144) + write(0xFF40, 0xF1)
    window += vblanks(18) + write(0xFF4A, 0) + bytes([0x18, 0xFE])
    return cartridge([(0x150, main), (0x400, window), *failures], cgb=True)


def vblank_timer_arm(value):
    """Pan Docs: TAC=5 counts once per 16 CPU t-cycles between VBlank IRQs."""
    timer = write(0xFF07, 0) + write(0xFF05, 0) + write(0xFF06, 0) + write(0xFF07, 5)
    irq = bytes([0x06, 0, 0x26, 0]) + write(0xFFFF, 5) + write(0xFF0F, 0) + bytes([0xFB, 0])
    wait_first = bytes([0x76, 0x78, 0xFE, 1, 0x20, 0xFA, 0x51, 0x5D])
    wait_second = bytes([0x76, 0x78, 0xFE, 2, 0x20, 0xFA])
    delta = bytes([0xF3, 0x7D, 0x93, 0x6F, 0x79, 0x9A])
    return timer + irq + wait_first + wait_second + delta + check(value >> 8) + bytes([0x7D]) + check(value & 0xFF)


def vblank_timer_vectors():
    timer_irq = bytes([0xF5, 0x24, 0xF1, 0xD9])
    vblank_irq = bytes([0xF5, 0xF0, 5, 0x6F, 0x4C, 0x04, 0xF1, 0xD9])
    return (0x40, vblank_irq), (0x50, timer_irq)


def cgb_double_speed():
    return write(0xFF4D, 1) + bytes([0x10, 0, 0xF0, 0x4D, 0xE6, 0x80]) + check(0x80)


def ppu_line_cadence(both_speeds):
    """Pan Docs Rendering: sample each of the 154 scanline slots at the selected CPU speeds."""
    pixels = bytes(x for line in range(144) for x in (line, 0))
    blank = bytes(x for line in (*range(144, 153), 0) for x in (line, 1))
    lines = blank + pixels + blank[:2]

    def scan(speed, entry):
        line_mcycles = 456 // (4 // speed)
        sync = bytes.fromhex("f0 44 fe 8f 20 fa f0 44 fe 90 20 fa")
        start = sync + bytes(70 * speed) + bytes([0x21, 0, 8, 0x06, len(lines) // 2])
        first = entry + len(start)
        fail_ly = 0x10 if speed == 1 else 0x30
        fail_mode = fail_ly + 0x10
        sample = bytes((0x2A, 0x4F, 0xF0, 0x44, 0xB9, 0xC2, fail_ly, 0x3F,
                        0x2A, 0x4F, 0xF0, 0x41, 0xE6, 0x03, 0xB9, 0xC2, fail_mode, 0x3F, 0x05, 0xC8))
        mcycles = sum((2, 1, 3, 1, 3, 2, 1, 3, 2, 1, 3, 1, 2, 4))
        padding = line_mcycles - mcycles
        return start + sample + bytes(padding) + bytes([0xC3, first & 255, first >> 8])

    setup = bytes.fromhex("f3 31 fe df") + write(0xFF00, 0x30) + write(0xFF43, 0) + write(0xFF40, 0x91)
    main = setup + bytes.fromhex("cd 00 04")
    if both_speeds:
        main += bytes.fromhex("f0 4d e6 81") + check(0)
        main += write(0xFF4D, 1) + bytes.fromhex("10 00 f0 4d e6 81") + check(0x80)
        main += bytes.fromhex("cd 00 06")
    failures = [(0x3F00 + 16 * kind, bytes((0x50, 0x47, 0x1E, kind, 0x40, 0x18, 0xFE)))
                for kind in range(1, 5)]
    return cartridge([(0x150, main + PASS), (0x400, scan(1, 0x400)),
                      (0x600, scan(2, 0x600)), (0x800, lines), (FAIL_AT, FAIL), *failures], cgb=both_speeds)


def ppu_frame_cadence():
    """Pan Docs Rendering: VBlank-to-VBlank is 70224 dots at either CPU speed."""
    normal = 70224 // 16
    double = 2 * 70224 // 16
    main = bytes([0xF3, 0x31, 0xFE, 0xDF]) + vblank_timer_arm(normal) + cgb_double_speed() + vblank_timer_arm(double) + PASS
    return cartridge([(0x150, main), *vblank_timer_vectors(), (FAIL_AT, FAIL)], cgb=True)


SGB_DIRECT = (
    (0x01, 0, 1, 0x0000, (0x001F, 0x03E0, 0x7C00), (0x03FF, 0x7FE0, 0x7C1F)),
    (0x09, 2, 3, 0x7FFF, (0x7C1F, 0x03FF, 0x7FE0), (0x03E0, 0x7C00, 0x001F)),
    (0x11, 0, 3, 0x001F, (0x7FE0, 0x7C1F, 0x03FF), (0x7C00, 0x001F, 0x03E0)),
    (0x19, 1, 2, 0x03E0, (0x7C00, 0x03FF, 0x001F), (0x03E0, 0x7FE0, 0x7C1F)),
)


def sgb_direct_palettes():
    """Paint four adjacent cells with palettes 0–3 and expose all four shades."""
    frames = bytes([0xF0, 0x44, 0xFE, 144, 0x38, 0xFA, 0xF0, 0x44, 0xFE, 144, 0x30, 0xFA])
    main = bytes([0xF3]) + wait_stat(1) + write(0xFF40, 0)
    main += fill_pairs(0x8000, 8, 0, 0) + fill_pairs(0x8010, 8, 0x55, 0x33)
    for addr in range(0x9800, 0x9C00, 0x100):
        main += fill_pairs(addr, 128, 0, 0)
    main += fill_pairs(0x9800, 2, 1, 1)
    main += write(0xFF42, 0) + write(0xFF43, 0) + write(0xFF47, 0xE4) + write(0xFF40, 0x91)
    main += sgb_packet(bytes([0x39, 0, 0, 4, 0, 0, 0x1B] + [0] * 9)) + frames * 5
    for header in (0x01, 0x09):
        main += sgb_packet(bytes([header] + [0] * 15)) + frames * 5
    for header, _, _, backdrop, left, right in SGB_DIRECT:
        main += sgb_packet(struct.pack("<B7H x", header, backdrop, *left, *right)) + frames * 5
    return cartridge([(0x150, main + bytes([0x18, 0xFE]))], sgb_flag=3, licensee=0x33)


def sgb_direct_references(out):
    """Pan Docs PALxx pairs, shared color zero and $E4 shade mapping."""
    def chunk(kind, data):
        payload = kind + data
        return struct.pack(">I", len(data)) + payload + struct.pack(">I", zlib.crc32(payload))

    def rgb(value):
        return bytes(255 if value & mask else 0 for mask in (0x001F, 0x03E0, 0x7C00))

    colors = [(0, 0, 0)] * 4
    for header, first, second, backdrop, left, right in SGB_DIRECT:
        colors[first], colors[second] = left, right
        bg = rgb(backdrop)
        tiles = b"".join((bg + b"".join(map(rgb, shades))) * 2 for shades in colors)
        top = b"\0" + tiles + bg * 128
        bottom = b"\0" + bg * 160
        png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 160, 144, 8, 2, 0, 0, 0))
        png += chunk(b"IDAT", zlib.compress(top * 8 + bottom * 136)) + chunk(b"IEND", b"")
        with open(os.path.join(out, f"sgb-direct-{header:02x}.png"), "wb") as f:
            f.write(png)


def apu_stereo():
    """Pan Docs AUDVOL and AUDTERM: independent gains and per-channel panning."""
    sample = bytes([0x01, 0, 16, 0xCD, 0, 0x10, 0x40, 0x01, 0, 8, 0xCD, 0, 0x10, 0x40])
    setup = (
        write(0xFF11, 0x80) + write(0xFF12, 0xF0) + write(0xFF13, 0) + write(0xFF14, 0x87),
        write(0xFF16, 0x80) + write(0xFF17, 0xF0) + write(0xFF18, 0) + write(0xFF19, 0x87),
        fill_pairs(0xFF30, 4, 255, 255) + fill_pairs(0xFF38, 4, 0, 0) + write(0xFF1A, 0x80)
        + write(0xFF1C, 0x20) + write(0xFF1D, 0xC0) + write(0xFF1E, 0x87),
        write(0xFF21, 0xF0) + write(0xFF22, 0x33) + write(0xFF23, 0x80),
    )
    reset = write(0xFF26, 0) + write(0xFF26, 0x80)
    main = bytes([0xF3, 0x31, 0xFE, 0xDF])
    for channel, start in enumerate(setup):
        main += reset + write(0xFF24, 0x77) + start
        main += write(0xFF25, 0x10 << channel) + sample
        main += write(0xFF25, 1 << channel) + sample
    main += reset + write(0xFF25, 0x11) + setup[0]
    for gain in range(7):
        main += write(0xFF24, (gain << 4) | 7) + sample
        main += write(0xFF24, 0x70 | gain) + sample
    wait = bytes([0x0B, 0x78, 0xB1, 0x20, 0xFB, 0xC9])
    return cartridge([(0x150, main + bytes([0x18, 0xFE])), (0x1000, wait)], cgb=True)


def apu_dac_edges():
    """Pan Docs Audio Details: DAC gates, inactive digital zero and AGB CH3 inversion."""
    settle = bytes([0x01, 0, 32, 0xCD, 0, 0x10])
    observe = bytes([0x01, 0x80, 0, 0xCD, 0, 0x10, 0x40])
    reset = write(0xFF26, 0) + write(0xFF26, 0x80) + write(0xFF24, 0x77)
    code = bytes([0xF3, 0x31, 0xFE, 0xDF])
    for channel, reg in enumerate((0xFF12, 0xFF17, 0xFF1A, 0xFF21)):
        route = 0x11 << channel
        low, on = (0x7F, 0x80) if channel == 2 else (0x07, 0x08)
        code += reset + write(0xFF17 if channel == 0 else 0xFF12, 0x08) + write(0xFF25, route)
        for value in (low, on, low):
            code += settle + bytes([0x40]) + write(reg, value) + observe
            code += load(0xFF26) + bytes([0xE6, 0x0F]) + check(0)
    for channel, pair in ((0, (0xFF12, 0xFF14)), (1, (0xFF17, 0xFF19)), (3, (0xFF21, 0xFF23))):
        code += reset + write(pair[0], 0x08) + write(pair[1], 0x80)
        code += load(0xFF26) + bytes([0xE6, 0x0F]) + check(1 << channel)
        code += write(pair[0], 0x07) + load(0xFF26) + bytes([0xE6, 0x0F]) + check(0)
    code += reset + write(0xFF12, 0x08) + fill_pairs(0xFF30, 8, 255, 255)
    code += write(0xFF25, 0x44) + write(0xFF1A, 0x80) + write(0xFF1C, 0x20)
    code += write(0xFF1D, 0xC0) + write(0xFF1E, 0x87)
    code += load(0xFF26) + bytes([0xE6, 0x0F]) + check(4)
    code += settle + bytes([0x40]) + write(0xFF1A, 0)
    code += load(0xFF26) + bytes([0xE6, 0x0F]) + check(0) + observe
    code += reset + write(0xFF12, 0x08)
    for route in (0x10, 0, 0x01, 0):
        code += settle + bytes([0x40]) + write(0xFF25, route) + observe
    wait = bytes([0x0B, 0x78, 0xB1, 0x20, 0xFB, 0xC9])
    assert len(code) < 0x1000 - 0x150
    return cartridge([(0x150, code + bytes([0x18, 0xFE])), (0x1000, wait),
                      (FAIL_AT, bytes([0x18, 0xFE]))], cgb=True)


def write_rgb_png(path, pixel):
    def chunk(tag, body):
        return struct.pack(">I", len(body)) + tag + body + struct.pack(">I", zlib.crc32(tag + body))

    rgb = b"".join(b"\0" + bytes(c for x in range(160) for c in pixel(x, y)) for y in range(144))
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", 160, 144, 8, 2, 0, 0, 0)))
        f.write(chunk(b"IDAT", zlib.compress(rgb)))
        f.write(chunk(b"IEND", b""))


def ppu_layers():
    """Pan Docs Scrolling, LCDC and Tile Data: wrap, priority and signed tile addressing."""
    def solid(addr, shade):
        return fill_pairs(addr, 8, 255 if shade & 1 else 0, 255 if shade & 2 else 0)

    def at_hblank(ly):
        return bytes([0xF0, 0x44, 0xFE, ly, 0x20, 0xFA]) + wait_stat(0)

    main = bytes([0xF3]) + wait_stat(1) + write(0xFF40, 0)
    main += write(0xFF47, 0xE4) + write(0xFF48, 0xEC)
    main += write(0xFF68, 0x80)
    for byte in (255, 127, 31, 0, 224, 3, 0, 124):
        main += write(0xFF69, byte)
    main += write(0xFF6A, 0x82) + write(0xFF6B, 255) + write(0xFF6B, 3)
    main += write(0xFF4F, 0)
    for addr, shade in ((0x8020, 1), (0x8030, 2), (0x8040, 3), (0x8050, 2),
                        (0x8060, 3), (0x9020, 2), (0x9030, 3), (0x8800, 1)):
        main += solid(addr, shade)
    main += fill_pairs(0x8070, 8, 0x0F, 0)
    main += fill_pairs(0x8FE0, 8, 0x55, 0) + fill_pairs(0x8FF0, 8, 0xAA, 0)
    background = bytearray([2] * 1024)
    window = bytearray([3] * 1024)
    for row in range(32):
        background[32 * row + 31] = 6
        background[32 * row + 6] = window[32 * row + 6] = 128
    background[-32:] = bytes([5] * 31 + [4])
    attrs = bytes(4) + b"\x80" + bytes(4) + b"\x08" + bytes(22)
    win_attrs = bytes(3) + b"\x80" + bytes(5) + b"\x08" + bytes(22)
    oam = bytes(v for y in (16, 40, 64, 88, 112)
                for x, tile, flags in ((16, 2, 128), (32, 7, 0), (88, 2, 128), (104, 7, 0), (144, 0xFF, 0))
                for v in (y + 16, x + 8, tile, flags)) + bytes(60)
    main += copy(0x1000, 0x9800, 2048) + copy(0x1800, 0xFE00, 160)
    alt_tiles = solid(0x8020, 3) + solid(0x9020, 1) + solid(0x8030, 1) + solid(0x9030, 1)
    attr_copy = write(0xFF4F, 1) + copy(0x1900, 0x9800, 2048) + alt_tiles + write(0xFF4F, 0)
    assert len(attr_copy) < 128
    main += bytes([0xF0, 0x4F, 0xE6, 1, 0x20, len(attr_copy)]) + attr_copy
    main += write(0xFF4A, 32) + write(0xFF4B, 87)
    main += write(0xFF42, 255) + write(0xFF43, 255) + write(0xFF40, 0xD3)
    loop = 0x150 + len(main)
    main += at_hblank(7) + write(0xFF42, 0) + write(0xFF43, 0)
    for ly, lcdc in ((31, 0xF3), (55, 0xE3), (79, 0xC3)):
        main += at_hblank(ly) + write(0xFF40, lcdc)
    main += at_hblank(95) + write(0xFF4A, 96) + write(0xFF40, 0xE2)
    main += wait_stat(1) + write(0xFF42, 255) + write(0xFF43, 255) + write(0xFF4A, 32) + write(0xFF40, 0xD3)
    main += bytes([0xC3, loop & 255, loop >> 8])
    assert len(main) <= 0x1000 - 0x150
    return cartridge([(0x150, main), (0x1000, background + window), (0x1800, oam),
                      (0x1900, attrs * 31 + bytes(32) + win_attrs * 32)], cgb=True)


def ppu_layers_reference(x, y, cgb):
    """Apply Pan Docs coordinates, priority and the disabled DMG window's boundary pixel."""
    bgp = ((255, 255, 255), (255, 0, 0), (0, 255, 0), (0, 0, 255)) if cgb else (
        (255, 255, 255), (170, 170, 170), (85, 85, 85), (0, 0, 0))
    obj = (255, 255, 0) if cgb else (0, 0, 0)
    if y < 8:
        sx, sy = (x + 255) % 256, (y + 255) % 256
        return bgp[3 if sx == 255 else 2 if sy == 255 else 3 if cgb and sx // 8 == 9 else 1]
    bg_enabled = y < 96
    if not cgb and x == 80 and 80 <= y < 96:
        return bgp[0]
    window = (32 <= y < 80 or y >= 96) and x >= 80 and (bg_enabled or cgb)
    col = (x - 80 if window else x) // 8
    shade = (2 if window else 1) + (y >= 56)
    if col == 6:
        shade = 1
    if cgb and col == 9:
        shade = 1 if window or y >= 56 else 3
    if not (bg_enabled or cgb):
        shade = 0
    if any(start <= y < start + 8 for start in (16, 40, 64, 88, 112)):
        oam_priority = 16 <= x < 24 or 88 <= x < 96
        attr_priority = cgb and col == (3 if window else 4)
        upper_obj = 144 <= x < 152 and x % 2 == 0
        visible_obj = oam_priority or 36 <= x < 40 or 108 <= x < 112 or upper_obj
        if visible_obj and (not bg_enabled or not (oam_priority or attr_priority)):
            return obj
    return bgp[shade]


def ppu_lcdc0_monochrome():
    """Pan Docs LCDC.0: monochrome and compatibility modes blank BG/window, not OBJ."""
    main = bytes([0xF3]) + wait_stat(1) + write(0xFF40, 0)
    main += write(0xFF47, 0xE4) + write(0xFF48, 0xE4)
    main += fill_pairs(0x8010, 8, 255, 0) + fill_pairs(0x8020, 8, 0, 255)
    main += fill_pairs(0x8030, 8, 255, 255)
    main += copy(0x1000, 0x9800, 2048) + copy(0x1800, 0xFE00, 160)
    main += write(0xFF42, 0) + write(0xFF43, 0) + write(0xFF4A, 0) + write(0xFF4B, 87)
    main += write(0xFF40, 0xF3)
    loop = 0x150 + len(main)
    main += bytes([0xF0, 0x44, 0xFE, 71, 0x20, 0xFA]) + wait_stat(0) + write(0xFF40, 0xF2)
    main += wait_stat(1) + write(0xFF40, 0xF3) + bytes([0xC3, loop & 255, loop >> 8])
    oam = bytes([32, 24, 3, 0, 32, 104, 3, 0, 112, 24, 3, 0, 112, 104, 3, 0]) + bytes(144)
    return cartridge([(0x150, main), (0x1000, bytes([1] * 1024 + [2] * 1024)), (0x1800, oam)],
                     sgb_flag=3, licensee=0x33)


def ppu_lcdc0_monochrome_reference(x, y):
    """The layout oracle distinguishes all four shades without assuming LCD or SGB colors."""
    if (16 <= x < 24 or 96 <= x < 104) and (16 <= y < 24 or 96 <= y < 104):
        gray = 0
    else:
        gray = 255 if y >= 72 else 170 if x < 80 else 85
    return (gray, gray, gray)


def ppu_oam_plain_read(cgb, outside=False):
    """Plain LD A,[HL] at the isolated FE00 read phase of SameBoy discussion 750."""
    seed = bytes(range(0x0C, 0xAC))
    body = bytes([0xF3]) + wait_stat(1) + write(0xFF40, 0)
    body += copy(0x1800, 0xFE00, 160)
    body += bytes([0x21, 0, 0xFD if outside else 0xFE]) + write(0xFF40, 0x80)
    body += bytes(114) + bytes.fromhex("7e ea 41 a1 f0 41 e6 03 ea 42 a1")
    body += wait_stat(1) + write(0xFF40, 0) + copy(0xFE00, 0xA000, 160)
    body += copy(0x1800, 0xFE00, 160) + bytes.fromhex("21 00 fe 7e ea 40 a1")
    body += copy(0xFE00, 0xA0A0, 160) + bytes.fromhex("c3 00 3e")
    return cartridge([(0x150, body), (0x1800, seed), (0x3E00, bytes.fromhex("18 fe"))],
                     cgb=cgb, cart_type=8, ram_size=2)


def ppu_oam_plain_read_reference(corruption):
    """Pan Docs first word; DMG-B report establishes copying from row 2 to row 3."""
    seed = bytes(range(0x0C, 0xAC))
    a = int.from_bytes(seed[24:26], "little")
    b = int.from_bytes(seed[16:18], "little")
    c = int.from_bytes(seed[20:22], "little")
    row = (b | (a & c)).to_bytes(2, "little") + seed[18:24]
    return (seed[:16] + row + row + seed[32:] if corruption else seed) + seed + bytes([0x0C, 0xFF, 2])


def ppu_oam_scan_writes(cgb):
    """Pan Docs OAM bug: regular Mode 2 write and same-cycle write/IDU patterns."""
    seed = bytes(((i * 73) ^ (i * i // 7) ^ 0xA7) & 255 for i in range(160))

    def altered(row):
        pos = row * 8
        a = int.from_bytes(seed[pos:pos + 2], "little")
        b = int.from_bytes(seed[pos - 8:pos - 6], "little")
        c = int.from_bytes(seed[pos - 4:pos - 2], "little")
        word = (((a ^ c) & (b ^ c)) ^ c).to_bytes(2, "little")
        return seed[:pos] + word + seed[pos - 6:pos] + seed[pos + 8:]

    def compare(src, dst):
        return bytes([0x21, src & 255, src >> 8, 0x11, dst & 255, dst >> 8, 0xCD, 0, 0x10])

    def run(index, addr, val, op, dst):
        return (write(0xC000, 0x10 + index) + copy(0x1800, 0xFE00, 160)
                + bytes([0x21, addr & 255, addr >> 8]) + write(0xFF41, 0x20) + write(0xFF0F, 0)
                + write(0xFF40, 0x91) + bytes([0xFB, 0x76, 0x3E, val]) + op + bytes([0xF3])
                + bytes([0xF0, 0x41, 0xE6, 3]) + check(2)
                + write(0xC000, 0x40 + index)
                + wait_stat(1) + write(0xFF40, 0) + copy(0xFE00, dst, 160))

    main = bytes([0xF3, 0x31, 0xFE, 0xDF]) + wait_stat(1) + write(0xFF40, 0) + write(0xFFFF, 2)
    main += run(0, 0xFE00, 0x13, bytes([0x77]), 0xC100)
    trials = ((0xFE00, 0xC9, 0x77), (0xFEFF, 0x13, 0x77), (0xFEA0, 0xEA, 0x22),
              (0xFE42, 0x52, 0x32), (0xFEFF, 0, 0x23), (0xFE00, 0, 0x2B))
    for index, (addr, value, op) in enumerate(trials, 1):
        main += run(index, addr, value, bytes([op]), 0xC200)
        main += compare(0xC100, 0xC200) + bytes([0xC2, FAIL_AT & 255, FAIL_AT >> 8])
    for index, (addr, op) in enumerate(((0xFDFF, 0x23), (0xFF00, 0x2B)), len(trials) + 1):
        main += run(index, addr, 0, bytes([op]), 0xC200)
        main += compare(0x1800, 0xC200) + bytes([0xC2, FAIL_AT & 255, FAIL_AT >> 8])
    main += compare(0x1800, 0xC100) + bytes([0xCA, 0x10, 0x11])
    rows = range(5, 19)
    for i, _ in enumerate(rows):
        main += compare(0x2000 + i * 160, 0xC100) + bytes([0xCA, 0x00, 0x11])
    main += write(0xC000, 0xFF) + bytes([0xC3, FAIL_AT & 255, FAIL_AT >> 8])
    compare_bytes = bytes([0x0E, 160, 0x1A, 0xAE, 0xC0, 0x23, 0x13, 0x0D, 0x20, 0xF8, 0xC9])
    assert len(main) < 0x1000 - 0x150
    return cartridge([(0x48, bytes([0xD9])), (0x150, main), (0x1000, compare_bytes),
                      (0x1100, write(0xC000, 1) + bytes([0x18, 0xFE])),
                      (0x1110, write(0xC000, 2) + bytes([0x18, 0xFE])),
                      (0x1800, seed), (0x2000, b"".join(altered(row) for row in rows)),
                      (FAIL_AT, bytes([0x18, 0xFE]))], cgb=cgb)


SGB_ATTR_CASES = ("blk", "lin-prefix", "lin", "div-x", "div-y", "chr-x", "chr-y")
SGB_ATTR_COLORS = (b"\xff\0\0", b"\0\xff\0", b"\0\0\xff", b"\xff\xff\xff")


def sgb_attribute_data(case):
    if case == "blk":
        return bytes([0x22, 3, 7, 0x39, 2, 2, 8, 8, 1, 0, 11, 4, 15, 7, 4, 0, 1, 1, 18, 16])
    if case.startswith("lin"):
        return bytes([0x2F, 110] + [0xA3] * 108 + [0x44, 0x65])
    if case.startswith("div"):
        horizontal = case == "div-y"
        return bytes([0x31, 0x27 | (0x40 if horizontal else 0), 6 if horizontal else 11])
    vertical = case == "chr-y"
    x, y, count, length = (0, 0, 360, 6) if vertical else (18, 2, 45, 2)
    values = [(i + 1) % 4 for i in range(count)] + [0] * (-count % 4)
    packed = bytes((a << 6) | (b << 4) | (c << 2) | d for a, b, c, d in zip(*[iter(values)] * 4))
    return struct.pack("<BBBHB", 0x38 | length, x, y, count, vertical) + packed


def sgb_sender():
    pulse = bytes([0xCB, 0x19, 0x3E, 0x20, 0x30, 2, 0x3E, 0x10, 0xE0, 0, 0x3E, 0x30, 0xE0, 0, 0x15])
    pulse += bytes([0x20, (-len(pulse) - 2) & 0xFF])
    byte = bytes([0x2A, 0x4F, 0x16, 8]) + pulse + bytes([0x05])
    byte += bytes([0x20, (-len(byte) - 2) & 0xFF])
    return bytes([0xAF, 0xE0, 0, 0x3E, 0x30, 0xE0, 0, 0x06, 16]) + byte + bytes([
        0x3E, 0x20, 0xE0, 0, 0x3E, 0x30, 0xE0, 0, 0xC9,
    ])


def sgb_attribute_rom(case):
    """Exercise attribute data without depending on a VRAM transfer."""
    main = bytes([0xF3, 0x31, 0xFE, 0xDF]) + wait_stat(1) + write(0xFF40, 0)
    main += fill_pairs(0x8010, 8, 255, 0)
    for addr in range(0x9800, 0x9C00, 0x100):
        main += fill_pairs(addr, 128, 1, 1)
    main += write(0xFF42, 0) + write(0xFF43, 0) + write(0xFF47, 0xE4) + write(0xFF40, 0x91)
    palettes = struct.pack("<B7H x", 0x01, 0, 0x001F, 0, 0, 0x03E0, 0, 0)
    palettes += struct.pack("<B7H x", 0x09, 0, 0x7C00, 0, 0, 0x7FFF, 0, 0)
    data = sgb_attribute_data(case)
    length = data[0] & 7
    assert 0 < len(data) <= length * 16
    data = data.ljust(length * 16, b"\0")
    sent = length - (case == "lin-prefix")
    packets = palettes + data[:sent * 16]
    for offset in range(0, len(packets), 16):
        main += bytes([0x21, offset, 0x20, 0xCD, 0, 0x30])
    return cartridge([(0x150, main + bytes([0x18, 0xFE])), (0x2000, packets), (0x3000, sgb_sender())],
                     sgb_flag=3, licensee=0x33)


def sgb_attribute_png(case):
    """Independent Pan Docs palette-cell raster; no emulator captures."""
    def cell(x, y):
        if case == "blk":
            if not (1 < x < 18 and 1 < y < 16) or (11 <= x <= 15 and 4 <= y <= 7):
                return 0
            if 2 <= x <= 8 and 2 <= y <= 8:
                return 2 if x in (2, 8) or y in (2, 8) else 1
            return 3
        if case == "lin-prefix":
            return 0
        if case == "lin":
            return {4: 2, 5: 3}.get(x, int(y == 3))
        if case.startswith("div"):
            axis, edge = (x, 11) if case == "div-x" else (y, 6)
            return 1 if axis < edge else 2 if axis == edge else 3
        if case == "chr-x":
            delta = (y - 2) * 20 + x - 18
            return (delta + 1) % 4 if 0 <= delta < 45 else 0
        return (x * 18 + y + 1) % 4

    pixels = b"".join(SGB_ATTR_COLORS[cell(x // 8, y // 8)] for y in range(144) for x in range(160))
    return raster_png(pixels, channels=3)


SGB_UPLOAD_RGB = (b"\0\0\0", b"\xff\0\0", b"\0\xff\0", b"\0\0\xff", b"\xff\xff\0", b"\0\xff\xff", b"\xff\0\xff", b"\xff\xff\xff")
SGB_UPLOAD_CODES = (0, 1, 256, 511)
SGB_UPLOAD_PALETTES = ((0, 1, 2, 3), (7, 2, 3, 4), (6, 3, 4, 5), (5, 4, 5, 6))


def sgb_upload_palette_rom():
    """Upload through reversed tile placement, then observe storage and selection separately."""
    palettes = bytearray(4096)
    for index, rgb in zip(SGB_UPLOAD_CODES, SGB_UPLOAD_PALETTES):
        words = tuple(sum((31 << (5 * n)) for n, bit in enumerate(SGB_UPLOAD_RGB[c]) if bit) for c in rgb)
        struct.pack_into("<4H", palettes, index * 8, *words)
    upload = b"".join(palettes[i:i + 16] for i in range(4080, -1, -16))
    order = bytearray(1024)
    for t in range(256):
        order[t // 20 * 32 + t % 20] = 255 - t

    pal01 = struct.pack("<B7H x", 0x01, 0, 0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF)
    pal23 = struct.pack("<B7H x", 0x09, 0, 0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF)
    attr_lin = bytes([0x29, 3, 0x21, 0x52, 0x73]) + bytes(11)
    trn = bytes([0x59]) + bytes(15)
    set_pal = struct.pack("<B4HB6x", 0x51, 0, 1, 0x100, 0x1FF, 0)
    packets = pal01 + pal23 + attr_lin + trn + set_pal

    def send(i):
        return bytes([0x21, i * 16, 0x20, 0xCD, 0, 0x30])

    frame = wait_stat(0) + wait_stat(1)
    main = bytes([0xF3, 0x31, 0xFE, 0xDF]) + wait_stat(1) + write(0xFF40, 0)
    main += write(0xFF42, 0) + write(0xFF43, 0) + write(0xFF47, 0xE4)
    main += copy(0x4000, 0x8000, len(upload)) + copy(0x5000, 0x9800, len(order))
    main += send(0) + send(1) + send(2) + write(0xFF40, 0x91) + send(3)
    main += frame * 6 + write(0xFF40, 0) + fill_pairs(0x8000, 8, 0x55, 0x33)
    for addr in range(0x9800, 0x9C00, 0x100):
        main += fill_pairs(addr, 128, 0, 0)
    main += write(0xFF40, 0x91) + frame * 20 + send(4) + bytes([0x18, 0xFE])
    return cartridge([(0x150, main), (0x2000, packets), (0x3000, sgb_sender()), (0x4000, upload), (0x5000, order)],
                     sgb_flag=3, licensee=0x33)


def sgb_upload_palette_png(selected):
    """The shared backdrop stays black; the four slots have distinct nonzero shades."""
    row = bytearray()
    for x in range(160):
        palette = {1: 1, 18: 2, 19: 3}.get(x // 8, 0)
        shade = x % 4
        color = 0 if shade == 0 else SGB_UPLOAD_PALETTES[palette][shade] if selected else 7
        row.extend(SGB_UPLOAD_RGB[color])
    return raster_png(row * 144, channels=3)


def sgb_upload_atf_cell(index, x, y):
    """Tile attributes encode the complete file number as well as row/column order."""
    bits = (0, 2, 4)[x % 3]
    return ((index >> bits) + x + 3 * y + (x // 4) * (y % 3)) & 3


def sgb_upload_atf_rom(controls=False):
    """Keep the freshly uploaded attribute tables invisible until explicit selection."""
    def packet(cmd, value):
        return bytes([(cmd << 3) | 1, value]) + bytes(14)

    palettes = bytearray(4096)
    for i, word in enumerate((0x001F, 0x03E0, 0x7C00, 0x7FFF)):
        struct.pack_into("<H", palettes, i * 8 + 2, word)
    files = bytearray(4096)
    for index in range(45):
        for x in range(20):
            for y in range(18):
                cell = 20 * y + x
                files[index * 90 + cell // 4] |= sgb_upload_atf_cell(index, x, y) << (6 - 2 * (cell & 3))
    files[4050:] = b"\xA5" * 46
    order = bytearray(1024)
    for t in range(256):
        order[t // 20 * 32 + t % 20] = t
    send_palette = struct.pack("<B4HB6x", 0x51, 0, 1, 2, 3, 44)
    apply_atf = struct.pack("<B4HB6x", 0x51, 0, 1, 2, 3, 0xC0 | 44)
    packets = (packet(0x0B, 0) + send_palette + packet(0x15, 0) + packet(0x17, 2)
               + apply_atf + packet(0x17, 2) + packet(0x16, 0x40))

    def send(i):
        return bytes([0x21, i * 16, 0x20, 0xCD, 0, 0x30])

    frame = wait_stat(0) + wait_stat(1)
    main = bytes([0xF3, 0x31, 0xFE, 0xDF]) + wait_stat(1) + write(0xFF40, 0)
    main += write(0xFF42, 0) + write(0xFF43, 0) + write(0xFF47, 0xE4)
    main += copy(0x4000, 0x8000, len(palettes)) + copy(0x6000, 0x9800, len(order))
    main += write(0xFF40, 0x91) + send(0) + frame * 6 + send(1) + wait_stat(1) + write(0xFF40, 0)
    main += copy(0x5000, 0x8000, len(files)) + write(0xFF40, 0x91) + send(2) + frame * 6
    main += write(0xFF40, 0) + fill_pairs(0x8000, 8, 0xFF, 0)
    for addr in range(0x9800, 0x9C00, 0x100):
        main += fill_pairs(addr, 128, 0, 0)
    main += write(0xFF40, 0x91)
    main += frame * 24 + send(3) + frame * 3 + send(4)
    if controls:
        no_apply = struct.pack("<B4HB6x", 0x51, 0, 1, 2, 3, 33)
        apply = struct.pack("<B4HB6x", 0x51, 0, 1, 2, 3, 0x80 | 33)
        packets += packet(0x17, 2) + packet(0x16, 21) + packet(0x17, 0) + no_apply + apply
    main += frame * 24 + send(5) + frame * 3 + send(6)
    if controls:
        main += frame * 24 + send(7) + frame * 4 + send(8)
        for command in range(9, 12):
            main += frame * 12 + send(command)
    main += bytes([0x18, 0xFE])
    return cartridge([(0x150, main), (0x2000, packets), (0x3000, sgb_sender()), (0x4000, palettes),
                      (0x5000, files), (0x6000, order)], sgb_flag=3, licensee=0x33)


def sgb_upload_atf_png(index):
    def raster(x, y):
        if index is None:
            return SGB_ATTR_COLORS[0]
        tx, ty = x // 8, y // 8
        bank = (index >> (2 * (tx % 3))) & 3
        return SGB_ATTR_COLORS[(bank + tx + ty * 3 + (tx // 4) * (ty % 3)) % 4]

    return raster_png(b"".join(raster(x, y) for y in range(144) for x in range(160)), channels=3)


SGB_TRANSFER_CONTROLS = ("scroll", "bgp", "overlay")


def sgb_transfer_display_rom(case):
    """A displayed tile supplies system palette 0, including palette and sprite effects."""
    def packet(command):
        return bytes([command * 8 + 1]) + bytes(15)

    frame = wait_stat(0) + wait_stat(1)
    main = bytes([0xF3, 0x31, 0xFE, 0xDF]) + wait_stat(1) + write(0xFF40, 0)
    main += write(0xFF42, 0) + write(0xFF43, 8 if case == "scroll" else 0)
    main += write(0xFF47, 0x1B if case == "bgp" else 0xE4) + write(0xFF48, 0xE4)
    main += copy(0x4000, 0x8000, 48) + copy(0x4100, 0x9800, 1024)
    main += fill_pairs(0xFE00, 80, 0, 0)
    if case == "overlay":
        main += copy(0x4500, 0xFE00, 4)
    main += write(0xFF40, 0x93 if case == "overlay" else 0x91) + bytes.fromhex("21 00 20 cd 00 30")
    main += frame * 8 + write(0xFF40, 0) + write(0xFF43, 0) + write(0xFF47, 0xE4)
    main += fill_pairs(0x8010, 8, 0xFF, 0)
    for addr in range(0x9800, 0x9C00, 0x100):
        main += fill_pairs(addr, 128, 1, 1)
    main += bytes.fromhex("21 10 20 cd 00 30") + write(0xFF40, 0x91) + bytes.fromhex("18 fe")
    order = bytes([0, 1] + [0] * 1022)
    tiles = struct.pack("<24H", *([0x001F] * 8 + [0x03E0] * 8 + [0x00FF] * 8))
    return cartridge([(0x150, main), (0x2000, packet(0x0B) + packet(0x0A)), (0x3000, sgb_sender()),
                      (0x4000, tiles), (0x4100, order), (0x4500, bytes([16, 8, 2, 0]))],
                     sgb_flag=3, licensee=0x33)


def sgb_transfer_display_png(case):
    """Known RGB555 output for green, inverted red, and the shade-1 sprite planes."""
    colors = {"scroll": bytes([0, 255, 0]), "bgp": bytes([0, 255, 255]), "overlay": bytes([255, 57, 0])}
    return raster_png(colors[case] * (160 * 144), channels=3)


SGB_RETAIL_CASES = (
    "test-en", "test-en-off", "obj-trn", "obj-trn-off", "mask-cancel", "mask-freeze", "mask-black", "mask-color0",
    "mask-pal-set", "mask-attr-set", "mask-lcd-off", "mask-lcd-on",
)
SGB_RETAIL_PALETTE = (0x7FE0, 0x001F, 0x03E0, 0x7C00)


def sgb_retail_rom(case):
    """Pan Docs retail no-ops and screen masking, using a stored raster."""
    packets = bytearray()

    def send(command, payload):
        assert len(payload) <= 15
        address = 0x2000 + len(packets)
        packets.extend(bytes([(command << 3) | 1]) + payload.ljust(15, b"\0"))
        return bytes([0x21, address & 255, address >> 8, 0xCD, 0, 0x30])

    frames = wait_stat(0) + wait_stat(1)
    main = bytes([0xF3, 0x31, 0xFE, 0xDF]) + wait_stat(1) + write(0xFF40, 0)
    main += fill_pairs(0x8000, 8, 0x33, 0x0F)
    for addr in range(0x9800, 0x9C00, 0x100):
        main += fill_pairs(addr, 128, 0, 0)
    main += write(0xFF42, 0) + write(0xFF43, 0) + write(0xFF47, 0xE4)
    main += send(0, struct.pack("<7H", *SGB_RETAIL_PALETTE, 0, 0, 0)) + write(0xFF40, 0x91) + frames * 3
    if case.startswith("test-en"):
        main += send(0x0D, bytes([int(case == "test-en")]))
    elif case.startswith("obj-trn"):
        main += send(0x18, b"\x03\xff\x01\x01\x00\x02\x00\x03\x00" if case == "obj-trn" else b"\x00")
    elif case in ("mask-lcd-off", "mask-lcd-on"):
        main += write(0xFF40, 0x11) + write(0xFF47, 0x1B) + bytes([0x06, 0xFF, 0x05, 0x20, 0xFD])
        if case == "mask-lcd-on":
            main += write(0xFF40, 0x91) + frames * 3
    else:
        mode = {"mask-black": 2, "mask-color0": 3}.get(case, 1)
        main += send(0x17, bytes([mode])) + frames * 2 + write(0xFF47, 0x1B) + frames * 2
        if case == "mask-cancel":
            main += send(0x17, b"\x00")
        elif case == "mask-attr-set":
            main += send(0x16, b"\x40")
        elif case == "mask-pal-set":
            main += send(0x0A, bytes(8) + b"\x40")
    return cartridge([(0x150, main + bytes([0x18, 0xFE])), (0x2000, packets), (0x3000, sgb_sender())],
                     sgb_flag=3, licensee=0x33)


def sgb_retail_png(case):
    original = (b"\0\xff\xff", b"\xff\0\0", b"\0\xff\0", b"\0\0\xff")
    if case == "mask-black":
        colors = (b"\0\0\0",) * 4
    elif case == "mask-color0":
        colors = (original[0],) * 4
    elif case in ("mask-cancel", "mask-pal-set", "mask-attr-set", "mask-lcd-on"):
        colors = original[::-1]
    else:
        colors = original
    return raster_png(b"".join(color * 2 for color in colors) * 20 * 144, channels=3)


SGB_COLOR_CASES = ("identity", "high-bit", "remapped", "black-backdrop")
SGB_COLOR_WORDS = (0x7C41, 0x081F, 0x03E2, 0x7C20, 0x7FE0, 0x007F, 0x7C03)


def sgb_color_rom(case):
    """Apply two screen palettes to scrolled background and crossing sprites."""
    flags = 0x8000 if case == "high-bit" else 0
    words = (0,) + SGB_COLOR_WORDS[1:] if case == "black-backdrop" else SGB_COLOR_WORDS
    pal = struct.pack("<B7H x", 1, *(word | flags for word in words))
    div = bytes([0x31, 0x11, 8]) + bytes(13)
    main = bytes([0xF3, 0x31, 0xFE, 0xDF]) + wait_stat(1) + write(0xFF40, 0)
    main += fill_pairs(0x8000, 8, 0x55, 0x33)
    for addr in range(0x9800, 0x9C00, 0x100):
        main += fill_pairs(addr, 128, 0, 0)
    main += fill_pairs(0xFE00, 80, 0, 0) + copy(0x2100, 0xFE00, 8)
    main += write(0xFF42, 0) + write(0xFF43, 3)
    shade_maps = {"remapped": (0x1B, 0x78, 0x9C), "black-backdrop": (0x1B, 0x1B, 0x1B)}.get(case, (0xE4,) * 3)
    for addr, value in enumerate(shade_maps, 0xFF47):
        main += write(addr, value)
    main += bytes([0x21, 0, 0x20, 0xCD, 0, 0x30, 0x21, 0x10, 0x20, 0xCD, 0, 0x30])
    main += write(0xFF40, 0x93) + bytes([0x18, 0xFE])
    return cartridge([(0x150, main), (0x2000, pal + div), (0x2100, bytes([40, 69, 0, 0, 72, 133, 0, 0x10])),
                      (0x3000, sgb_sender())], sgb_flag=3, licensee=0x33)


def sgb_color_png(case):
    """Use independent RGB bytes, sprite positions, and display shade maps."""
    backdrop = (0, 0, 0) if case == "black-backdrop" else (8, 16, 255)
    pal0 = (backdrop, (255, 0, 16), (16, 255, 0), (0, 8, 255))
    pal1 = (pal0[0], (0, 255, 255), (255, 24, 0), (24, 0, 255))
    bg, obj0, obj1 = {"remapped": ((3, 2, 1, 0), (0, 2, 3, 1), (0, 3, 1, 2)),
                      "black-backdrop": ((3, 2, 1, 0),) * 3}.get(case, ((0, 1, 2, 3),) * 3)

    def pixel(x, y):
        palette = pal0 if x < 64 else pal1
        if 24 <= y < 32 and 61 <= x < 69 and (shade := (x - 61) % 4):
            return palette[obj0[shade]]
        if 56 <= y < 64 and 125 <= x < 133 and (shade := (x - 125) % 4):
            return palette[obj1[shade]]
        return palette[bg[(x + 3) % 4]]

    return raster_png(bytes(value for y in range(144) for x in range(160) for value in pixel(x, y)), channels=3)


SGB_PACKET_CASES = tuple(f"{state}-{n}" for state in ("complete", "pending") for n in range(1, 8)) + ("restart-1",)


def sgb_packet_format_rom(case):
    """Send a declared total of 1–7 packets, with a named incomplete state."""
    state, count = case.split("-")
    count = int(count)
    length = count * 16 - 2
    data = bytes([0x28 | count, length] + [0xA6] * (length - 1) + [0x65])
    palettes = struct.pack("<B7H x", 0x01, 0, 0x001F, 0, 0, 0x03E0, 0, 0)
    palettes += struct.pack("<B7H x", 0x09, 0, 0x7C00, 0, 0, 0x7FFF, 0, 0)
    main = bytes([0xF3, 0x31, 0xFE, 0xDF]) + wait_stat(1) + write(0xFF40, 0)
    main += fill_pairs(0x8000, 8, 255, 0)
    for addr in range(0x9800, 0x9C00, 0x100):
        main += fill_pairs(addr, 128, 0, 0)
    main += write(0xFF42, 0) + write(0xFF43, 0) + write(0xFF47, 0xE4) + write(0xFF40, 0x91)
    packets = palettes + data
    addresses = [(offset, 0x30) for offset in range(0, len(packets), 16)]
    if state == "pending":
        if count == 1:
            addresses[-1] = (32, 0x31)
        else:
            addresses.pop()
    if state == "restart":
        addresses.insert(2, (len(packets), 0x31))
        packets += bytes([0x29, 1, 0x47]) + bytes(13)
    for offset, routine_page in addresses:
        main += bytes([0x21, offset, 0x20, 0xCD, 0, routine_page])
    send_no_stop = sgb_sender()[:-9] + bytes([0xC9])
    return cartridge([(0x150, main + bytes([0x18, 0xFE])), (0x2000, packets),
                      (0x3000, sgb_sender()), (0x3100, send_no_stop)], sgb_flag=3, licensee=0x33)


def sgb_packet_format_png(pending):
    """No partial commit; a complete command paints line 6 and then column 5."""
    def color(x, y):
        if pending:
            return SGB_ATTR_COLORS[0]
        return SGB_ATTR_COLORS[3 if 40 <= x < 48 else int(48 <= y < 56)]

    return raster_png(b"".join(color(x, y) for y in range(144) for x in range(160)), channels=3)


def printer_packet(command, payload=b"", compressed=False, before=0):
    """Wire packet and independent expected replies through its status byte."""
    body = struct.pack("<BBH", command, compressed, len(payload)) + payload
    checksum = sum(body) & 0xFFFF
    wire = b"\x88\x33" + body + struct.pack("<H", checksum) + b"\x00\x00"
    replies = bytes(len(wire) - 2) + bytes([0x81, before])
    return bytes(value for pair in zip(wire, replies) for value in pair)


def printer_fixture(case):
    """Transmit printer packets from a lifted cartridge's serial port."""
    first = bytes([0x55, 0x33]) * 8
    last = bytes([0x96, 0x5A]) * 8
    if case == "detect":
        stream = bytearray(printer_packet(0x0F))
        stream[1:17:2] = bytes([0xFE]) * 8
    else:
        compressed = case == "compressed"
        data = (bytes([15]) + first + bytes([0xFF, 0]) * 4 + bytes([0xDA, 0, 15]) + last
                if compressed else first + bytes(608) + last)
        stream = (printer_packet(1) + printer_packet(4, data, compressed) + printer_packet(4, before=8)
                  + printer_packet(2, bytes([1, 0x12, 0x1B, 0x40]), before=8) + printer_packet(0x0F, before=6))
    main = bytes([0xF3, 0x31, 0xFE, 0xDF, 0x21, 0, 0x20, 0x01]) + struct.pack("<H", len(stream) // 2)
    main += bytes([0xCD, 0, 0x30]) + write(0xFF82, 0x42) + bytes([0x18, 0xFE])
    loop = bytes([0x2A, 0xE0, 1, 0x3E, 0x81, 0xE0, 2, 0xF0, 2, 0xCB, 0x7F, 0x20, 0xFA,
                  0xF0, 1, 0x57, 0x2A, 0xFE, 0xFE, 0x28, 4, 0xBA, 0xC2, 0, 0x31,
                  0x0B, 0x78, 0xB1, 0x20])
    send = loop + bytes([(-len(loop) - 1) & 255, 0xC9])
    fail = bytes([0xE0, 0x81, 0x7A, 0xE0, 0x80]) + write(0xFF82, 0xEE) + bytes([0x18, 0xFE])
    return cartridge([(0x150, main), (0x2000, stream), (0x3000, send), (0x3100, fail)])


def printer_reference():
    """Expected print parameters followed by sixteen independently decoded rows."""
    left = bytes([3, 2, 1, 0, 3, 2, 1, 0])
    right = bytes([2, 1, 3, 0, 1, 2, 0, 3])
    return bytes([1, 0x12, 0x1B, 0x40]) + (left + bytes([3]) * 152) * 8 + (bytes([3]) * 152 + right) * 8


def cgb_scratch(cgb, color_hardware=True):
    code = bytearray([0xF3])
    for addr, initial in ((0xFF72, 0), (0xFF73, 0), (0xFF74, 0 if cgb else 0xFF), (0xFF75, 0x8F)):
        code += load(addr) + check(initial if color_hardware else 0xFF)
    for values in ((0xA5, 0x5A, 0x3C, 0x17), (0x5A, 0xA5, 0xC3, 0xE8)):
        for addr, value in enumerate(values, 0xFF72):
            code += write(addr, value)
        for addr, value in enumerate(values, 0xFF72):
            expect = value
            if not color_hardware or (addr == 0xFF74 and not cgb):
                expect = 0xFF
            elif addr == 0xFF75:
                expect = 0x8F | (value & 0x70)
            code += load(addr) + check(expect)
    return cartridge([(0x150, code + PASS), (FAIL_AT, FAIL)], cgb=cgb)


def serial_bit_period_rom(cgb):
    """Sample each 8192/262144 Hz bit period at both exposed CPU speeds."""
    def sample_bits(period):
        read_store = bytes([0xF2, 0x22])
        return bytes([0x0E, 1, 0x21, 0, 0xC2, 0xE0, 2]) + (read_store + bytes((period - 16) // 4)) * 9 + read_store + bytes([0xC9])

    def transaction(fast, interrupts=0xE8):
        sc = 0x83 if fast else 0x81
        sample = 0x2800 if fast else 0x2000
        checks = write(0xFF0F, 0) + write(0xFF01, 0) + bytes([0x3E, sc, 0xCD, sample & 0xFF, sample >> 8])
        checks += bytes([0x21, 0, 0xC2, 0x7E, 0xB7, 0x20, 1, 0x23])
        for i in range(1, 9):
            checks += bytes([0x2A, 0x0E, i]) + check((1 << i) - 1)
        return checks + bytes([0x0E, 9]) + load(0xFF02) + check((0x7C | (sc & 3)) if cgb else 0x7F) + load(0xFF0F) + check(interrupts)

    setup = bytes([0xF3, 0x31, 0xFE, 0xDF]) + wait_stat(1) + wait_stat(2)
    cases = transaction(False) + (transaction(True) if cgb else b"")
    crossing = bytes([0xF0, 0x44, 0xFE, 143, 0x20, 0xFA]) + transaction(False, 0xE9)
    code = setup + cases + crossing + write(0xFF40, 0) + cases
    if cgb:
        code += cgb_double_speed() + cases + write(0xFF40, 0x91) + wait_stat(1) + wait_stat(2) + cases + crossing
    failure = bytes([0x47, 0x40, 0x18, 0xFE])
    return cartridge([(0x150, code + PASS), (0x2000, sample_bits(512)), (0x2800, sample_bits(16)), (FAIL_AT, failure)], cgb=cgb)


def serial_clock_irq(cgb):
    def clock_case(fast):
        sc = 0x81 | (2 if fast else 0)
        pre = 24 if fast else 3072
        post = 176 if fast else 4352
        sc_mask = 0x7C if cgb else 0x7E
        return (
            bytes([0xF3]) + write(0xFF0F, 0) + write(0xFF80, 0) + write(0xFF01, 0x25)
            + write(0xFF02, sc) + bytes(pre // 4)
            + load(0xFF02) + check(sc | sc_mask) + load(0xFF0F) + check(0xE0)
            + bytes((post - pre - 60) // 4) + load(0xFF02) + check((sc & 3) | sc_mask)
            + load(0xFF01) + check(0xFF) + load(0xFF0F) + check(0xE8)
            + bytes([0xFB, 0]) + load(0xFF80) + check(0x47) + load(0xFF0F) + check(0xE0)
        )

    setup = bytes([0xF3, 0x31, 0xFE, 0xDF]) + wait_stat(1) + write(0xFF40, 0) + write(0xFFFF, 8)
    serial_handler = write(0xFF80, 0x47) + bytes([0xD9])
    code = setup + clock_case(False)
    if cgb:
        code += clock_case(True)
        code += bytes([0xF3]) + write(0xFF4D, 1) + bytes([0x10, 0]) + load(0xFF4D) + check(0xFE)
        code += clock_case(False) + clock_case(True)
    return cartridge([(0x150, code + PASS), (0x58, serial_handler), (FAIL_AT, FAIL)], cgb=cgb)


def serial_external_timeout(cgb):
    """A disconnected external-clock transfer waits until the game clears start."""
    wait = write(0xFF04, 0) + bytes([0xF0, 4, 0xFE, 0x80, 0x20, 0xFA])
    fixed = 0x7C if cgb else 0x7E

    def transfer(fast, data):
        mode = 2 if fast else 0
        external = 0x80 | mode
        code = (write(0xFF0F, 0) + write(0xFF01, data) + write(0xFF02, external)
                + wait + load(0xFF02) + check(external | fixed)
                + load(0xFF01) + check(data) + load(0xFF0F) + check(0xE0))
        code += (write(0xFF02, mode) + wait + load(0xFF02) + check(mode | fixed)
                 + load(0xFF01) + check(data) + load(0xFF0F) + check(0xE0))
        code += (write(0xFF01, data ^ 0xFF) + write(0xFF02, 0x81 | mode) + wait
                 + load(0xFF02) + check(1 | mode | fixed) + load(0xFF01) + check(0xFF)
                 + load(0xFF0F) + check(0xE8))
        return code

    code = bytes([0xF3, 0x31, 0xFE, 0xDF]) + wait_stat(1) + write(0xFF40, 0) + write(0xFFFF, 8)
    code += transfer(False, 0xA5)
    if cgb:
        code += transfer(True, 0x53) + cgb_double_speed() + transfer(False, 0x7D) + transfer(True, 0x18)
    failure = bytes([0x47, 0x0E, 2, 0x40, 0x18, 0xFE])
    return cartridge([(0x150, code + PASS), (FAIL_AT, failure)], cgb=cgb)


def wram_echo(cgb):
    failures = []

    def wram_check(value):
        slot = len(failures) + 1
        at = 0x5000 + slot * 8
        failures.append((at, bytes([0x47, 0x0E, value, 0x16, slot, 0x40, 0x18, 0xFE])))
        return bytes([0xFE, value, 0xC2, at & 0xFF, at >> 8])

    code = bytearray([0xF3]) + write(0, 0x0A)
    sentinels = ((0xA000, 0x37), (0xAFFF, 0xC4), (0xB000, 0x9A), (0xBDFF, 0x6B))
    for addr, value in sentinels:
        code += write(addr, value)
    for normal, echo in ((0xC000, 0xE000), (0xCFFF, 0xEFFF)):
        code += write(normal, 0xA6) + load(echo) + wram_check(0xA6)
        code += write(echo, 0x59) + load(normal) + wram_check(0x59)
    banks = range(1, 8) if cgb else (1,)
    for bank in banks:
        code += write(0xFF70, 0xA0 | bank) + load(0xFF70) + wram_check(0xF8 | bank if cgb else 0xFF)
        for addr in (0xD000, 0xDDFF, 0xDE00, 0xDFFF):
            code += write(addr, bank + (addr & 0xFF) % 29 + (addr >> 8 & 0xF))
    for bank in banks:
        code += write(0xFF70, bank if cgb else 7)
        for addr in (0xD000, 0xDDFF, 0xDE00, 0xDFFF):
            expect = bank + (addr & 0xFF) % 29 + (addr >> 8 & 0xF)
            code += load(addr) + wram_check(expect)
            if addr <= 0xDDFF:
                echo = addr + 0x2000
                code += load(echo) + wram_check(expect)
                code += write(echo, expect ^ 0xFF) + load(addr) + wram_check(expect ^ 0xFF)
        code += load(0xE000) + wram_check(0x59) + load(0xCFFF) + wram_check(0x59)
    code += wait_stat(1) + write(0xFF40, 0)
    code += write(0xFE00, 0xB2) + load(0xFE00) + wram_check(0xB2) + load(0xDE00) + wram_check(21 if cgb else 15)
    code += write(0xFF70, 0) + load(0xFF70) + wram_check(0xF8 if cgb else 0xFF)
    code += load(0xD000) + wram_check(0xFE) + load(0xDFFF) + wram_check(39)
    code += write(0xFF70, 1) + load(0xD000) + wram_check(0xFE)
    for addr, value in sentinels:
        code += load(addr) + wram_check(value)
    return cartridge([(0x150, code + PASS), *failures], cgb=cgb, cart_type=0x1A, ram_size=2)


def hdma_hblank_behavior(double):
    """Pan Docs VDMA: active HBlank start, LCD-off one-shot, HALT and resume."""
    src, dest = 0xC120, 0x8A40
    data = bytes(range(0x51, 0xA1))
    sentinel = 0xE7
    failures = []

    def expect(expected, phase):
        index = len(failures) + 1
        at = 0x5000 + index * 8
        failures.append((at, bytes([0x47, 0x0E, expected, 0x16, phase, 0x40, 0x18, 0xFE])))
        return bytes([0xFE, expected, 0xC2, at & 255, at >> 8])

    def value(addr, wanted, phase):
        return load(addr) + expect(wanted, phase)

    def line(ly):
        return bytes([0xF0, 0x44, 0xFE, ly, 0x20, 0xFA])

    def addresses():
        return (write(0xFF51, src >> 8) + write(0xFF52, src & 255)
                + write(0xFF53, dest >> 8) + write(0xFF54, dest & 255))

    def arm(blocks):
        return addresses() + write(0xFF55, 0x80 + blocks - 1)

    def fresh():
        return wait_stat(1) + write(0xFF40, 0) + fill_pairs(dest, len(data) // 2, sentinel, sentinel)

    def region(end, phase, written=None):
        written = end if written is None else written
        return b"".join(value(dest + i, data[i] if i < written else sentinel, phase) for i in range(end))

    def edge(n):
        return line(n) + wait_stat(0)

    code = bytes.fromhex("f3 31 fe df") + write(0xFF00, 0x30) + write(0xFFFF, 0)
    code += bytes.fromhex("f0 4d e6 81") + expect(0, 1)
    if double:
        code += write(0xFF4D, 1) + bytes.fromhex("10 00 f0 4d e6 81") + expect(0x80, 1)
    code += copy(0x3000, src, len(data)) + fresh() + write(0xFF40, 0x91) + addresses()
    def first_block_sample():
        return load(dest) + bytes.fromhex("4f f0 44") + expect(8, 2) + bytes([0x79]) + expect(data[0], 2)

    code += edge(8) + write(0xFF55, 0x82) + first_block_sample()
    code += value(0xFF55, 1, 2)
    code += edge(9) + value(0xFF55, 0, 3) + value(dest + 16, data[16], 3)
    code += value(dest + 32, sentinel, 3) + edge(10) + value(0xFF55, 0xFF, 3)
    code += line(144) + region(48, 4)

    code += fresh() + arm(3) + value(0xFF55, 1, 5) + value(dest, data[0], 5)
    code += bytes(240) + value(0xFF55, 1, 6) + region(48, 6, 16)
    code += write(0xFF40, 0x91) + line(144) + value(0xFF55, 0xFF, 7) + region(48, 7)

    code += fresh() + write(0xFF40, 0x91) + line(144) + arm(5)
    code += line(4) + value(0xFF55, 0, 8) + write(0xFF0F, 0) + write(0xFFFF, 1)
    code += bytes.fromhex("76 00") + value(0xFF44, 144, 9) + value(0xFF55, 0, 9)
    code += region(80, 10, 64) + write(0xFFFF, 0) + line(14) + value(0xFF55, 0xFF, 11)
    code += line(144) + value(dest + 64, data[64], 11) + value(dest + 79, data[79], 11)

    code += fresh() + write(0xFF40, 0x91) + line(144) + arm(3)
    code += line(1) + value(0xFF55, 1, 12) + write(0xFF55, 0)
    code += bytes.fromhex("f0 55 e6 80") + expect(0x80, 12)
    code += line(144) + region(48, 13, 16)

    def measure_block(port, phase):
        start = write(0xFF04, 0) + write(0xFF05, 0) + write(port, 0x80) + load(0xFF05)
        return start + bytes([0x4F]) + value(0xFF44, phase, 14)

    code += fresh() + write(0xFF40, 0x91) + addresses() + write(0xFF07, 5)
    code += edge(7) + measure_block(0xFF80, 7) + bytes([0x41])
    code += edge(8) + measure_block(0xFF55, 8) + bytes.fromhex("79 90") + expect(4 if double else 2, 15)
    code += value(dest, data[0], 15) + value(0xFF55, 0xFF, 15)
    return cartridge([(0x150, code + PASS), (0x3000, data), *failures], cgb=True)


def hdma_countdown(double):
    failures = []

    def hdma_check(value):
        slot = len(failures) + 1
        at = 0x5000 + slot * 8
        failures.append((at, bytes([0x47, 0x0E, value, 0x16, slot, 0x40, 0x18, 0xFE])))
        return bytes([0xFE, value, 0xC2, at & 0xFF, at >> 8])

    def line(n):
        return bytes([0xF0, 0x44, 0xFE, n, 0x20, 0xFA])

    def length(value):
        return load(0xFF55) + hdma_check(value)

    def begin(dst):
        return (
            write(0xFF51, 0xC0) + write(0xFF52, 0x07)
            + write(0xFF53, dst >> 8) + write(0xFF54, (dst & 0xFF) | 0x0E)
            + write(0xFF55, 0x83) + length(3)
        )

    def region(addr, data):
        return b"".join(load(addr + i) + hdma_check(x) for i, x in enumerate(data))

    data = bytes(range(0xA0, 0xE0))
    code = bytes([0xF3, 0x31, 0xFE, 0xDF])
    if double:
        code += write(0xFF4D, 1) + bytes([0x10, 0]) + load(0xFF4D) + hdma_check(0xFE)
    code += wait_stat(1) + write(0xFF40, 0)
    code += copy(0x3000, 0xC000, len(data))
    code += fill_pairs(0x8800, 32, 0x44, 0x55)
    code += write(0xFF40, 0x91) + line(144) + begin(0x8800)
    code += line(150) + length(3)
    for ly, left in enumerate((2, 1, 0, 0xFF), 1):
        code += line(ly) + length(left)
    code += line(144) + region(0x8800, data)
    return cartridge([(0x150, code + PASS), (0x3000, data), *failures], cgb=True)


def joypad_edge_irq(cgb):
    def p1(value):
        return load(0xFF00) + bytes([0xE6, 15]) + check(value)

    def quiet(count):
        return load(0xFF81) + check(count) + load(0xFF0F) + bytes([0xE6, 0x10]) + check(0)

    frames = wait_stat(0) + wait_stat(1)
    release = bytes([0xF0, 0, 0xE6, 0xF, 0xFE, 0xF, 0x20, 0xF8])
    joy_handler = bytes([0xF5, 0xF0, 0x81, 0x3C, 0xE0, 0x81, 0xF0, 0, 0xE6, 0xF, 0xE0, 0x80, 0xF1, 0xD9])
    code = bytes([0xF3, 0x31, 0xFE, 0xDF]) + write(0xFF00, 0x10)
    code += write(0xFF80, 0) + write(0xFF81, 0) + write(0xFFFF, 0x10) + write(0xFF0F, 0)
    code += bytes([0xFB, 0x00, 0x76]) + load(0xFF80) + check(0x0E) + quiet(1)
    code += frames * 2 + write(0xFF00, 0x10) + p1(0x0E) + quiet(1)
    code += release + p1(0x0F) + quiet(1)
    code += write(0xFF00, 0x30) + frames * 5 + p1(0x0F) + quiet(1)
    code += write(0xFF00, 0x20) + bytes([0, 0]) + load(0xFF80) + check(0x0B) + quiet(2)
    code += release + p1(0x0F) + quiet(2)
    code += bytes([0x76]) + p1(0x0B) + load(0xFF80) + check(0x0B) + quiet(3)
    code += wait_stat(1) + write(0xFF40, 0) + fill_pairs(0xFE00, 0x50, 0x6D, 0x92)
    return cartridge([(0x150, code + bytes([0x18, 0xFE])), (0x60, joy_handler), (FAIL_AT, bytes([0x18, 0xFE]))], cgb=cgb)


def joypad_usage(cgb):
    """Pan Docs: A and Right share P10 when both groups are selected; Up wakes STOP."""
    def p1(value):
        return load(0xFF00) + bytes([0xE6, 15]) + check(value)

    def count(value):
        return load(0xFF81) + check(value)

    frames = wait_stat(0) + wait_stat(1)
    release = bytes([0xF0, 0, 0xE6, 15, 0xFE, 15, 0x20, 0xF8])
    handler = bytes([0xF5, 0xF0, 0x81, 0x3C, 0xE0, 0x81, 0xF1, 0xD9])
    code = bytes([0xF3, 0x31, 0xFE, 0xDF]) + write(0xFF00, 0)
    code += write(0xFF81, 0) + write(0xFFFF, 0x10) + write(0xFF0F, 0)
    code += bytes([0xFB, 0, 0x76]) + p1(14) + count(1)
    code += write(0xFF80, 0x51) + frames * 3 + p1(14) + count(1)
    code += write(0xFF80, 0x52) + frames * 2 + p1(14) + count(1)
    code += release + count(1) + write(0xFF00, 0x20) + p1(15)
    code += write(0xFF80, 0x53) + bytes([0x10, 0]) + p1(11) + count(2)
    code += wait_stat(1) + write(0xFF40, 0) + fill_pairs(0xFE00, 0x50, 0x61, 0x4B)
    fail = wait_stat(1) + write(0xFF40, 0) + load(0xFF80) + bytes([0xEA, 0, 0xFE, 0x18, 0xFE])
    return cartridge([(0x150, code + bytes([0x18, 0xFE])), (0x60, handler),
                      (FAIL_AT, fail)], cgb=cgb)


def speed_switch_key1(cgb):
    code = bytearray([0xF3])
    for value, low in ((0xFE, 0x7E), (0xFF, 0x7F), (0x00, 0x7E), (0x01, 0x7F)):
        code += write(0xFF4D, value) + load(0xFF4D) + check(low if cgb else 0xFF)
    if cgb:
        code += bytes([0x10, 0]) + load(0xFF4D) + check(0xFE)
        code += write(0xFF4D, 0xFF) + load(0xFF4D) + check(0xFF)
        code += bytes([0x10, 0]) + load(0xFF4D) + check(0x7E)
    return cartridge([(0x150, code + PASS), (FAIL_AT, FAIL)], cgb=cgb)


def oam_dma_double_speed():
    """CGB/AGB hardware capture: AntonioND gbc-hw-tests 631e600, dma_timing_dblspeed."""
    setup = bytes([0xF3]) + wait_stat(1) + write(0xFF40, 0)
    setup += write(0xFF00, 0x30) + write(0xFFFF, 0) + write(0xFF4D, 1) + bytes([0x10, 0])
    setup += load(0xFF4D) + check(0xFE)
    setup += copy(0x1800, 0xC000, 160) + write(0xC100, 0xDB)
    main = bytearray(setup)
    failures = []
    ruler = bytes.fromhex("97 98 99 9a 9b 9c 9d 9e 9f db db db db db db db db db db db")
    for phase, expected in enumerate(ruler):
        fail = 0x1900 + phase * 8
        main += write(0xFF46, 0xC0) + bytes([0x3E, 37, 0x3D, 0x20, 0xFD]) + bytes(phase)
        main += load(0xC100) + bytes(40)
        main += bytes([0xFE, expected, 0xC2, fail & 255, fail >> 8])
        failures.append((fail, bytes([0x47, 0x0E, expected, 0x16, phase, 0x40, 0x18, 0xFE])))
    main += bytes([0x21, 0, 0xFE, 0x11, 0, 0x18, 0x06, 160])
    main += bytes([0x1A, 0xBE, 0xC2, FAIL_AT & 255, FAIL_AT >> 8, 0x13, 0x23, 0x05, 0x20, 0xF6])
    return cartridge([(0x150, main + PASS), (0x1800, bytes(range(160))), *failures, (FAIL_AT, FAIL)], cgb=True)


def apu_clock_pulse_setup():
    main = bytes([0xF3, 0x31, 0xFE, 0xDF])
    for addr, value in ((0xFF26, 0), (0xFF26, 0x80), (0xFF24, 0x77), (0xFF25, 0x22),
                        (0xFF16, 0x80), (0xFF17, 0xF0), (0xFF18, 0x80), (0xFF19, 0x87)):
        main += write(addr, value)
    return main


def apu_pulse_clock(cgb=False):
    """Pan Docs Audio and AUD2LOW: the CH2 period is 4096 master dots at $780."""
    main = apu_clock_pulse_setup()
    main += bytes.fromhex("40 01 00 20 cd 00 03 40")
    if cgb:
        main += write(0xFF4D, 1) + bytes.fromhex("10 00 f0 4d e6 80") + check(0x80)
        main += bytes.fromhex("40 01 00 40 cd 00 03 40")
    main += bytes.fromhex("18 fe")
    return cartridge([(0x150, main), (0x300, bytes.fromhex("0b 78 b1 20 fb c9")),
                      (FAIL_AT, bytes.fromhex("18 fe"))], cgb=cgb)


def apu_pulse_lcd(cgb=False, intervals=4, double_intervals=4):
    """Collect one sustained CH2 window over four VBlank IRQ intervals."""
    def capture(n):
        irq = write(0xFF07, 0) + write(0xFFFF, 1) + write(0xFF0F, 0)
        return irq + bytes.fromhex("fb 00 76 00 40") + bytes([0x76]) * n + bytes.fromhex("00 40 f3")

    main = apu_clock_pulse_setup() + vblank_timer_arm(70224 // 16) + capture(intervals)
    if cgb:
        main += cgb_double_speed() + vblank_timer_arm(2 * 70224 // 16) + capture(double_intervals)
    return cartridge([(0x150, main + bytes.fromhex("18 fe")), *vblank_timer_vectors(),
                      (FAIL_AT, bytes.fromhex("18 fe"))], cgb=cgb)


def vdma_address_ports(wrong_source=False):
    """Pan Docs VDMA: independent address bytes, alignment, and retained counters."""
    init = bytes([0xF3, 0x31, 0xFE, 0xDF]) + wait_stat(1) + write(0xFF40, 0)
    init += write(0x8000, 0xD7)
    failures = []

    def expect(addr, value):
        index = len(failures) + 1
        pc = 0x4400 + 12 * index
        failures.append((pc, bytes([0x47, 0x0E, value, 0x16, index & 255, 0x1E, index >> 8,
                                    0x40, 0x18, 0xFE])))
        return load(addr) + bytes([0xFE, value, 0xC2, pc & 255, pc >> 8])

    def ports(src, dst):
        return b"".join(write(r, value) for r, value in zip(range(0xFF51, 0xFF55),
                                                          (src >> 8, src & 255, dst >> 8, dst & 255), strict=True))

    def pattern(seed):
        return bytes(seed ^ (7 * i) for i in range(16))

    def transfer(destination, seed):
        return write(0xFF55, 0) + b"".join(expect(destination+i, v) for i,v in enumerate(pattern(seed)))

    def read_ports():
        return b"".join(expect(r, 0xFF) for r in range(0xFF51, 0xFF55))

    main = init + ports(0x203F, 0xEA4F) + read_ports()
    main += load(0xFF4D) + bytes([0xFE, 0xFF, 0xCA, 0, 0x21])
    main += write(0xFF4F, 0)
    for offset, seed in ((0x30, 0xA2), (0x40, 0x59), (0x50, 0xE1)):
        main += b"".join(write(0xC000 + offset + i, v) for i,v in enumerate(pattern(seed)))
    main += write(0x8A3F, 0x78) + write(0x8A70, 0x9B)
    main += transfer(0x8A40, 0x33) + read_ports()
    main += transfer(0x8A50, 0x84)
    main += write(0xFF51, 0x20 if wrong_source else 0xC0) + transfer(0x8A60, 0xE1)
    main += expect(0x8A3F, 0x78) + expect(0x8A70, 0x9B)
    for low in range(16):
        main += write(0xFF52, 0x30 | low) + write(0xFF54, 0x80 | (low ^ 15))
        main += transfer(0x8A80, 0xA2) + read_ports()
    main += ports(0x2030, 0xFAAF) + transfer(0x9AA0, 0x33) + expect(0x8000, 0xD7) + PASS
    dmg = write(0xFF55, 0) + read_ports() + expect(0x8000, 0xD7) + PASS
    return cartridge([(0x150, main), (0x2100, dmg), (0x2030, pattern(0x33)),
                      (0x2040, pattern(0x84)), (0x2050, pattern(0x37)), *failures], cgb=True)


def vdma_tricks(double):
    """Pan Docs VDMA: continue past 128 tiles, repeat a source, retarget HDMA and VBK."""
    def addresses(src, dst):
        return b"".join(write(0xFF51 + i, v) for i, v in enumerate((src >> 8, src & 255, dst >> 8, dst & 255)))

    def same_bytes(dst, src, n):
        return (
            bytes([0x21, dst & 255, dst >> 8, 0x11, src & 255, src >> 8, 0x01, n & 255, n >> 8])
            + bytes([0x1A, 0xBE, 0xC2, FAIL_AT & 255, FAIL_AT >> 8, 0x13, 0x23, 0x0B, 0x78, 0xB1, 0x20, 0xF4])
        )

    def exact_region(addr, data):
        return b"".join(load(addr + i) + check(v) for i, v in enumerate(data))

    def line(n):
        return bytes([0xF0, 0x44, 0xFE, n, 0x20, 0xFA])

    def fill_bank(bank, a, b):
        return (
            write(0xFF4F, bank) + fill_pairs(0xC900, 8, a, b) + addresses(0xC900, 0x8000)
            + bytes([0x01, 0x00, 0x02, 0xAF, 0xE0, 0x55, 0xE0, 0x52, 0x0B, 0x78, 0xB1, 0x20, 0xF6])
        )

    def bank_contents(bank, a, b):
        return (
            write(0xFF4F, bank) + bytes([0x21, 0, 0x80, 0x01, 0, 0x10])
            + bytes([0x2A]) + check(a) + bytes([0x2A]) + check(b)
            + bytes([0x0B, 0x78, 0xB1, 0x20, 0xEF])
        )

    data = bytes(0xA5 ^ (i & 15) ^ (i >> 4) for i in range(130 * 16))
    main = bytes([0xF3, 0x31, 0xFE, 0xDF]) + wait_stat(1) + write(0xFF40, 0)
    if double:
        main += write(0xFF00, 0x30) + write(0xFFFF, 0) + write(0xFF4D, 1) + bytes([0x10, 0])
        main += load(0xFF4D) + check(0xFE)
    main += write(0xFF4F, 0) + copy(0x2000, 0xC000, len(data)) + addresses(0xC000, 0x8000)
    main += write(0xFF80, 1) + write(0xFF55, 127) + write(0xFF55, 1)
    main += same_bytes(0x8000, 0x2000, len(data))
    main += write(0xFF80, 2) + fill_bank(0, 0x96, 0x69) + fill_bank(1, 0x3C, 0xC3)
    main += bank_contents(0, 0x96, 0x69) + bank_contents(1, 0x3C, 0xC3)
    main += write(0xFF80, 3) + write(0xFF4F, 0) + write(0xFF40, 0x91) + line(144)
    main += addresses(0xC020, 0x8800) + write(0xFF55, 0x81)
    main += line(1) + load(0xFF55) + check(0) + write(0xFF4F, 1)
    main += line(2) + load(0xFF55) + check(0xFF)
    main += addresses(0xC240, 0x8820) + write(0xFF55, 0x80)
    main += line(144) + write(0xFF40, 0) + load(0xFF55) + check(0xFF)
    main += exact_region(0x8800, bytes([0x3C, 0xC3] * 8) + data[0x30:0x40] + data[0x240:0x250])
    main += write(0xFF4F, 0)
    main += exact_region(0x8800, data[0x20:0x30] + bytes([0x96, 0x69] * 16))
    fail = bytes([0xF0, 0x80, 0x57, 0x40, 0x18, 0xFE])
    return cartridge([(0x150, main + PASS), (0x2000, data), (FAIL_AT, fail)], cgb=True)


def irq_pending_masks(cgb):
    """Pan Docs interrupt priorities: independently raised sources wait under DI and IE."""
    main = bytes([0xF3, 0x31, 0xFE, 0xDF, 0x21, 0, 0xC0])
    main += wait_stat(0) + write(0xFFFF, 0) + write(0xFF0F, 0)
    main += write(0xFF05, 0xFF) + write(0xFF06, 0x42) + write(0xFF07, 0x05)
    main += wait_stat(1) + write(0xFF07, 0) + load(0xFF0F) + bytes([0xE6, 0x1F]) + check(5)
    main += write(0xFFFF, 4) + bytes([0xFB, 0, 0x7D]) + check(1)
    main += load(0xFF0F) + bytes([0xE6, 0x1F, 0xFE, 1, 0xC2, 0x20, 0x3F])
    main += write(0xFFFF, 1) + bytes([0]) + interrupt_check((0x50, 0x40))
    timer = bytes([0x3E, 0x50, 0x22, 0xD9])
    vblank = bytes([0x3E, 0x40, 0x22, 0xD9])
    failure = bytes([0x47, 0x0E, 1, 0x16, 1, 0x40, 0x18, 0xFE])
    return cartridge([(0x150, main), (0x50, timer), (0x40, vblank), (0x3F20, failure), (FAIL_AT, FAIL)], cgb=cgb)


def irq_nested_both_priorities(cgb):
    """Pan Docs nesting: an explicit EI permits both a higher- and lower-priority IRQ."""
    main = interrupt_setup(0x08) + write(0xFFFF, 0x09) + bytes([0x21, 0, 0xC0, 0xFB, 0])
    main += interrupt_check((0x58, 0x5A, 0x40, 0x42, 0x59))
    serial = bytes([0x3E, 0x58, 0x22]) + write(0xFF0F, 0x01)
    serial += bytes([0x00, 0x7D]) + check(1) + bytes([0x3E, 0x5A, 0xFB, 0x22])
    serial += bytes([0x7D, 0xFE, 4, 0xC2, 0x20, 0x3F, 0x3E, 0x59, 0x22, 0xD9])
    vblank = bytes([0x3E, 0x40, 0x22, 0x3E, 0x42, 0x22, 0xD9])
    failure = bytes([0x47, 0x0E, 4, 0x16, 2, 0x40, 0x18, 0xFE])
    return cartridge([(0x150, main), (0x58, bytes([0xC3, 0, 3])), (0x300, serial), (0x40, vblank), (0x3F20, failure), (FAIL_AT, FAIL)], cgb=cgb)


def apu_envelope_paces(cgb=False, altered=False):
    """Pan Docs: each nonzero envelope pace applies one step every n 64-Hz clocks."""
    main = bytes.fromhex("f3 31 fe df")
    for double in range(2 if cgb else 1):
        if double:
            main += write(0xFF4D, 1) + bytes.fromhex("10 00 f0 4d e6 80") + check(0x80)
        for add in (False, True):
            for pace in range(8):
                val = ((13 if add else 2) << 4) | (8 if add else 0) | pace
                bad = altered and double == 0 and add and pace == 2
                main += write(0xFF26, 0) + write(0xFF04, 0) + write(0xFF26, 0x80)
                for addr, value in ((0xFF10, 0), (0xFF11, 0x80), (0xFF12, val), (0xFF13, 0), (0xFF14, 0x87),
                                    (0xFF16, 0x80), (0xFF17, val + int(bad)), (0xFF18, 0), (0xFF19, 0x87),
                                    (0xFF21, val), (0xFF22, 0x50), (0xFF23, 0x80)):
                    main += write(addr, value)
                main += bytes([0x40, 0x16, (3 * pace + 4) * 8, 0x0E, 0x20 if double else 0x10])
                main += bytes.fromhex("cd 00 18 40")
        main += write(0xFF26, 0) + write(0xFF04, 0) + write(0xFF26, 0x80)
        main += b"".join(write(addr, 0xF0) for addr in range(0xFF30, 0xFF40))
        for volume in range(4):
            main += write(0xFF1A, 0) + write(0xFF1C, volume << 5) + write(0xFF1A, 0x80)
            main += write(0xFF1D, 0) + write(0xFF1E, 0x86)
            main += bytes([0x40, 0x16, 8, 0x0E, 0x20 if double else 0x10]) + bytes.fromhex("cd 00 18 40")
    delay = bytes.fromhex("f0 04 a1 28 fb f0 04 a1 20 fb 15 20 f3 c9")
    return cartridge([(0x150, main + bytes.fromhex("18 fe")), (0x1800, delay), (FAIL_AT, bytes.fromhex("18 fe"))], cgb=cgb)


def cgb_header_mode_rom(header, color_hardware):
    """Check three enhancement gates and ordinary execution on monochrome hardware."""
    native = bool(header & 0x80 and color_hardware)
    failures = []

    def expect(value):
        slot = len(failures) + 1
        at = FAIL_AT + slot * 8
        failures.append((at, bytes([0x47, 0x0E, value, 0x16, slot, 0x40, 0x18, 0xFE])))
        return bytes([0xFE, value, 0xC2, at & 0xFF, at >> 8])

    code = bytes([0xF3]) + wait_stat(1) + write(0xFF40, 0)
    code += write(0xFF4F, 1) + load(0xFF4F) + expect(0xFF if native or not color_hardware else 0xFE)
    code += write(0xFF4F, 0) + load(0xFF4F) + expect(0xFE if color_hardware else 0xFF)
    code += write(0xFF4D, 1) + load(0xFF4D) + expect(0x7F if native else 0xFF)
    code += write(0xFF4D, 0) + load(0xFF4D) + expect(0x7E if native else 0xFF)
    data = bytes(range(0x61, 0x71))
    code += copy(0x3000, 0xC000, len(data))
    code += fill_pairs(0x8000, 8, 0x23, 0x45)
    for addr, value in zip(range(0xFF51, 0xFF56), (0xC0, 0, 0, 0, 0)):
        code += write(addr, value)
    for i, byte in enumerate(data):
        code += load(0x8000 + i) + expect(byte if native else (0x23, 0x45)[i & 1])
    rom = bytearray(cartridge([(0x150, code + PASS), (0x3000, data), *failures]))
    rom[0x143] = header
    rom[0x14D] = (-sum(rom[0x134:0x14D]) - 25) & 0xFF
    total = (sum(rom) - rom[0x14E] - rom[0x14F]) & 0xFFFF
    rom[0x14E:0x150] = total.to_bytes(2, "big")
    return bytes(rom)


def vram_bank_register_rom(cgb, compat=False):
    """Exercise all VBK write values, bank isolation and the compatibility lock."""
    code = bytes([0xF3]) + wait_stat(1) + write(0xFF40, 0)
    spans = (0x8000, 0x97FF, 0x9800, 0x9FFF)
    for double in range(1 + cgb):
        if double:
            code += cgb_double_speed() + load(0xFF4D) + check(0xFE)
        for value in range(256):
            expected = (0xFE | (value & 1)) if cgb else (0xFE if compat else 0xFF)
            code += write(0xFF4F, value) + load(0xFF4F) + check(expected)
        for bank in (0, 1):
            code += write(0xFF4F, 0xA4 | bank)
            for i, addr in enumerate(spans):
                code += write(addr, 0x29 + 0x71 * bank + 3 * i)
        for bank in (0, 1):
            code += write(0xFF4F, 0xF2 | bank)
            for i, addr in enumerate(spans):
                code += load(addr) + check(0x29 + 0x71 * (bank if cgb else 1) + 3 * i)
    return cartridge([(0x150, code + PASS), (FAIL_AT, FAIL)], cgb=cgb)


def vram_bank_render_rom(upper=False):
    """Select palette and per-tile bank independently while CPU VBK selects bank 1."""
    code = bytes([0xF3]) + wait_stat(1) + write(0xFF40, 0)
    code += write(0xFF42, 0) + write(0xFF43, 0) + write(0xFF4F, 0)
    code += fill_pairs(0x8000, 8, 0xFF, 0)
    tilemap = 0x9C00 if upper else 0x9800
    for addr in range(0x9800, 0xA000, 0x100):
        code += fill_pairs(addr, 128, 0, 0)
    code += write(0xFF4F, 1) + fill_pairs(0x8000, 8, 0, 0xFF)
    for addr in range(0x9800, 0xA000, 0x100):
        code += fill_pairs(addr, 128, 0, 0)
    code += copy(0x4000, tilemap, 1024)
    code += write(0xFF68, 0x80)
    colors = struct.pack("<8H", 0, 0x001F, 0x03E0, 0, 0, 0x7C00, 0x7FFF, 0)
    code += b"".join(write(0xFF69, value) for value in colors)
    code += write(0xFF40, 0x99 if upper else 0x91) + bytes.fromhex("18 fe")
    attributes = bytes([0x00, 0x08, 0x01, 0x09]) * 256
    return cartridge([(0x150, code), (0x4000, attributes)], cgb=True)


def vram_bank_render_png():
    """The four attribute combinations form red, green, blue and white tile stripes."""
    colors = tuple(bytes(color) for color in ((255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 255)))
    row = b"".join(color * 8 for color in colors) * 5
    return raster_png(row * 144, channels=3)


def ppu_vblank_span(cgb):
    """STAT Mode 1 and Mode 2 IRQs sample TIMA at the same instruction boundary."""
    failures = []

    def expect(value):
        slot = len(failures) + 1
        at = FAIL_AT + 8 * slot
        failures.append((at, bytes([0x47, 0x0E, value, 0x16, slot, 0x40, 0x18, 0xFE])))
        return bytes([0xFE, value, 0xC2, at & 255, at >> 8])

    def sample(fast):
        code = wait_stat(2) + write(0xFFFF, 2) + write(0xFF0F, 0)
        code += write(0xFF07, 0) + write(0xFF05, 0) + write(0xFF06, 0) + write(0xFF07, 5)
        code += write(0xFF45, 0xFF) + wait_stat(3)
        code += bytes([0x06, 0]) + write(0xFF41, 0x10) + write(0xFF0F, 0)
        code += bytes([0xFB, 0, 0x76, 0])
        code += bytes([0x78]) + expect(1) + bytes([0x7B]) + expect(144)
        code += write(0xFF41, 0x20) + bytes([0x76, 0, 0xF3, 0x78]) + expect(2)
        code += bytes([0x7B]) + expect(0) + bytes([0x7C, 0x95])
        code += expect((4560 * (2 if fast else 1) // 16) & 255) + write(0xFF41, 0)
        return code

    irq = bytes.fromhex("f5 f0 05 6c 67 f0 44 5f 04 f1 d9")
    code = bytes.fromhex("f3 31 fe df") + sample(False)
    if cgb:
        code += cgb_double_speed() + sample(True)
    return cartridge([(0x150, code + PASS), (0x48, irq), (FAIL_AT, FAIL), *failures], cgb=cgb)


def ppu_lcd_stat_lyc(cgb):
    """Exercise STAT source blocking and LYC readback across a VBlank LCD restart."""
    failures = []

    def expect(value):
        slot = len(failures) + 1
        at = FAIL_AT + 8 * slot
        failures.append((at, bytes([0x47, 0x0E, value, 0x16, slot, 0x40, 0x18, 0xFE])))
        return bytes([0xFE, value, 0xC2, at & 255, at >> 8])

    def stat(mask, value):
        return load(0xFF41) + bytes([0xE6, mask]) + expect(value)

    def pending(value):
        return load(0xFF0F) + bytes([0xE6, 2]) + expect(value)

    def lyc(value):
        return write(0xFF45, value) + load(0xFF45) + expect(value)

    code = bytes([0xF3]) + write(0xFFFF, 0)
    code += bytes.fromhex("f0 44 fe 8f 20 fa") + wait_stat(3)
    code += lyc(0xFF) + write(0xFF41, 0x57) + stat(0xFF, 0xD3)
    code += write(0xFF0F, 0) + pending(0)
    code += wait_stat(1) + load(0xFF44) + expect(144) + pending(2)
    code += write(0xFF0F, 0) + lyc(144) + stat(7, 5) + pending(0)
    code += write(0xFF41, 0x40) + stat(0x7F, 0x45) + pending(0)
    code += lyc(0xFF) + stat(7, 1) + pending(0)
    code += bytes.fromhex("f0 44 e0 45") + stat(7, 5) + pending(2)
    code += write(0xFF40, 0) + load(0xFF40) + expect(0) + bytes(128)
    code += load(0xFF44) + expect(0) + stat(3, 0) + lyc(0xA5)
    code += write(0xFF41, 0) + write(0xFF0F, 0)
    code += write(0xFF40, 0x91) + load(0xFF40) + expect(0x91)
    code += wait_stat(1) + load(0xFF44) + expect(144)
    return cartridge([(0x150, code + PASS), (FAIL_AT, FAIL), *failures], cgb=cgb)


def ppu_lcd_blank_lifecycle(cgb, stage):
    """Observe disabled, first-restarted and later LCD output after a dark frame."""
    code = bytes([0xF3]) + wait_stat(1) + write(0xFF40, 0)
    code += write(0xFF42, 0) + write(0xFF43, 0) + write(0xFF47, 0xFF)
    code += fill_pairs(0x8000, 8, 0, 0)
    code += copy(0x3000, 0x9800, 1024)
    if cgb:
        code += write(0xFF68, 0x80) + write(0xFF69, 0) + write(0xFF69, 0)
        code += write(0xFF4F, 1) + copy(0x3000, 0x9800, 1024) + write(0xFF4F, 0)
    code += write(0xFF40, 0x91)
    code += (wait_stat(0) + wait_stat(1)) * 4
    if stage != "before":
        code += write(0xFF40, 0)
        iterations = 1 if stage == "short" else 20
        code += bytes([0x0E, iterations, 0x06, 0, 0x05, 0x20, 0xFD, 0x0D, 0x20, 0xF8])
    if stage in ("first", "after"):
        code += write(0xFF40, 0x91) + wait_stat(1)
        if stage == "after":
            code += (wait_stat(0) + wait_stat(1)) * 2
    code += bytes([0x40, 0x18, 0xFE])
    return cartridge([(0x150, code), (0x3000, bytes(1024))], cgb=cgb)


def ppu_fine_scx(cgb):
    """Show every fine-X offset at line start without changing the tile map."""
    code = bytes([0xF3]) + wait_stat(1) + write(0xFF40, 0)
    code += write(0xFF42, 0) + write(0xFF43, 0) + write(0xFF47, 0xE4)
    code += fill_pairs(0x8000, 8, 0x33, 0x0F) + fill_pairs(0x8010, 8, 0x55, 0x33)
    code += copy(0x4000, 0x9800, 1024)
    if cgb:
        code += write(0xFF4F, 1) + copy(0x4400, 0x9800, 1024) + write(0xFF4F, 0)
        code += write(0xFF68, 0x80)
        code += b"".join(write(0xFF69, v) for v in struct.pack("<4H", 0x7FFF, 0x001F, 0x03E0, 0x7C00))
    code += write(0xFF40, 0x91) + wait_stat(1)
    loop = 0x150 + len(code)
    code += write(0xFF43, 0)
    for scx in range(1, 8):
        code += bytes([0xF0, 0x44, 0xFE, 16 * scx - 1, 0x20, 0xFA]) + wait_stat(0)
        code += write(0xFF43, scx)
    code += wait_stat(1) + bytes([0xC3, loop & 255, loop >> 8])
    return cartridge([(0x150, code), (0x4000, bytes([0, 1]) * 512), (0x4400, bytes(1024))], cgb=cgb)


def ppu_fine_scx_reference(x, y, cgb):
    """Read exact initial visible pixels from two distinct 8-pixel tiles."""
    colors = ((255, 255, 255), (255, 0, 0), (0, 255, 0), (0, 0, 255)) if cgb else (
        (255,) * 3, (170,) * 3, (85,) * 3, (0,) * 3,
    )
    palette_indices = (0, 0, 1, 1, 2, 2, 3, 3, 0, 1, 2, 3, 0, 1, 2, 3)
    offset = min(y // 16, 7)
    return colors[palette_indices[(x + offset) % len(palette_indices)]]


WINDOW_EDGE_CASES = ((166, 1), (167, 1), (7, 143), (7, 144))


def ppu_mode2_selection(free_slot=False):
    """Pan Docs OAM: select the first ten Y-overlaps, even if X is offscreen."""
    code = bytes([0xF3]) + wait_stat(1) + write(0xFF40, 0)
    code += write(0xFF42, 0) + write(0xFF43, 0) + write(0xFF47, 0xE4) + write(0xFF48, 0xE4)
    code += fill_pairs(0x8000, 8, 0, 0) + fill_pairs(0x8010, 8, 255, 255)
    code += copy(0x4000, 0x9800, 1024) + copy(0x4400, 0xFE00, 160)
    palette = write(0xFF4F, 1) + copy(0x4000, 0x9800, 1024) + write(0xFF4F, 0)
    palette += write(0xFF68, 0x80) + write(0xFF69, 255) + write(0xFF69, 127)
    palette += write(0xFF6A, 0x86) + write(0xFF6B, 0) + write(0xFF6B, 0)
    code += load(0xFF4D) + bytes([0xFE, 0xFF, 0x28, len(palette)]) + palette
    code += write(0xFF40, 0x93) + bytes.fromhex("18 fe")

    def row(y, spare):
        return (bytes([y, 0, 1, 0]) * 8 + bytes([0 if spare else y, 0, 1, 0])
                + bytes([y, 48, 1, 0, y, 24, 1, 0]))

    oam = row(40, free_slot) + row(80, True) + bytes(72)
    return cartridge([(0x150, code), (0x4000, bytes(1024)), (0x4400, oam)], cgb=True)


def ppu_mode2_selection_reference(x, y):
    """Visible tenth candidate and an eleventh drawn only with a slot free."""
    black = ((24 <= y < 32 or 64 <= y < 72) and 40 <= x < 48) or (64 <= y < 72 and 16 <= x < 24)
    return (0 if black else 255,) * 3


def ppu_window_edge(wx, wy):
    """Pan Docs Window: the last visible WX/WY and the first off-screen values."""
    setup = bytes([0xF3]) + wait_stat(1) + write(0xFF40, 0)
    setup += write(0xFF42, 0) + write(0xFF43, 0) + write(0xFF47, 0xE4)
    setup += copy(0x4010, 0x8000, 32) + copy(0x4100, 0x9800, 2048)
    palette = write(0xFF4F, 1) + copy(0x4900, 0x9800, 2048) + write(0xFF4F, 0)
    palette += write(0xFF68, 0x80) + b"".join(write(0xFF69, value) for value in (255, 127, 0, 0, 0, 0, 0, 0))
    setup += load(0xFF4D) + bytes.fromhex("fe ff") + bytes([0x28, len(palette)]) + palette
    setup += write(0xFF4A, wy) + write(0xFF4B, wx) + write(0xFF40, 0xF1) + bytes.fromhex("18 fe")
    tile = bytes(16) + bytes((255, 255, 255, 255, 255, 255, 0, 0)) * 2
    return cartridge([(0x150, setup), (0x4010, tile), (0x4100, bytes(1024) + bytes([1]) * 1024),
                      (0x4900, bytes(2048))], cgb=True)


def ppu_window_edge_reference(x, y, wx, wy):
    """Window-relative row stripes with no window beyond the visible ranges."""
    left, first = wx - 7, wy
    active = wx <= 166 and wy <= 143 and x >= left and y >= first
    return (0 if active and (y - first) % 4 != 3 else 255,) * 3


def ppu_wy_compare(cgb):
    """Write WY one line before comparison, then after the window has latched."""
    code = bytes([0xF3]) + wait_stat(1) + write(0xFF40, 0)
    code += write(0xFF42, 0) + write(0xFF43, 0) + write(0xFF47, 0xE4)
    code += fill_pairs(0x8000, 8, 0, 0) + fill_pairs(0x8010, 8, 0xFF, 0xFF)
    code += copy(0x4000, 0x9800, 2048)
    if cgb:
        code += write(0xFF4F, 1) + copy(0x4800, 0x9800, 2048) + write(0xFF4F, 0)
        code += write(0xFF68, 0x80)
        code += b"".join(write(0xFF69, v) for v in struct.pack("<4H", 0x7FFF, 0x001F, 0x03E0, 0))
    code += write(0xFF4A, 255) + write(0xFF4B, 7) + write(0xFF40, 0xF1) + wait_stat(1)
    loop = 0x150 + len(code)
    code += write(0xFF4A, 255)
    code += bytes.fromhex("f0 44 fe 1f 20 fa") + wait_stat(0)
    code += write(0xFF4A, 32)
    code += bytes([0xF0, 0x44, 0xFE, 63, 0x20, 0xFA]) + wait_stat(0) + write(0xFF4A, 64)
    code += bytes([0xF0, 0x44, 0xFE, 71, 0x20, 0xFA]) + wait_stat(0) + write(0xFF4A, 255)
    code += wait_stat(1) + bytes([0xC3, loop & 255, loop >> 8])
    return cartridge([(0x150, code), (0x4000, bytes(1024) + bytes([1]) * 1024), (0x4800, bytes(2048))], cgb=cgb)


def ppu_ly_readonly_rom(cgb):
    """Check all ordinary lines and LY read-only behavior, plus the early line-153 reset."""
    def sample():
        return bytes.fromhex("f0 44 b8")

    def scan():
        code = wait_stat(1) + wait_stat(2) + bytes([0x06, 0])
        start = len(code)
        code += sample() + bytes([0xC2, FAIL_AT & 0xFF, FAIL_AT >> 8])
        code += bytes.fromhex("78 2f e0 44") + sample() + bytes.fromhex("c2 10 3f")
        code += sample() + bytes.fromhex("28 fb 04 78 fe 99")
        code += bytes([0x20, (start - len(code) - 2) & 0xFF])
        code += bytes.fromhex("f0 44 a7 20 fb f0 41 e6 03") + check(1)
        return code

    code = bytes([0xF3]) + scan()
    if cgb:
        code += cgb_double_speed() + scan()
    write_failure = bytes.fromhex("47 0e 44 16 02 40 18 fe")
    return cartridge([(0x150, code + PASS), (FAIL_AT, FAIL), (0x3F10, write_failure)], cgb=cgb)


def ppu_dmg_palette_selectors(cgb, objects=True):
    """Distinguish all BG/window shades and both OBJ registers from native CGB CRAM."""
    code = bytes([0xF3]) + wait_stat(1) + write(0xFF40, 0)
    code += write(0xFF42, 0) + write(0xFF43, 0) + write(0xFF4A, 0) + write(0xFF4B, 87)
    code += write(0xFF47, 0xE4) + write(0xFF48, 0x1B) + write(0xFF49, 0x93)
    code += fill_pairs(0x8000, 8, 0x33, 0x0F) + fill_pairs(0x8010, 8, 0xCC, 0xF0)
    code += copy(0x4000, 0x9800, 2048) + copy(0x4800, 0xFE00, 160)
    if cgb:
        code += write(0xFF4F, 1)
        for addr in range(0x9800, 0xA000, 0x100):
            code += fill_pairs(addr, 128, 0, 0)
        code += write(0xFF4F, 0)
        for index, data, entries in (
            (0xFF68, 0xFF69, (0x7FFF, 0x001F, 0x03E0, 0x7C00)),
            (0xFF6A, 0xFF6B, (0x0000, 0x03FF, 0x7FE0, 0x7C1F, 0x0000, 0x7C1F, 0x03FF, 0x7FE0)),
        ):
            code += write(index, 0x80)
            code += b"".join(write(data, value) for value in struct.pack("<" + "H" * len(entries), *entries))
    code += write(0xFF40, 0xF3 if objects else 0xF1)
    loop = 0x150 + len(code)
    code += bytes.fromhex("f0 44 fe 47 20 fa") + wait_stat(0)
    code += write(0xFF47, 0x72) + write(0xFF48, 0x18) + write(0xFF49, 0x90)
    code += wait_stat(1) + write(0xFF47, 0xE4) + write(0xFF48, 0x1B) + write(0xFF49, 0x93)
    code += bytes([0xC3, loop & 255, loop >> 8])
    oam = bytes([32, 24, 0, 0, 32, 104, 0, 0x11, 112, 24, 0, 0, 112, 104, 0, 0x11]) + bytes(144)
    return cartridge([(0x150, code), (0x4000, bytes(1024) + bytes([1]) * 1024), (0x4800, oam)], cgb=cgb)


def ppu_dmg_palette_selectors_reference(x, y, cgb, objects=True):
    """BG index order, reversed window indices and transparent OBJ index zero."""
    gray = ((255, 255, 255), (170, 170, 170), (85, 85, 85), (0, 0, 0))
    bg = ((255, 255, 255), (255, 0, 0), (0, 255, 0), (0, 0, 255)) if cgb else gray
    dmg_obj = ((0, 2, 1, 0), (0, 0, 1, 2))
    cgb_obj = ((bg[0], (255, 255, 0), (0, 255, 255), (255, 0, 255)),
               (bg[0], (255, 0, 255), (255, 255, 0), (0, 255, 255)))
    index = x % 8 // 2
    if objects and (16 <= y < 24 or 96 <= y < 104) and (16 <= x < 24 or 96 <= x < 104) and index:
        slot = int(x >= 80)
        return cgb_obj[slot][index] if cgb else gray[dmg_obj[slot][index]]
    tile_index = index if x < 80 else 3 - index
    if not cgb and y >= 72:
        tile_index = (2, 0, 3, 1)[tile_index]
    return bg[tile_index]


def ppu_obp_scanline(slot):
    """Isolate one OBP register while the other retains its own shade order."""
    active = 0xFF48 + slot
    code = bytes([0xF3]) + wait_stat(1) + write(0xFF40, 0)
    code += write(0xFF42, 0) + write(0xFF43, 0) + write(0xFF47, 0)
    code += fill_pairs(0x8000, 8, 0, 0) + fill_pairs(0x8010, 8, 0x33, 0x0F)
    code += copy(0x4000, 0x9800, 1024) + copy(0x4400, 0xFE00, 160)
    code += write(active, 0xE7) + write(0xFF49 - slot, 0x9C)
    code += write(0xFF40, 0x93)
    loop = 0x150 + len(code)
    code += bytes.fromhex("f0 44 fe 47 20 fa") + wait_stat(3) + bytes(14)
    code += write(active, 0x6C) + wait_stat(1) + write(active, 0xE7)
    code += bytes([0xC3, loop & 255, loop >> 8])
    sprites = bytes(v for y in (64, 72) for x in (8, 136) for v in (y + 16, x + 8, 1, slot * 16)) + bytes(144)
    return cartridge([(0x150, code), (0x4000, bytes(1024)), (0x4400, sprites)])


def ppu_obp_scanline_reference(x, y):
    """Transparent color zero and a write between the left and right pixels of line 71."""
    gray = (255, 170, 85, 0)
    index = x % 8 // 2
    if not (64 <= y < 80 and (8 <= x < 16 or 136 <= x < 144) and index):
        return (255,) * 3
    changed = y > 71 or y == 71 and x >= 136
    return (gray[4 - index if changed else index],) * 3


def ppu_cram_bus():
    """Exercise each byte of both CRAM banks, including read without increment."""
    failures = []

    def expect(value):
        slot = len(failures) + 1
        at = 0x5000 + 10 * slot
        failures.append((at, bytes([0x47, 0x0E, value, 0x16, slot & 255, 0x1E, slot >> 8, 0x40, 0x18, 0xFE])))
        return bytes([0xFE, value, 0xC2, at & 255, at >> 8])

    code = bytes([0xF3]) + wait_stat(1) + write(0xFF40, 0)
    patterns = ((0xFF68, 0xFF69, 0x11), (0xFF6A, 0xFF6B, 0xB6))
    for fast in (False, True):
        if fast:
            code += cgb_double_speed() + load(0xFF4D) + expect(0xFE)
        for index, data, salt in patterns:
            code += write(index, 0xBF)
            for i in range(64):
                code += write(data, (((63 + i) & 63) * 73 + (salt ^ (0xFF if fast else 0))) & 255)
            code += load(index) + expect(0xFF)
        for index, data, salt in patterns:
            for i in range(64):
                code += write(index, 0x80 | i)
                expected = (i * 73 + (salt ^ (0xFF if fast else 0))) & 255
                code += load(data) + expect(expected) + load(data) + expect(expected)
                code += load(index) + expect(0xC0 | i)
    return cartridge([(0x150, code + PASS), (FAIL_AT, FAIL), *failures], cgb=True)


def ppu_cram_ramp():
    """Render BG attributes and OBJ palette selectors against distinct RGB555 ramps."""
    code = bytes([0xF3]) + wait_stat(1) + write(0xFF40, 0)
    code += write(0xFF42, 0) + write(0xFF43, 0) + write(0xFF4F, 0)
    code += fill_pairs(0x8000, 8, 0xFF, 0) + copy(0x4000, 0x9800, 1024)
    code += copy(0x4800, 0xFE00, 160)
    code += write(0xFF4F, 1) + copy(0x4400, 0x9800, 1024) + write(0xFF4F, 0)
    for slot in range(8):
        red, green, blue = (slot * 4, (7 - slot) * 4, slot * 2 + 1)
        for index, data, rgb in ((0xFF68, 0xFF69, (red, green, blue)),
                                 (0xFF6A, 0xFF6B, (blue, red, green))):
            r, g, b = rgb
            word = (r | g << 5 | b << 10) | (slot % 2 << 15)
            code += write(index, 0x80 | (8 * slot + 2))
            code += write(data, word & 255) + write(data, word >> 8)
    code += write(0xFF40, 0x93)
    for line, index, data in ((71, 0xFF68, 0xFF69), (79, 0xFF6A, 0xFF6B)):
        code += write(index, 0x82)
        code += bytes([0xF0, 0x44, 0xFE, line, 0x20, 0xFA]) + wait_stat(3)
        code += write(data, 0x1F)
    code += bytes([0x18, 0xFE])
    attrs = bytes(min(x // 2, 7) for x in range(32)) * 32
    sprites = bytes(v for y in (16, 80) for slot in range(8) for v in (y + 16, 8 + 16 * slot, 0, slot)) + bytes(96)
    return cartridge([(0x150, code), (0x4000, bytes(1024)), (0x4400, attrs), (0x4800, sprites)], cgb=True)


def ppu_cram_ramp_reference(x, y):
    """Sample the palette swatches at 16-pixel intervals, with OBJ overlays."""
    slot = min(x // 16, 7)
    red, green, blue = slot * 4, 28 - slot * 4, slot * 2 + 1
    rgb = (blue, red, green) if (16 <= y < 24 or 80 <= y < 88) and x < 128 and x % 16 < 8 else (red, green, blue)
    return tuple(level * 255 // 31 for level in rgb)


def register_lcd_bus(cgb):
    """Pan Docs Memory Map, Accessing VRAM and OAM, and Palettes."""
    failures = []

    def expect(value):
        ordinal = len(failures) + 1
        at = 0x5000 + ordinal * 8
        failures.append((at, bytes([0x47, 0x0E, value, 0x16, ordinal, 0x40, 0x18, 0xFE])))
        return bytes([0xFE, value, 0xC2, at & 0xFF, at >> 8])

    def vram_bank(bank):
        code = write(0xFF4F, 0xFE | bank)
        return code + load(0xFF4F) + expect(0xFE | bank) if cgb else code

    code = bytearray([0xF3]) + wait_stat(1) + write(0xFF40, 0)
    for phase in range(1 + cgb):
        if phase:
            code += write(0xFF4D, 1) + bytes([0x10, 0]) + load(0xFF4D) + expect(0xFE)
        code += vram_bank(0) + write(0x8000, 0x12) + write(0x9FFF, 0x34)
        code += vram_bank(1)
        if not cgb:
            code += load(0x8000) + expect(0x12) + load(0x9FFF) + expect(0x34)
        code += write(0x8000, 0xAB) + write(0x9FFF, 0xCD)
        for bank in (0, 1):
            code += vram_bank(bank)
            for addr, lo, hi in ((0x8000, 0x12, 0xAB), (0x9FFF, 0x34, 0xCD)):
                code += load(addr) + expect(hi if bank or not cgb else lo)
        code += write(0xFF40, 0x91) + wait_stat(1)
        code += wait_stat(0) + wait_stat(2) + write(0x8000, 0x53)
        code += wait_stat(0) + wait_stat(2) + load(0x8000) + expect(0x53)
        code += wait_stat(0) + wait_stat(3) + load(0x8000) + expect(0xFF)
        code += wait_stat(0) + wait_stat(3) + write(0x8000, 0x54)
        code += wait_stat(0) + bytes(8) + load(0x8000) + expect(0x53) + write(0x8000, 0x51)
        code += wait_stat(1) + load(0x8000) + expect(0x51) + write(0x8000, 0x52)
        code += load(0x8000) + expect(0x52) + write(0xFF40, 0)
        for index, data, seed in ((0xFF68, 0xFF69, 0x23), (0xFF6A, 0xFF6B, 0x65)):
            if not cgb:
                code += load(index) + bytes([0x47])
                code += write(index, 0xBE) + write(data, seed) + load(index) + bytes([0xB8, 0xC2, FAIL_AT & 0xFF, FAIL_AT >> 8])
                code += load(data) + expect(0xFF)
                continue
            code += write(index, 0x40) + load(index) + expect(0x40)
            code += write(data, seed) + load(index) + expect(0x40)
            code += load(data) + expect(seed)
            code += write(index, 0xBF) + load(index) + expect(0xFF)
            code += write(data, seed ^ 0xFF) + load(index) + expect(0xC0)
            code += load(data) + expect(seed) + load(index) + expect(0xC0)
            code += write(0xFF40, 0x91) + wait_stat(1) + wait_stat(0) + wait_stat(3)
            code += write(index, 0xBF) + load(data) + expect(0xFF)
            code += write(data, 0x77) + load(index) + expect(0xC0)
            code += wait_stat(0) + write(index, 0x3F) + load(data) + expect(seed ^ 0xFF)
            code += wait_stat(1) + write(0xFF40, 0)
        if cgb:
            for index, data, seed in ((0xFF68, 0xFF69, 0x23), (0xFF6A, 0xFF6B, 0x65)):
                code += write(index, 0) + load(data) + expect(seed)
    return cartridge([(0x150, code + PASS), (FAIL_AT, FAIL), *failures], cgb=cgb)


def register_irq_readback(cgb, double):
    """Pan Docs Interrupts and the hardware-checked Mooneye ie_push test."""
    failures = []

    def expect(value):
        slot = len(failures) + 1
        at = 0x5000 + slot * 8
        failures.append((at, bytes([0x47, 0x0E, value, 0x16, slot, 0x40, 0x18, 0xFE])))
        return bytes([0xFE, value, 0xC2, at & 0xFF, at >> 8])

    code = bytearray([0xF3]) + wait_stat(1) + write(0xFF40, 0) + write(0xFF07, 0) + write(0xFF02, 0)
    if double:
        code += write(0xFFFF, 0) + write(0xFF0F, 0) + write(0xFF4D, 1)
        code += bytes([0x10, 0]) + load(0xFF4D) + expect(0xFE)
    for upper in (0, 0xE0):
        for bits in (0, 1, 2, 4, 8, 16, 31):
            requests = 0x1F ^ bits
            code += write(0xFFFF, upper | bits) + write(0xFF0F, upper | requests)
            code += load(0xFFFF) + bytes([0xE6, 0x1F]) + expect(bits)
            code += load(0xFF0F) + expect(0xE0 | requests)
    enter = bytes([0xC3, 0, 0x20])
    mistake = bytes([0xC3, FAIL_AT & 0xFF, FAIL_AT >> 8])
    trial = write(0xFF0F, 0) + write(0xFFFF, 4) + bytes([0x31, 0, 0, 0xFB, 0])
    trial += write(0xFF0F, 4) + mistake
    done = bytes([0xF3, 0x31, 0xFE, 0xDF]) + load(0xFFFF) + bytes([0xE6, 0x1F]) + expect(0)
    done += load(0xFF0F) + expect(0xE4) + PASS
    return cartridge([(0, bytes([0xC3, 0, 0x21])), (0x50, mistake), (0x150, code + enter),
                      (0x2000, trial), (0x2100, done), (FAIL_AT, FAIL), *failures], cgb=cgb)



def register_pcm(cgb_header, color_hardware):
    """Pan Docs Audio Details: read-only PCM12 and PCM34 channel nibbles."""
    failures = []

    def expect(value):
        slot = len(failures) + 1
        at = 0x5000 + slot * 8
        failures.append((at, bytes([0x47, 0x0E, value, 0x16, slot, 0x40, 0x18, 0xFE])))
        return bytes([0xFE, value, 0xC2, at & 0xFF, at >> 8])

    def observe(addr, value):
        return bytes([0x01, 0, 4]) + load(addr) + bytes([0xFE, value, 0x28, 5, 0x0B, 0x78, 0xB1, 0x20, 0xF4]) + expect(value)

    code = bytearray([0xF3])
    for phase in range(1 + cgb_header):
        if phase:
            code += write(0xFF4D, 1) + bytes([0x10, 0]) + load(0xFF4D) + expect(0xFE)
        code += write(0xFF26, 0) + write(0xFF26, 0x80)
        empty = 0 if color_hardware else 0xFF
        for addr in (0xFF76, 0xFF77):
            code += load(addr) + expect(empty) + write(addr, 0x69) + load(addr) + expect(empty)
        for duty, env, lo, hi, volume in ((0xFF11, 0xFF12, 0xFF13, 0xFF14, 0x50),
                                         (0xFF16, 0xFF17, 0xFF18, 0xFF19, 0xA0)):
            code += write(duty, 0xC0) + write(env, volume) + write(lo, 0) + write(hi, 0x80)
        code += write(0xFF1A, 0)
        for i in range(16):
            code += write(0xFF30 + i, 0x33)
        code += write(0xFF1A, 0x80) + write(0xFF1C, 0x20)
        code += write(0xFF1D, 0xF0) + write(0xFF1E, 0x87)
        code += write(0xFF21, 0xC0) + write(0xFF22, 0x71) + write(0xFF23, 0x80)
        if not color_hardware:
            code += load(0xFF76) + expect(0xFF) + load(0xFF77) + expect(0xFF)
            continue
        code += observe(0xFF76, 0xA5) + write(0xFF76, 0x96) + load(0xFF76) + expect(0xA5)
        code += observe(0xFF77, 0xC3) + write(0xFF77, 0x69) + load(0xFF77) + expect(0xC3)
        code += write(0xFF12, 0) + observe(0xFF76, 0xA0)
        code += write(0xFF17, 0) + load(0xFF76) + expect(0)
        code += write(0xFF1A, 0) + observe(0xFF77, 0xC0)
        code += write(0xFF21, 0) + load(0xFF77) + expect(0)
    return cartridge([(0x150, code + PASS), *failures], cgb=cgb_header)



def mbc1_lower_execution(layout):
    logo = bytes.fromhex(
        "CE ED 66 66 CC 0D 00 0B 03 73 00 83 00 0C 00 0D 00 08 11 1F 88 89 00 0E "
        "DC CC 6E E6 DD DD D9 99 BB BB 67 63 6E 0E EC CC DD DC 99 9F BB B9 33 3E"
    )
    multi = layout == "multi"
    size, step = (64, 16) if multi else (128, 32)
    rom = bytearray(size * 0x4000)
    rom[:0x8000] = cartridge([(0x150, bytes.fromhex("C3 00 41"))], cgb=True)
    rom[0x147:0x14A] = bytes((1, 5 if multi else 6, 0))
    opcodes = (0xAF, 0x3C, 0x3D, 0x2F)
    results = (0x00, 0xA1, 0x9F, 0x5F)
    main = bytearray.fromhex("F3 31 FE DF")

    def expect(v):
        return bytes((0x0E, v, 0xFE, v, 0xC2, 0, 0x7F))

    def end_of_bank(n):
        return (
            bytes.fromhex("01 52 51 11 54 53 21 00 C0 CD FF 3F")
            + load(0xC000)
            + expect(0x51 + n)
        )

    if layout == "hidden":
        main += write(0x4000, 1)
        main += load(0xFF00) + bytes.fromhex("6F 26 60 3E 01 77 CD 00 02")
    else:
        for select in range(4):
            main += write(0x4000, select)
            if layout != "ordinary":
                main += write(0x6000, 1)
            n = select if layout != "ordinary" else 0
            main += load(0x0000) + expect(opcodes[n])
            main += load(0x3FFF) + expect(0x70 + n)
            main += bytes.fromhex("CD 00 02") + expect(results[n])
            main += load(0xFF80) + expect(0xB0 + n)
            main += end_of_bank(n)
            main += write(0x6000, 0) + load(0x0000) + expect(opcodes[0])
            main += load(0x3FFF) + expect(0x70) + end_of_bank(0)
    main += PASS
    for n in range(4):
        b = n * step * 0x4000
        rom[b:b + 2] = bytes((opcodes[n], 0xC9))
        rom[b + 0x3FFF] = 0x70 + n
        vector = write(0xFF80, 0xB0 + n) + bytes((0xD9,))
        rom[b + 0x50:b + 0x50 + len(vector)] = vector
        code = write(0xFF80, 0) + write(0xFFFF, 4) + write(0xFF0F, 4)
        code += bytes.fromhex("FB 00 F3 3E A0 C3 00 00")
        rom[b + 0x200:b + 0x200 + len(code)] = code
        rom[b + 0x4000] = 0xC9
        rom[b + 0x4100:b + 0x4100 + len(main)] = main
        rom[b + 0x7F00:b + 0x7F04] = bytes.fromhex("47 40 18 FE")
        if n == 1 and multi:
            rom[b + 0x104:b + 0x134] = logo
    rom[0x104:0x134] = logo
    rom[0x14D] = (-sum(rom[0x134:0x14D]) - 25) & 255
    total = (sum(rom) - rom[0x14E] - rom[0x14F]) & 65535
    rom[0x14E:0x150] = total.to_bytes(2, "big")
    return bytes(rom)


def ff50_bootstrap(cgb):
    """Exercise FF50 through an authored bootstrap and an AOT cartridge handoff."""
    reset = bytes.fromhex('c3 c0 00')
    failure = bytes.fromhex('47 40 18 fe')

    def expect(value, checkpoint):
        return bytes([0x16, checkpoint, 0x0E, value, 0xFE, value, 0xC2, 0x00, 0x3F])

    boot = load(0xFF50) + expect(0, 1) + load(0x0040) + expect(0x3C, 2)
    boot += write(0xFF50, 0) + load(0xFF50) + expect(0, 3) + load(0x0040) + expect(0x3C, 4)
    boot += bytes.fromhex('06 7b 3e 01')
    assert len(boot) <= 0x3E
    boot += bytes(0x3E - len(boot)) + bytes.fromhex('e0 50')
    post = bytes.fromhex('78 fe 7b c2 00 00')
    post += load(0xFF50) + expect(0xFF, 5) + load(0x0040) + expect(0xA6, 6)
    for value, checkpoint in ((0, 7), (0xFF, 9)):
        post += write(0xFF50, value) + load(0xFF50) + expect(0xFF, checkpoint)
        post += load(0x0040) + expect(0xA6, checkpoint + 1)
    return cartridge([(0, reset), (0x40, bytes([0xA6])), (0xC0, boot),
                      (0x150, post + PASS), (0x3F00, failure)], cgb=cgb, title=b"RLFF50T ")


def a000_slot(cgb, inserted):
    """Prove no cartridge is attached before checking both ends of the RAM window."""
    enter = bytes.fromhex('c3 90 00')

    def read_expected(addr, value, checkpoint):
        return load(addr) + bytes([0x16, checkpoint, 0x0E, value, 0xFE, value, 0xC2, 0xF0, 0x00])

    program = read_expected(0x4000, 0xA7 if inserted else 0xFF, 1)
    for index, (low, high) in enumerate(((0x52, 0xBD), (0xA4, 0x36))):
        program += write(0xA000, low) + write(0xBFFF, high)
        program += read_expected(0xA000, low if inserted else 0xFF, 2 + 2 * index)
        program += read_expected(0xBFFF, high if inserted else 0xFF, 3 + 2 * index)
    assert len(program + PASS) <= 0x60
    return cartridge([(0, enter), (0x90, program + PASS), (0xF0, bytes.fromhex('47 40 18 fe')),
                      (0x101, enter), (0x4000, bytes([0xA7]))], cgb=cgb, cart_type=8, ram_size=2,
                     title=b"RLA000C " if inserted else b"RLA000N ")


def ff4c_mode_select(boot_value, compatibility):
    """Use real VRAM bank data, not KEY0 readback, as the mode oracle."""
    boot = write(0xFF4C, boot_value) + bytes.fromhex('06 72')
    boot += bytes(0x0E - len(boot)) + bytes.fromhex('3e 01 e0 50')

    def expect(value, checkpoint):
        return bytes([0x16, checkpoint, 0x0E, value, 0xFE, value, 0xC2, 0x00, 0x3F])

    post = bytes([0x78]) + expect(0x72, 0x7F)
    for checkpoint in (1, 3):
        post += write(0xFF4F, 0) + write(0x8000, 0x5B)
        post += write(0xFF4F, 1) + write(0x8000, 0xA6)
        post += write(0xFF4F, 0) + load(0x8000) + expect(0xA6 if compatibility else 0x5B, checkpoint)
        post += write(0xFF4F, 1) + load(0x8000) + expect(0xA6, checkpoint + 1)
        if checkpoint == 1:
            post += write(0xFF4C, 0x00 if compatibility else 0x04)
    return cartridge([(0, bytes.fromhex('c3 ee 00')), (0xEE, boot), (0x150, post + PASS),
                      (0x3F00, bytes.fromhex('47 40 18 fe'))], cgb=True, title=b"RLFF50T ")


def apu_frame_edge_matrix(cgb):
    """Pan Docs DIV-APU: natural edges and high/low DIV resets feed length and sweep."""
    fails = []

    def check_frame(wanted, label):
        slot = 0x6000 + len(fails) * 8
        fails.append((slot, bytes([0x47, 0x0E, wanted, 0x16, label, 0x40, 0x18, 0xFE])))
        return bytes([0xFE, wanted, 0xC2, slot & 255, slot >> 8])

    def wait_div(mask, high):
        return bytes([0xF0, 0x04, 0xE6, mask, 0x28 if high else 0x20, 0xFA])

    def status():
        return bytes.fromhex("f0 26 e6 03")

    def compare_saved(addr, label):
        slot = 0x6000 + len(fails) * 8
        fails.append((slot, bytes([0x40, 0x18, 0xFE])))
        return bytes([0x47, 0xF0, addr, 0x4F, 0x78, 0xB9, 0x1E, label, 0xC2, slot & 255, slot >> 8])

    def start_length(length):
        return write(0xFF16, 64 - length) + write(0xFF17, 0x80) + write(0xFF19, 0xC4)

    def start_sweep(pace):
        return (write(0xFF10, (pace << 4) | 1) + write(0xFF11, 0x80) + write(0xFF12, 0x80)
                + write(0xFF13, 0xE8) + write(0xFF14, 0x83))

    code = bytes.fromhex("f3 31 fe df") + write(0xFF00, 0x30) + write(0xFFFF, 0)
    for double in range(2 if cgb else 1):
        if double:
            code += write(0xFF4D, 1) + bytes.fromhex("10 00 f0 4d e6 81") + check_frame(0x80, 1)
        if cgb and not double:
            code += bytes.fromhex("f0 4d e6 81") + check_frame(0, 1)
        mask = 0x20 if double else 0x10
        for phase in range(3):
            for arm in range(2):
                label = 0x10 + 4 * phase + 2 * arm + double
                code += write(0xFF26, 0) + write(0xFF04, 0) + write(0xFF26, 0x80)
                code += start_sweep(arm + 1) + start_length(arm + 2)
                code += status() + check_frame(3, label) + bytes.fromhex("06 00 16 00")
                trace = 0xA0 + arm * 16
                for edge in range(8):
                    code += wait_div(mask, True)
                    if phase:
                        code += status() + (compare_saved(trace + edge - 1, label) if edge else check_frame(3, label))
                    if phase == 1:
                        code += write(0xFF04, 0) + bytes.fromhex("06 20 05 20 fd")
                        code += bytes([0xF0, 0x04, 0xE6, mask]) + check_frame(0, 0x40 + label)
                    else:
                        code += wait_div(mask, False)
                    if phase:
                        code += status() + compare_saved(trace + edge, 0x80 + 8 * (label - 0x10) + edge)
                    else:
                        code += status() + bytes([0xE0, trace + edge]) + bytes.fromhex("cb 47 28 01 04 cb 4f 28 01 14")
                    if phase == 2:
                        code += write(0xFF04, 0) + status() + compare_saved(trace + edge, label)
                if not phase:
                    code += status() + check_frame(0, label)
                    if arm:
                        for reg, at, delta in ((0x78, 0x99, 4), (0x7A, 0x9A, 2)):
                            code += load(0xFF00 + at) + bytes([0x4F, reg, 0x91]) + check_frame(delta, label)
                    else:
                        code += bytes.fromhex("78 e0 99 e6 fc") + check_frame(0, label)
                        code += bytes.fromhex("7a e0 9a e6 fe") + check_frame(2, label)
    return cartridge([(0x150, code + PASS), *fails], cgb=cgb)


def apu_frame_envelope_edges():
    """Sample the CGB PCM12 channel 2 nibble between authored DIV-APU edges."""
    fails = []

    def expect(wanted, tag):
        slot = 0x6000 + len(fails) * 8
        fails.append((slot, bytes([0x47, 0x0E, wanted, 0x1E, tag, 0x40, 0x18, 0xFE])))
        return bytes([0xFE, wanted, 0xC2, slot & 255, slot >> 8])

    def wait_div(mask, high):
        return bytes([0xF0, 0x04, 0xE6, mask, 0x28 if high else 0x20, 0xFA])

    peak_ch2 = bytes.fromhex("06 20 16 00 f0 76 cb 37 e6 0f ba 38 01 57 05 20 f3 7a")
    dwell = bytes.fromhex("06 20 05 20 fd")
    code = bytes.fromhex("f3 31 fe df") + write(0xFF00, 0x30) + write(0xFFFF, 0)
    for double in range(2):
        if double:
            code += write(0xFF4D, 1) + bytes.fromhex("10 00")
        code += bytes.fromhex("f0 4d e6 81") + expect(0x80 if double else 0, 1)
        mask = 0x20 if double else 0x10
        for method in range(3):
            code += write(0xFF26, 0) + write(0xFF04, 0) + write(0xFF26, 0x80)
            code += write(0xFF16, 0x80) + write(0xFF17, 0x29) + write(0xFF18, 0xF7) + write(0xFF19, 0x87)
            tag = 0x10 + 32 * (3 * double + method)
            code += peak_ch2 + expect(2, tag)
            for edge in range(1, 17):
                code += wait_div(mask, True)
                if method == 1:
                    code += write(0xFF04, 0) + dwell
                else:
                    code += wait_div(mask, False)
                if method == 2:
                    code += write(0xFF04, 0)
                if edge in (7, 8, 15, 16):
                    code += peak_ch2 + expect(2 + edge // 8, tag + edge)
                    code += bytes([0xF0, 0x04, 0xE6, mask]) + expect(0, tag + edge + 1)
    return cartridge([(0x150, code + PASS), *fails], cgb=True)


def apu_frame_transient(double):
    """Check relift's current NR52 offset trace; it is not a hardware oracle.

    Bits 0-7 represent offsets -2..+5 M from a natural DIV falling edge
    or +2..+9 M from a software reset. The first mask in each group is DIV;
    the other two are the CH1 and CH2 latches at sweep/length edge three.
    """
    def hold(mcycles):
        parts = bytearray()
        while mcycles >= 5:
            count = min(255, (mcycles - 1) // 4)
            parts.extend((0x06, count, 0x05, 0x20, 0xFD))
            mcycles -= 4 * count + 1
        return bytes(parts) + bytes(mcycles)

    def arm(edge, reset, offset, port, bit):
        wait_high = bytes([0xF0, 0x04, 0xE6, mask, 0x28, 0xFA])
        wait_low = bytes([0xF0, 0x04, 0xE6, mask, 0x20, 0xFA])
        trial = write(0xFF26, 0) + write(0xFF04, 0) + write(0xFF26, 0x80)
        for addr, val in ((0xFF10, 0x11), (0xFF11, 0x80), (0xFF12, 0x80), (0xFF13, 0xE8), (0xFF14, 0x83),
                          (0xFF16, 62), (0xFF17, 0x80), (0xFF19, 0xC4)):
            trial += write(addr, val)
        trial += bytes([0x21, 0x04, 0xFF, 0x0E, port])
        for _ in range(edge - 1):
            trial += wait_high + (bytes([0x77]) + hold(32) if reset else wait_low)
        if reset:
            trial += wait_high + bytes([0x77]) + hold(offset - 2)
        else:
            trial += bytes([0x77]) + hold(period + offset - 2)
        return trial + bytes([0xF2, 0xE6, bit])

    mask = 0x20 if double else 0x10
    period = 0x1000 if double else 0x800
    code = bytes.fromhex("f3 31 fe df") + write(0xFF00, 0x30) + write(0xFFFF, 0)
    if double:
        code += write(0xFF4D, 1) + bytes.fromhex("10 00")
    code += bytes.fromhex("f0 4d e6 81 fe") + bytes([0x80 if double else 0, 0x28, 0x02, 0x18, 0xFE])
    for reset in (False, True):
        for kind, (edge, port, bit) in enumerate(((3, 4, mask), (3, 0x26, 1), (3, 0x26, 2))):
            addr = 0x80 + 3 * int(reset) + kind
            code += write(0xFF00 + addr, 0)
            for idx in range(8):
                offset = idx + (2 if reset else -2)
                code += arm(edge, reset, offset, port, bit)
                code += bytes([0x28, 0x06, 0xF0, addr, 0xF6, 1 << idx, 0xE0, addr])
    masks = (0x03, 0x3F, 0x03, 0, 0x03, 0) if double else (0x03, 0x0F, 0x03, 0, 0, 0)
    failures = []
    for idx, wanted in enumerate(masks):
        slot = 0x6000 + 8 * idx
        code += load(0xFF80 + idx) + bytes([0xFE, wanted, 0xC2, slot & 255, slot >> 8])
        failures.append((slot, bytes([0x47, 0x0E, wanted, 0x16, idx, 0x40, 0x18, 0xFE])))
    return cartridge([(0x150, code + PASS), *failures], cgb=True)


def apu_wave_active_aperture(cgb, agb):
    """Read and write all CPU wave-RAM addresses at two stable playback positions."""
    fails = []

    def expect(value):
        slot = 0x6000 + 8 * len(fails)
        compare = bytes([0xB9]) if value is None else bytes([0xFE, value])
        message = bytes([0x47]) if value is None else bytes([0x47, 0x0E, value])
        fails.append((slot, message + bytes.fromhex('40 18 fe')))
        return compare + bytes([0xC2, slot & 255, slot >> 8])

    def hold(mcycles):
        out = bytearray()
        while mcycles >= 5:
            count = min(255, (mcycles - 1) // 4)
            out.extend((0x06, count, 0x05, 0x20, 0xFD))
            mcycles -= 4 * count + 1
        return bytes(out) + bytes(mcycles)

    def call(addr):
        return bytes([0xCD, addr & 255, addr >> 8])

    initial = tuple(0x10 + 7 * i for i in range(16))
    base = 0xFF30
    aperture = cgb and not agb
    dac_off = write(0xFF1A, 0)
    init = dac_off + b''.join(write(base + i, value) for i, value in enumerate(initial))
    go = (write(0xFF1A, 0x80) + write(0xFF1C, 0x20) + write(0xFF1D, 0) + write(0xFF1E, 0x80))
    code = bytes.fromhex('f3 31 fe df') + write(0xFFFF, 0) + write(0xFF26, 0x80)
    code += call(0x4000) + bytes.fromhex('16 01 1e 00')
    for i, value in enumerate(initial):
        code += load(base + i) + expect(value)
    subroutines = [(0x4000, init + bytes([0xC9]))]
    for pos in (0, 5):
        start = 0x4100 + pos * 0x100
        verify = start + 0x80
        settle = hold(256 + 2048 * pos)
        subroutines.append((start, call(0x4000) + go + settle + bytes([0xC9])))
        after = bytearray()
        for j, value in enumerate(initial):
            after += load(base + j) + expect(None if aperture and j == pos else value)
        subroutines.append((verify, bytes(after) + bytes([0xC9])))
        code += call(start) + bytes([0x16, 2, 0x1E, pos])
        code += bytes.fromhex('f0 26 e6 04') + expect(4)
        for i in range(16):
            code += bytes([0x16, 3 + pos, 0x1E, i]) + load(base + i) + expect(initial[pos] if aperture else 0xFF)
        for i in range(16):
            payload = 0xA0 + i
            code += call(start) + write(base + i, payload) + dac_off
            code += bytes([0x0E, payload, 0x16, 16 + pos, 0x1E, i]) + call(verify)
    assert 0x150 + len(code) + len(PASS) < 0x4000
    return cartridge([(0x150, code + PASS), *subroutines, *fails], cgb=cgb)


ROMS = {
    "apu-wave-active-dmg.gb": lambda: apu_wave_active_aperture(False, False),
    "apu-wave-active-cgb.gbc": lambda: apu_wave_active_aperture(True, False),
    "apu-wave-active-agb.gbc": lambda: apu_wave_active_aperture(True, True),
    "apu-frame-edges.gb": lambda: apu_frame_edge_matrix(False),
    "apu-frame-edges.gbc": lambda: apu_frame_edge_matrix(True),
    "apu-frame-envelope-edges.gbc": apu_frame_envelope_edges,
    "apu-transient-ss.gbc": lambda: apu_frame_transient(False),
    "apu-transient-ds.gbc": lambda: apu_frame_transient(True),
    "hdma-hblank-behavior-ss.gbc": lambda: hdma_hblank_behavior(False),
    "hdma-hblank-behavior-ds.gbc": lambda: hdma_hblank_behavior(True),
    "ff4c-native.gbc": lambda: ff4c_mode_select(0x80, False),
    "ff4c-bit0.gbc": lambda: ff4c_mode_select(1, False),
    "ff4c-compat.gbc": lambda: ff4c_mode_select(4, True),
    "a000-empty-dmg.gb": lambda: a000_slot(False, False),
    "a000-empty-cgb.gbc": lambda: a000_slot(True, False),
    "a000-sram-dmg.gb": lambda: a000_slot(False, True),
    "a000-sram-cgb.gbc": lambda: a000_slot(True, True),
    "ff50-bootstrap-dmg.gb": lambda: ff50_bootstrap(False),
    "ff50-bootstrap-cgb.gbc": lambda: ff50_bootstrap(True),
    "register-mbc1-lower-large.gbc": lambda: mbc1_lower_execution("large"),
    "register-mbc1-lower-multi.gbc": lambda: mbc1_lower_execution("multi"),
    "register-mbc1-lower-ordinary.gbc": lambda: mbc1_lower_execution("ordinary"),
    "register-mbc1-lower-hidden.gbc": lambda: mbc1_lower_execution("hidden"),
    "register-pcm-mono.gb": lambda: register_pcm(False, False),
    "register-pcm-compat.gb": lambda: register_pcm(False, True),
    "register-pcm-native.gbc": lambda: register_pcm(True, True),
    "register-irq.gb": lambda: register_irq_readback(False, False),
    "register-irq-ss.gbc": lambda: register_irq_readback(True, False),
    "register-irq-ds.gbc": lambda: register_irq_readback(True, True),
    "cgb-header-mode-dmg.gb": lambda: cgb_header_mode_rom(0x00, True),
    "cgb-header-mode-dual.gb": lambda: cgb_header_mode_rom(0x80, True),
    "cgb-header-mode-color.gb": lambda: cgb_header_mode_rom(0xC0, True),
    "cgb-header-mode-dual-on-dmg.gb": lambda: cgb_header_mode_rom(0x80, False),
    "cgb-header-mode-color-on-dmg.gb": lambda: cgb_header_mode_rom(0xC0, False),
    "vram-bank-register.gb": lambda: vram_bank_register_rom(False),
    "vram-bank-register-compat.gb": lambda: vram_bank_register_rom(False, True),
    "vram-bank-register.gbc": lambda: vram_bank_register_rom(True),
    "vram-bank-render.gbc": vram_bank_render_rom,
    "vram-bank-render-upper.gbc": lambda: vram_bank_render_rom(True),
    "ppu-vblank-span.gb": lambda: ppu_vblank_span(False),
    "ppu-lcd-stat-lyc.gb": lambda: ppu_lcd_stat_lyc(False),
    "ppu-lcd-blank-before.gb": lambda: ppu_lcd_blank_lifecycle(False, "before"),
    "ppu-lcd-blank-off.gb": lambda: ppu_lcd_blank_lifecycle(False, "off"),
    "ppu-lcd-blank-first.gb": lambda: ppu_lcd_blank_lifecycle(False, "first"),
    "ppu-lcd-blank-after.gb": lambda: ppu_lcd_blank_lifecycle(False, "after"),
    "ppu-vblank-span.gbc": lambda: ppu_vblank_span(True),
    "ppu-lcd-stat-lyc.gbc": lambda: ppu_lcd_stat_lyc(True),
    "ppu-line-cadence-dmg.gb": lambda: ppu_line_cadence(False),
    "ppu-line-cadence.gbc": lambda: ppu_line_cadence(True),
    "ppu-lcd-blank-before.gbc": lambda: ppu_lcd_blank_lifecycle(True, "before"),
    "ppu-lcd-blank-short.gbc": lambda: ppu_lcd_blank_lifecycle(True, "short"),
    "ppu-lcd-blank-off.gbc": lambda: ppu_lcd_blank_lifecycle(True, "off"),
    "ppu-lcd-blank-first.gbc": lambda: ppu_lcd_blank_lifecycle(True, "first"),
    "ppu-lcd-blank-after.gbc": lambda: ppu_lcd_blank_lifecycle(True, "after"),
    "ppu-fine-scx.gb": lambda: ppu_fine_scx(False),
    **{f"ppu-window-edge-{wx}-{wy}.gb": (lambda wx=wx, wy=wy: ppu_window_edge(wx, wy))
       for wx, wy in WINDOW_EDGE_CASES},
    "ppu-mode2-selection.gb": ppu_mode2_selection,
    "ppu-wy-compare-early.gb": lambda: ppu_wy_compare(False),
    "ppu-fine-scx.gbc": lambda: ppu_fine_scx(True),
    "ppu-wy-compare-early.gbc": lambda: ppu_wy_compare(True),
    "ppu-ly-readonly.gb": lambda: ppu_ly_readonly_rom(False),
    "ppu-ly-readonly.gbc": lambda: ppu_ly_readonly_rom(True),
    "ppu-dmg-palettes.gb": lambda: ppu_dmg_palette_selectors(False),
    "ppu-dmg-palettes-compat.gb": lambda: ppu_dmg_palette_selectors(False, False),
    "ppu-dmg-palettes.gbc": lambda: ppu_dmg_palette_selectors(True),
    "ppu-obp0-scanline.gb": lambda: ppu_obp_scanline(0),
    "ppu-obp1-scanline.gb": lambda: ppu_obp_scanline(1),
    "ppu-cram-bus.gbc": ppu_cram_bus,
    "ppu-cram-ramp.gbc": ppu_cram_ramp,
    "register-lcd-bus.gb": lambda: register_lcd_bus(False),
    "register-lcd-bus.gbc": lambda: register_lcd_bus(True),
    "apu-envelope-paces.gb": apu_envelope_paces,
    "apu-envelope-paces-cgb.gbc": lambda: apu_envelope_paces(True),
    "irq-masked-pending.gb": lambda: irq_pending_masks(False),
    "irq-masked-pending.gbc": lambda: irq_pending_masks(True),
    "irq-nested-higher.gb": lambda: irq_nested_both_priorities(False),
    "irq-nested-higher.gbc": lambda: irq_nested_both_priorities(True),
    "vdma-tricks-ss.gbc": lambda: vdma_tricks(False),
    "vdma-tricks-ds.gbc": lambda: vdma_tricks(True),
    "apu-pulse-lcd.gb": apu_pulse_lcd,
    "apu-pulse-lcd-cgb.gbc": lambda: apu_pulse_lcd(True),
    "apu-pulse-clock.gb": apu_pulse_clock,
    "apu-pulse-clock-cgb.gbc": lambda: apu_pulse_clock(True),
    "oam-dma-double-speed.gbc": oam_dma_double_speed,
    "wram-echo.gb": lambda: wram_echo(False),
    "wram-echo.gbc": lambda: wram_echo(True),
    "hdma-countdown-ss.gbc": lambda: hdma_countdown(False),
    "hdma-countdown-ds.gbc": lambda: hdma_countdown(True),
    "joypad-vector.gb": lambda: joypad_edge_irq(False),
    "joypad-vector.gbc": lambda: joypad_edge_irq(True),
    "joypad-vector.oam": lambda: bytes([0x6D, 0x92] * 80),
    "joypad-usage.gb": lambda: joypad_usage(False),
    "joypad-usage.gbc": lambda: joypad_usage(True),
    "joypad-usage.oam": lambda: bytes([0x61, 0x4B] * 80),
    "key1.gb": lambda: speed_switch_key1(False),
    "key1.gbc": lambda: speed_switch_key1(True),
    "serial-bit-period.gb": lambda: serial_bit_period_rom(False),
    "serial-bit-period.gbc": lambda: serial_bit_period_rom(True),
    "serial-clock.gb": lambda: serial_clock_irq(False),
    "serial-clock.gbc": lambda: serial_clock_irq(True),
    "serial-external-timeout.gb": lambda: serial_external_timeout(False),
    "serial-external-timeout.gbc": lambda: serial_external_timeout(True),
    "dmg-scratch.gb": lambda: cgb_scratch(False, False),
    "cgb-scratch.gb": lambda: cgb_scratch(False),
    "cgb-scratch.gbc": lambda: cgb_scratch(True),
    "ppu-oam-plain-read.gb": lambda: ppu_oam_plain_read(True),
    "ppu-oam-plain-read-compat.gb": lambda: ppu_oam_plain_read(False),
    "ppu-oam-scan-writes.gb": lambda: ppu_oam_scan_writes(True),
    "ppu-oam-scan-writes-compat.gb": lambda: ppu_oam_scan_writes(False),
    "ppu-layers.gb": ppu_layers,
    "ppu-lcdc0-monochrome.gb": ppu_lcdc0_monochrome,
    "apu-dac-edges.gb": apu_dac_edges,
    "apu-stereo.gb": apu_stereo,
    "apu-channel-ports.gb": apu_channel_ports,
    "ppu-divider-lcd-stop.gb": divider_lcd_stop,
    "ppu-divider-stop-wake.gb": lambda: divider_lcd_stop(stop_only=True),
    "ppu-divider-lcd-stop.oam": lambda: bytes([0xA5]) + bytes(159),
    "apu-trigger-ports.gb": apu_trigger_ports,
    "apu-noise-shift-stop.gb": apu_noise_shift_stop,
    "apu-length-trigger.gb": apu_length_trigger,
    "apu-programmed-lengths.gb": apu_programmed_lengths,
    "ppu-vdma-address-ports.gb": vdma_address_ports,
    "ppu-oam-mode-access.gb": ppu_oam_mode_access,
    "ppu-frame-cadence.gb": ppu_frame_cadence,
    "cb-fetch-dma.gb": cb_fetch_during_dma,
    "irq-priority-ladder.gb": irq_priority_ladder,
    "irq-nested.gb": irq_nested,
    "vram-mode-access.gb": vram_mode_access,
    "lcdc-mode3-write.gb": lcdc_mode3_write,
    "sgb-header-enabled.gb": sgb_header_gate,
    "sgb-direct-palettes.gb": sgb_direct_palettes,
    "sgb-header-no-flag.gb": lambda: sgb_header_gate(flag=0),
    "sgb-header-old-licensee.gb": lambda: sgb_header_gate(licensee=1),
    "nr52-power-cycle.gb": nr52_power_cycle,
    "cgb-video-gate.gb": lambda: cgb_video_gate(True),
    "dmg-video-gate.gb": lambda: cgb_video_gate(False),
}


def stat_usage_tiles(x, y):
    return 1 if (x + 2 * y) % 4 < 2 else 0


def stat_interrupt_usage(cgb=False, timing=False):
    """Pan Docs STAT uses: scroll split, window sprite suppression, LYC=0 in VBlank."""
    def jump(address):
        return bytes([0xC3, address & 255, address >> 8])

    def branch(value, address):
        return bytes([0xFE, value, 0xCA, address & 255, address >> 8])

    main = bytes([0xF3, 0x31, 0xFE, 0xDF]) + wait_stat(1) + write(0xFF40, 0)
    main += copy(0x1000, 0x8000, 48) + copy(0x1100, 0x9800, 1024)
    main += fill_pairs(0x9C00, 0x80, 1, 1) + fill_pairs(0x9D00, 0x80, 1, 1)
    main += fill_pairs(0x9E00, 0x80, 1, 1) + fill_pairs(0x9F00, 0x80, 1, 1)
    main += fill_pairs(0xFE00, 80, 0, 0) + copy(0x1500, 0xFE00, 8)
    main += write(0xFF47, 0xE4) + write(0xFF48, 0xE0)
    if cgb:
        for index, data in ((0xFF68, (255, 127, 0, 0, 0, 0, 0, 0)), (0xFF6A, (0, 0, 255, 127))):
            main += write(index, 0x80) + b"".join(write(index + 1, value) for value in data)
    main += write(0xFF4A, 96) + write(0xFF4B, 7) + write(0xFF45, 47)
    main += write(0xFF41, 0x40) + write(0xFF0F, 0) + write(0xFFFF, 3) + write(0xFF40, 0xF3)
    main += bytes([0xFB, 0, 0x76, 0x18, 0xFD])
    vblank = bytes([0xF5]) + write(0xFF43, 0) + write(0xFF42, 0)
    vblank += write(0xFF40, 0xF3) + write(0xFF45, 0) + bytes([0xF1, 0xD9])
    stat = bytes([0xF5]) + load(0xFF45) + branch(47, 0x400) + branch(96, 0x480)
    if timing:
        stat += load(0xFF41) + bytes([0xE6, 3, 0x47]) + load(0xFF44) + bytes([0x4F])
        stat += bytes([0x78, 0xFE, 1, 0xC2, 0x20, 0x3F, 0x79, 0xB7, 0xC2, 0x20, 0x3F]) + PASS
    else:
        stat += write(0xFF45, 47) + bytes([0xF1, 0xD9])
    scroll = wait_stat(0) + write(0xFF43, 8) + write(0xFF42, 8)
    scroll += write(0xFF45, 96) + bytes([0xF1, 0xD9])
    window = write(0xFF40, 0xF1) + bytes([0xF1, 0xD9])
    tiles = bytes(16) + bytes([255] * 16) + bytes([255, 0] * 8)
    background = bytes(stat_usage_tiles(x, y) for y in range(32) for x in range(32))
    objects = bytes([40, 24, 2, 0, 120, 24, 2, 0])
    return cartridge([(0x40, jump(0x300)), (0x48, jump(0x380)), (0x150, main),
                      (0x300, vblank), (0x380, stat), (0x400, scroll), (0x480, window),
                      (0x1000, tiles), (0x1100, background), (0x1500, objects),
                      (FAIL_AT, FAIL), (0x3F20, bytes([0x16, 0x53, 0x40, 0x18, 0xFE]))], cgb=cgb)


def stat_usage_png():
    """Derive the raster from the authored tiles, OAM and programmed line thresholds."""
    def pixel(x, y):
        if y >= 96:
            return 0
        if 16 <= x < 24 and 24 <= y < 32:
            return 255
        offset = 8 if y >= 48 else 0
        return 0 if stat_usage_tiles((x + offset) // 8, (y + offset) // 8) else 255

    return grayscale_png(bytes(pixel(x, y) for y in range(144) for x in range(160)))


def solid_png(level):
    """A 160x144 grayscale oracle for the authored WY boundary case."""
    return grayscale_png(bytes([level]) * (160 * 144))


def grayscale_png(pixels):
    return raster_png(pixels, channels=1)


def raster_png(pixels, *, channels):
    def chunk(kind, contents):
        return struct.pack(">I", len(contents)) + kind + contents + struct.pack(">I", zlib.crc32(kind + contents))

    header = struct.pack(">IIBBBBB", 160, 144, 8, {1: 0, 3: 2}[channels], 0, 0, 0)
    pitch = 160 * channels
    assert len(pixels) == pitch * 144
    rows = b"".join(b"\0" + pixels[i : i + pitch] for i in range(0, len(pixels), pitch))
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b"")


def remapped_rom(*, m161, unknown=False):
    banks = 16 if m161 else 8
    rom = bytearray(b"\xff" * (banks * 0x4000))

    def put(bank, addr, code):
        at = bank * 0x4000 + (addr & 0x3FFF)
        rom[at:at + len(code)] = code

    def jump(addr):
        return bytes([0xC3, addr & 0xFF, addr >> 8])

    def call(addr):
        return bytes([0xCD, addr & 0xFF, addr >> 8])

    put(0, 0x100, jump(0x150))
    put(0, 0x134, bytes.fromhex("54 45 54 52 49 53 20 53 45 54") if m161 else b"RLGBPAIR")
    put(0, 0x143, bytes([0, 0, 0, 0, 0x10 if m161 else 0xC0, 3 if m161 else 2, 0, 0 if m161 else 0xD1, 0]))
    check_pair = lambda a, b: call(0x300) + check(a) + call(0x4300) + check(b)
    initial_write = write(0x2000, 0xFB) if m161 else write(0x0003, 0xA5)
    if unknown:
        initial_write = write(0xFF00, 0x30) + load(0xFF00) + bytes([0xEA, 0x00, 0x20])
    start = bytes([0xF3, 0x31, 0xFE, 0xDF]) + check_pair(0x10, 0x11) + initial_write
    put(0, 0x150, start + jump(FAIL_AT))
    follow = 0x150 + len(start)
    rest = check_pair(0x66, 0x77) + load(0xA000) + check(0xFF)
    rest += write(0x6000, 1) if m161 else write(0x0005, 0)
    put(6, follow, rest + (check_pair(0x66, 0x77) + PASS if m161 else jump(FAIL_AT)))
    if not m161:
        put(2, follow + len(rest), check_pair(0x22, 0x33) + PASS)
    if unknown:
        put(14, follow, PASS)
    for bank, value in [(0, 0x10), (1, 0x11), (2, 0x22), (3, 0x33), (6, 0x66), (7, 0x77)]:
        put(bank, 0x4300 if bank & 1 else 0x300, bytes([0x3E, value, 0xC9]))
    for bank in [0, 2, 6]:
        put(bank, FAIL_AT, FAIL)
    rom[0x14D] = (-sum(rom[0x134:0x14D]) - 0x19) & 0xFF
    rom[0x14E:0x150] = (sum(rom[:0x14E] + rom[0x150:]) & 0xFFFF).to_bytes(2, "big")
    return rom


def mmm01_banked():
    """Menu in the last ROM pair, then a locked game base and writable SRAM banks."""
    rom = bytearray(b"\xff" * 0x40000)

    def put(bank, addr, code):
        at = bank * 0x4000 + (addr & 0x3FFF)
        rom[at:at + len(code)] = code

    def jump(addr):
        return bytes([0xC3, addr & 0xFF, addr >> 8])

    def call(addr):
        return bytes([0xCD, addr & 0xFF, addr >> 8])

    for bank, addr, value in [(14, 0x300, 0xE0), (15, 0x4300, 0xF0),
                               (4, 0x300, 0x40), (5, 0x4300, 0x50), (6, 0x4300, 0x60)]:
        put(bank, addr, bytes([0x3E, value, 0xC9]))
    for bank in [0, 4, 14]:
        put(bank, FAIL_AT, FAIL)
    menu = (
        bytes([0xF3, 0x31, 0xFE, 0xDF])
        + call(0x300) + check(0xE0) + call(0x4300) + check(0xF0)
        + write(0x2000, 4) + write(0x6000, 8) + write(0x4000, 6)
        + write(0x0000, 0x20) + write(0x0000, 0x6A)
    )
    game = (
        call(0x300) + check(0x40) + call(0x4300) + check(0x50)
        + write(0x2000, 2) + call(0x4300) + check(0x60)
        + write(0xA000, 0xA6) + write(0x6000, 1) + write(0x4000, 1)
        + write(0xBFFF, 0x5A) + write(0x4000, 0) + load(0xBFFF) + check(0xFF)
        + load(0xA000) + check(0xA6) + write(0x4000, 1) + load(0xBFFF) + check(0x5A)
        + write(0x0000, 0) + load(0xBFFF) + check(0xFF) + call(0x300) + check(0x40)
        + PASS
    )
    put(0, 0x100, jump(FAIL_AT))
    put(14, 0x100, jump(0x150))
    put(14, 0x150, menu + jump(FAIL_AT))
    put(4, 0x150 + len(menu), game)
    for bank, cart in [(0, 0x00), (14, 0x0D)]:
        put(bank, 0x104, bytes([62] * 23 + [66] + [164] * 23 + [182]))
        put(bank, 0x134, b"RLMULTI\0")
        put(bank, 0x143, bytes([0, 0, 0, 0, cart, 3, 4, 0, 0, 0]))
        offset = bank * 0x4000
        rom[offset + 0x14D] = (-sum(rom[offset + 0x134:offset + 0x14D]) - 0x19) & 0xFF
    return rom


def mmm01_menu_first():
    rom = mmm01_banked()
    return rom[-0x8000:] + rom[:-0x8000]


def mmm01_power_cycle(menu_first=False):
    """Pan Docs MMM01: tail-menu header and battery-backed banked SRAM."""
    rom = bytearray(mmm01_banked())
    tail = len(rom) - 0x8000
    logo = bytes.fromhex("CEED6666CC0D000B03730083000C000D0008111F8889000EDCCC6EE6DDDDD999BBBB67636E0EECCCDDDC999FBBB9333E")
    rom[tail + 0x149] = 3
    for offset, title in [(0, b'SUBGAME'), (tail, b'RELIFT MENU')]:
        rom[offset + 0x104:offset + 0x134] = logo
        rom[offset + 0x134:offset + 0x143] = title.ljust(15, b'\0')
        rom[offset + 0x14D] = (-sum(rom[offset + 0x134:offset + 0x14D]) - 0x19) & 0xFF

    menu = bytes.fromhex('f3 31 fedf')
    for address, value in [(0x2000, 4), (0x6000, 8), (0x4000, 0), (0, 0x20), (0, 0x6A)]:
        menu += write(address, value)
    rom[tail + 0x150:tail + 0x150 + len(menu)] = menu

    def serial(character):
        return write(0xFF01, ord(character)) + write(0xFF02, 0x81) + bytes.fromhex('18fe')

    game_start = 0x150 + len(menu)
    sample = (load(0xA000) + bytes([0x47]) + write(0xA000, 0xA6)
              + write(0x6000, 1) + write(0x4000, 1)
              + load(0xBFFF) + bytes([0x4F]) + write(0xBFFF, 0x5A))
    reopened = serial('R')
    last = bytes([0x79, 0xFE, 0x5A, 0x20, len(reopened)]) + reopened
    game = sample + bytes([0x78, 0xFE, 0xA6, 0x20, len(last)]) + last + serial('N')
    at = 4 * 0x4000 + game_start
    rom[at:at + len(game)] = game
    return rom[tail:] + rom[:tail] if menu_first else rom


def ems_banked():
    """The configure latch remaps the lower ROM while the upper ROM keeps its OR mask."""
    rom = bytearray(b"\xff" * 0x40000)

    def put(bank, addr, code):
        at = bank * 0x4000 + (addr & 0x3FFF)
        rom[at:at + len(code)] = code

    def call(addr):
        return bytes([0xCD, addr & 0xFF, addr >> 8])

    for bank, addr in [(0, 0x300), (1, 0x4300), (8, 0x300), (8, 0x4300), (11, 0x4300)]:
        put(bank, addr, bytes([0x3E, bank | 0x40, 0xC9]))
    for bank in [0, 8]:
        put(bank, FAIL_AT, FAIL)
    menu = (
        bytes([0xF3, 0x31, 0xFE, 0xDF])
        + call(0x300) + check(0x40) + call(0x4300) + check(0x41)
        + write(0x0000, 0x0A) + write(0x4000, 2) + write(0xA000, 0x2C)
        + write(0x2000, 8) + write(0x7000, 0) + call(0x300) + check(0x40)
        + write(0x1000, 0xA5) + write(0x7000, 0)
    )
    game = (
        call(0x300) + check(0x48) + call(0x4300) + check(0x48)
        + write(0x1000, 0x98) + write(0x2000, 3) + write(0x7000, 0)
        + call(0x300) + check(0x48) + call(0x4300) + check(0x4B)
        + load(0xA000) + check(0x2C) + write(0x4000, 1) + load(0xA000) + check(0xFF)
        + PASS
    )
    put(0, 0x100, bytes([0xC3, 0x50, 0x01]))
    put(0, 0x104, bytes([62] * 23 + [66] + [164] * 23 + [182]))
    put(0, 0x134, b"RLCONFIG\0")
    put(0, 0x143, bytes([0, 0, 0, 0, 0x1B, 3, 3, 0xE1, 0, 0]))
    rom[0x14D] = (-sum(rom[0x134:0x14D]) - 0x19) & 0xFF
    put(0, 0x150, menu + bytes([0xC3, FAIL_AT & 0xFF, FAIL_AT >> 8]))
    put(8, 0x150 + len(menu), game)
    return rom


def infrared_port(kind):
    """A driven infrared peer must be visible from lifted ROM in either window."""
    cgb = kind == 0
    call_bank = bytes([0xCD, 0x00, 0x43])
    main = bytes([0xF3, 0x31, 0xFE, 0xDF])
    if cgb:
        main += write(0xFF56, 0x01) + load(0xFF56) + check(0x3F)
        bank = write(0xFF56, 0xC1) + load(0xFF56) + check(0xFD)
    else:
        main += write(0, 0x0A) + write(0xA000, 0x2C) + write(0, 0x0E)
        bank = load(0xA000) + check(0xC1) + write(0xBFFF, 1)
        bank += write(0, 0x0A) + load(0xA000) + check(0x2C)
    rom = bytearray(cartridge([
        (0x150, main + call_bank + PASS),
        (0x4300, bank + b"\xC9"),
        (FAIL_AT, FAIL),
    ], cgb=cgb))
    rom[0x147] = kind
    rom[0x149] = 0 if cgb else 2
    rom[0x14D] = (-sum(rom[0x134:0x14D]) - 0x19) & 0xFF
    return rom


def mapper_data(kind, ram, body, *, banks=2, data=()):
    init = bytes([0xF3, 0x31, 0xFE, 0xDF])
    rom = bytearray(cartridge([(0x150, init + body + PASS), (FAIL_AT, FAIL)]))
    rom.extend(bytes((banks - 2) * 0x4000))
    for at, value in data:
        rom[at] = value
    rom[0x147:0x14A] = bytes([kind, banks.bit_length() - 2, ram])
    rom[0x14D] = (-sum(rom[0x134:0x14D]) - 0x19) & 0xFF
    rom[0x14E:0x150] = (sum(rom[:0x14E] + rom[0x150:]) & 0xFFFF).to_bytes(2, "big")
    return rom


def cartridge_power_cycle(cart_type):
    """Pan Docs battery-backed SRAM survives a new power-on; volatile SRAM does not."""
    nibble = cart_type in (5, 6)
    cells = ((0xA000, 0x2B), (0xA1FF if nibble else 0xBFFF, 0xC6))
    mask = bytes([0xE6, 0x0F]) if nibble else b""
    value_mask = 0x0F if nibble else 0xFF
    init = write(0x0000, 0x0A)
    if not nibble:
        init += write(0x6000, 1) + write(0x4000, 3)
    seed_at = 0x300
    branch = bytes([0xC2, seed_at & 255, seed_at >> 8])
    prior = b"".join(load(addr) + mask + bytes([0xFE, value & value_mask]) + branch
                     for addr, value in cells)

    def serial(value):
        return write(0xFF01, value) + write(0xFF02, 0x81) + bytes([0x18, 0xFE])

    seed = b""
    for addr, value in cells:
        seed += write(addr, value) + load(addr) + mask + check(value & value_mask)
    body = init + prior + serial(ord("R"))
    init_pc = 0x150 + 4
    body += bytes(seed_at - (init_pc + len(body))) + seed + serial(ord("N"))
    return mapper_data(cart_type, 0 if nibble else 3, body)


def no_mapper_bus(cart_type):
    """Pan Docs No MBC: fixed 32 KiB ROM and optional unbanked 8 KiB RAM."""
    markers = ((0x0000, 0x21), (0x3FFF, 0x43), (0x4000, 0x65), (0x7FFF, 0x87))
    ram_cells = ((0xA000, 0x29), (0xBFFF, 0xC6))
    code = b"".join(load(address) + check(value) for address, value in markers)
    if cart_type:
        for address, value in ram_cells:
            code += write(address, value)
    for address, value in ((0x0000, 0x0A), (0x2000, 0x1F), (0x4000, 0x03),
                           (0x6000, 0x01), (0x1FFF, 0x00)):
        code += write(address, value)
        code += b"".join(load(cell) + check(expected) for cell, expected in markers)
        if cart_type:
            code += b"".join(load(cell) + check(expected) for cell, expected in ram_cells)
    if not cart_type:
        for address, value in ram_cells:
            code += write(address, value) + load(0x0000) + load(address) + bytes([0x47])
            code += write(address, value ^ 0xFF) + load(0x0000) + load(address)
            code += bytes([0xB8, 0xC2, FAIL_AT & 0xFF, FAIL_AT >> 8])
    return mapper_data(cart_type, 2 if cart_type else 0, code, data=markers)


def mbc3_rom_register():
    """Pan Docs MBC3: seven ROM-bank bits, with bank zero selecting bank one."""
    code = load(0x6000) + check(1)
    for value in (0, 0x80, 0x60, 0x7F, 0xFF, *(1 << bit for bit in range(7))):
        code += write(0x2000, value)
        bank = (value & 0x7F) or 1
        code += load(0x6000) + check(bank)
        code += write(0x3FFF, value ^ 0x80) + load(0x6000) + check(bank)
    return mapper_data(0x13, 3, code, banks=128, data=((b * 0x4000 + 0x2000, b) for b in range(128)))


def huc1_ir_exact_key():
    """Pan Docs HuC1: only the full-byte $0E selects IR; other values select RAM."""
    code = write(0x4000, 2) + write(0x0000, 0) + write(0xA000, 0x52) + write(0xBFFF, 0x94)
    route = bytes([0xEA, 0xFF, 0x1F]) + load(0xA000) + check(0x52) + load(0xBFFF) + check(0x94)
    loop = write(0x0000, 0x0E) + load(0xA000) + check(0xC0) + write(0xBFFF, 0)
    loop += bytes([0x7A, 0xFE, 0x0E, 0x28, len(route)]) + route + bytes([0x14])
    code += bytes([0x16, 0]) + loop + bytes([0x20, (-len(loop) - 2) & 0xFF])
    return mapper_data(0xFF, 3, code)


def mbc6_flash_select():
    """Pan Docs MBC6: both ROM/flash muxes and the active-low flash-enable line."""
    a = (0x2000, 0x2800, 0x4000)
    b = (0x3000, 0x3800, 0x6000)

    def prologue(window, command):
        bank, _, base = window
        return (write(bank, 2) + write(base + 0x1555, 0xAA)
                + write(bank, 1) + write(base + 0x0AAA, 0x55)
                + write(bank, 2) + write(base + 0x1555, command))

    code = write(a[0], 2) + write(b[0], 2)
    code += load(a[2]) + check(0x35) + load(b[2] + 1) + check(0xA7)
    for flash, mask in ((a, b), (b, a)):
        code += write(flash[1], 8) + write(mask[1], 0) + write(0x0C00, 0xFE)
        code += prologue(flash, 0x90) + write(0x0FFF, 0x81)
        code += load(flash[2]) + check(0xFF) + load(mask[2]) + check(0x35)
        code += prologue(flash, 0x90)
        code += load(flash[2]) + check(0xC2) + load(flash[2] + 1) + check(0x81)
        code += load(mask[2]) + check(0x35) + load(mask[2] + 1) + check(0xA7)
        code += write(0x0C00, 0x80) + load(flash[2]) + bytes([0xFE, 0xC2, 0xCA, FAIL_AT & 0xFF, FAIL_AT >> 8])
        code += write(0x0FFF, 1) + load(flash[2]) + check(0xC2)
        code += write(flash[2], 0xF0) + load(flash[2]) + check(0xFF)
        code += write(flash[1] + 0x7FF, 0) + load(flash[2]) + check(0x35)
    return mapper_data(0x20, 3, code, data=((0x4000, 0x35), (0x4001, 0xA7)))


def mbc6_flash_protect():
    """Pan Docs MBC6: /WP protects sector zero and hidden flash, not sector one."""
    bank, base = 0x2000, 0x4000

    def unlock():
        return (write(bank, 2) + write(base + 0x1555, 0xAA)
                + write(bank, 1) + write(base + 0x0AAA, 0x55))

    def prologue(command):
        return unlock() + write(bank, 2) + write(base + 0x1555, command)

    def wait_status():
        poll = load(base) + bytes([0xE6, 0x80])
        return poll + bytes([0x28, (-len(poll) - 2) & 255]) + write(base, 0xF0)

    def program(page, value, hidden=False):
        code = prologue(0x60) + prologue(0xE0) if hidden else prologue(0xA0)
        code += write(bank, page)
        code += bytes([0x21, 0, 0x40, 0x06, 128, 0x3E, value, 0x22, 0x05, 0x20, 0xFC])
        return code + write(base + 127, value) + wait_status()

    def check_page(page, expected, hidden=False):
        code = prologue(0x77) + prologue(0x77) if hidden else b""
        code += write(bank, page)
        code += load(base) + check(expected) + load(base + 127) + check(expected)
        code += load(base + 128) + check(0xFF)
        return code + write(base, 0xF0) if hidden else code

    code = write(0x2800, 8) + write(0x0C00, 1)
    code += program(0, 0x5A) + check_page(0, 0xFF)
    code += program(0, 0x3C, True) + check_page(0, 0xFF, True)
    for page in range(16, 128, 16):
        value = 0x60 + (page >> 4)
        code += program(page, value) + check_page(page, value)
    code += write(0x1000, 0x81)
    code += program(0, 0x5A) + check_page(0, 0x5A)
    code += program(0, 0x3C, True) + check_page(0, 0x3C, True)
    code += write(0x1000, 0xFE)
    code += prologue(0x80) + unlock() + write(bank, 0) + write(base, 0x30) + wait_status()
    code += check_page(0, 0x5A)
    code += prologue(0x60) + prologue(0x04) + wait_status() + check_page(0, 0x3C, True)
    for page in range(16, 128, 16):
        code += check_page(page, 0x60 + (page >> 4))
        code += prologue(0x80) + unlock() + write(bank, page) + write(base, 0x30) + wait_status()
        code += check_page(page, 0xFF)
    code += write(0x1000, 0xFF)
    code += prologue(0x80) + unlock() + write(bank, 0) + write(base, 0x30) + wait_status()
    code += check_page(0, 0xFF)
    code += prologue(0x60) + prologue(0x04) + wait_status() + check_page(0, 0xFF, True)
    assert 0x150 + 4 + len(code) + len(PASS) < FAIL_AT
    return mapper_data(0x20, 3, code)


def mbc7_eeprom_commands():
    """Pan Docs MBC7 and the 93LC56 datasheet: 16-bit words on the Ax8x serial pins."""
    port = 0xA080
    alias = 0xAF8F

    def send(value, width, address):
        code = b""
        for shift in reversed(range(width)):
            pins = 0x80 | ((value >> shift & 1) << 1)
            code += write(address, pins) + write(address, pins | 0x40)
        return code

    def command(op, word=None, *, address=port, ready=False):
        code = write(address, 0) + send(0x400 | op, 11, address)
        if word is not None:
            code += send(word, 16, address)
        code += write(address, 0)
        if ready:
            poll = load(address) + bytes([0xE6, 1])
            code += write(address, 0x80) + poll + bytes([0x28, (-len(poll) - 2) & 255])
            code += write(address, 0)
        return code

    def read_word(index, expected, address=port):
        code = write(address, 0) + send(0x600 | index, 11, address)
        for shift in reversed(range(16)):
            code += write(address, 0x80) + write(address, 0xC0)
            code += load(address) + bytes([0xE6, 1]) + check((expected >> shift) & 1)
        return code + write(address, 0)

    code = write(0x0000, 0x0A) + write(0x4000, 0x40)
    code += command(0x0C0) + command(0x080, ready=True)
    for index in (0, 1, 0x40, 0x7F):
        code += read_word(index, 0xFFFF)
    code += command(0x101, 0xA651) + command(0x17F, 0x3D82, address=alias, ready=True)
    code += read_word(1, 0xA651, alias) + read_word(0x7F, 0x3D82)
    code += read_word(0, 0xFFFF) + read_word(0x40, 0xFFFF)
    code += command(0) + command(0x17F, 0x8421)
    code += read_word(0x7F, 0x3D82)
    code += command(0x0C0) + command(0x301, ready=True)
    code += read_word(1, 0xFFFF) + read_word(0x7F, 0x3D82)
    code += command(0x040, 0x8CC5, ready=True)
    for index in (0, 1, 0x40, 0x7F):
        code += read_word(index, 0x8CC5)
    code += command(0x080, address=alias, ready=True)
    for index in (0, 1, 0x40, 0x7F):
        code += read_word(index, 0xFFFF)
    assert 0x150 + 4 + len(code) + len(PASS) < FAIL_AT
    return mapper_data(0x22, 0, code)


def mbc1m_distinct_code():
    """Pan Docs MBC1M: upper- and lower-window code in all four game segments."""
    rom = bytearray(0x100000)
    header = cartridge([(0x150, bytes([0xC3, 0, 5]))], cgb=True, cart_type=1)
    rom[0x100:0x153] = header[0x100:0x153]
    rom[0x148] = 5
    logo = mbc1_lower_execution("multi")[0x104:0x134]
    call_fixed = bytes([0xCD, 0, 3])
    call_banked = bytes([0xCD, 0, 0x60])
    code = bytes([0xF3, 0x31, 0xFE, 0xDF])
    for game in range(4):
        base = game << 4
        code += write(0x5FFF, 0xFC | game) + write(0x7FFF, 0xFF)
        code += call_fixed + check(0x30 + game)
        for raw, low in ((0, 1), (0x10, 0), (0x01, 1), (0x11, 1), (0xEF, 15)):
            code += write(0x3FFF, raw) + call_banked + check((base | low) ^ 0xA5)
        code += write(0x7FFF, 0xFE) + call_fixed + check(0x30)
        code += call_banked + check((base | 15) ^ 0xA5)
    for game in range(4):
        start = game * 0x40000
        rom[start + 0x104:start + 0x134] = logo
        rom[start + 0x300:start + 0x303] = bytes([0x3E, 0x30 + game, 0xC9])
        rom[start + 0x500:start + 0x500 + len(code + PASS)] = code + PASS
        rom[start + FAIL_AT:start + FAIL_AT + len(FAIL)] = FAIL
        for low in (0, 1, 15):
            at = start + low * 0x4000 + 0x2000
            rom[at:at + 3] = bytes([0x3E, ((game << 4) | low) ^ 0xA5, 0xC9])
    rom[0x14D] = (-sum(rom[0x134:0x14D]) - 25) & 0xFF
    total = (sum(rom) - rom[0x14E] - rom[0x14F]) & 0xFFFF
    rom[0x14E:0x150] = total.to_bytes(2, "big")
    return bytes(rom)


def mbc2_ram_echoes():
    def nibble(addr, value):
        return load(addr) + bytes([0xE6, 0x0F]) + check(value)

    code = (write(0x2000, 0xFA) + write(0xA000, 0xB4) + write(0xA1FF, 0xCD)
            + write(0x2100, 0xF3) + load(0x4300) + check(3))
    for i in range(16):
        code += nibble(0xA000 + i * 0x200, 4) + nibble(0xA1FF + i * 0x200, 0xD)
    code += write(0xBFFF, 0xE7) + nibble(0xA1FF, 7)
    code += write(0x3E00, 0xFB) + load(0xA000) + check(0xFF) + write(0xA1FF, 1)
    code += write(0x0000, 0x0A) + nibble(0xA1FF, 7) + load(0x4300) + check(3)
    code += write(0x0100, 0xF0) + load(0x4300) + check(1)
    return mapper_data(0x05, 0, code, banks=16, data=[(0x4300, 1), (0xC300, 3)])


def mbc3_ram_timer_gate():
    """Pan Docs MBC3: RAMG gates SRAM and RTC together without destroying their contents."""
    base = 0xA000
    end = 0xBFFF

    def bank(value):
        return write(0x4000, value)

    def rtc_write(address, value):
        return write(address, value) + bytes(4)

    def rtc_read(address, expected):
        return load(address) + bytes(4) + check(expected)

    latch = write(0x6000, 0) + write(0x6000, 1)
    code = write(0, 0x0A) + bank(0) + write(base, 0x65) + write(end, 0x78)
    code += load(base) + check(0x65) + load(end) + check(0x78)
    code += bank(0x0C) + rtc_write(base, 0x40) + bank(0x0B) + rtc_write(end, 0x8B) + latch
    code += rtc_read(base, 0x8B)
    for index, disabled in enumerate((0, 0x09, 0x0B, 0xA0, 0xFF)):
        a = 0x31 + index
        b = 0x71 + index
        day = 0x90 + index
        code += write(0x1FFF, 0xFA) + bank(0) + write(base, a) + write(end, b)
        code += bank(0x0B) + rtc_write(end, day) + latch + rtc_read(base, day)
        code += write(0x1FFF, disabled) + rtc_read(end, 0xFF) + rtc_write(base, day ^ 0xFF)
        code += bank(0) + load(base) + check(0xFF) + load(end) + check(0xFF)
        code += write(base, a ^ 0xFF) + write(end, b ^ 0xFF)
        code += write(0, 0x0A) + load(base) + check(a) + load(end) + check(b)
        code += bank(0x0B) + latch + rtc_read(end, day)
    return mapper_data(0x10, 3, code)


def camera_mapper_gates():
    """Pan Docs Camera: RAMG gates SRAM writes; select bit 4 maps mirrored CAM registers."""
    base = 0xA000
    end = 0xBFFF

    def select(value):
        return write(0x4000 if value < 0x10 else 0x5FFF, value)

    code = b""
    for address in (base, end):
        code += load(address) + bytes([0x47, 0x2F, 0xEA, address & 255, address >> 8])
        code += load(address) + bytes([0xB8, 0xC2, FAIL_AT & 255, FAIL_AT >> 8])
    code += write(0x0000, 0x0A) + write(base, 0x63) + write(end, 0xA5)
    for bank in range(1, 16):
        code += select(bank) + write(base, 0x63 + bank) + write(end, 0xA5 + bank)
    code += write(0x1FFF, 0)
    for bank in reversed(range(16)):
        code += select(bank) + load(base) + check(0x63 + bank) + load(end) + check(0xA5 + bank)
        code += write(base, 0xEE) + write(end, 0x11)
    for alias, value in ((0x10, 2), (0x11, 4), (0x30, 6), (0xD0, 0), (0xFF, 2)):
        code += select(alias) + write(0xA180, 0xF8 | value)
        for mirror in (base, 0xA080, 0xB000, 0xBF80):
            code += load(mirror) + check(value) + load(mirror + 1) + check(0)
    for bank in range(16):
        code += select(bank) + load(base) + check(0x63 + bank) + load(end) + check(0xA5 + bank)
    code += write(0x1FFF, 0x0A) + write(end, 0x5B) + load(end) + check(0x5B)
    return mapper_data(0xFC, 4, code)


def mbc3_window_routes(kind):
    """Pan Docs MBC3: A000–BFFF is a banked SRAM window or one mirrored RTC register."""
    addresses = (0xA000, 0xAB43, 0xBFFF)
    rtc = (0x23, 0x12, 0x16, 0xA9, 0xC1)
    delay = bytes(4)
    latch = write(0x6000, 0) + write(0x6000, 1)
    code = write(0, 0x0A)
    for bank in range(4):
        code += write(0x4000, bank)
        for i, address in enumerate(addresses):
            code += write(address, 0x31 + 3 * bank + i)
    if kind == 0x10:
        code += write(0x4000, 0x0C) + write(addresses[-1], 0x40) + delay
    for register, value in enumerate(rtc, 8):
        code += write(0x5FFF, register) + write(addresses[register % 3], value) + delay
    if kind == 0x10:
        code += latch
    for register, value in enumerate(rtc, 8):
        for bank in range(4):
            code += write(0x4000, bank)
            for i, address in enumerate(addresses):
                code += load(address) + check(0x31 + 3 * bank + i)
            if kind == 0x10:
                code += write(0x5FFF, register)
                for address in addresses:
                    code += load(address) + delay + check(value)
    return mapper_data(kind, 3, code)


def mbc3_rtc_aliases():
    latch = write(0x6000, 0) + write(0x6000, 1)
    addresses = (0xA000, 0xB000, 0xBFFF)
    values = (0x14, 0x25, 0x16, 0xA2, 0x41)
    code = write(0x0000, 0x0A) + write(0x4000, 0x0C) + write(0xBFFF, 0x40)
    for i, value in enumerate(values):
        code += write(0x4000, 8 + i) + write(addresses[i % 3], value)
    code += latch
    for i, value in enumerate(values):
        code += write(0x4000, 8 + i) + b"".join(load(addr) + check(value) for addr in addresses)
    code += write(0x0000, 0) + write(0xA000, 0) + load(0xBFFF) + check(0xFF)
    code += write(0x0000, 0x0A) + latch + load(0xBFFF) + check(0x41)
    return mapper_data(0x10, 3, code)


def mbc5_sram_banks():
    code = write(0x0000, 0xFA)
    for i in range(16):
        code += write(0x4000, i) + write(0xA000, 0x10 + i) + write(0xBFFF, 0xA0 + i)
    code += write(0x0000, 0x05) + load(0xBFFF) + check(0xFF) + write(0xBFFF, 0)
    code += write(0x0000, 0x0A)
    for i in reversed(range(16)):
        code += write(0x4000, i) + load(0xA000) + check(0x10 + i) + load(0xBFFF) + check(0xA0 + i)
    return mapper_data(0x1A, 4, code)


def huc_ram_select(kind):
    code = write(0x0000, 0x0A if kind == 0xFE else 0x00)
    for i in range(4):
        code += write(0x4000, i) + write(0xA000, 0x20 + i) + write(0xBFFF, 0x40 + i)
    code += write(0x2000, 2) + load(0x4300) + check(2)
    code += write(0x6000, 1) + load(0x4300) + check(2) + load(0xBFFF) + check(0x43)
    if kind == 0xFE:
        code += write(0, 0) + write(0xBFFF, 0) + load(0xBFFF) + check(0x43)
        code += write(0, 0x0A)
    for i in reversed(range(4)):
        code += write(0x4000, i) + load(0xA000) + check(0x20 + i) + load(0xBFFF) + check(0x40 + i)
    return mapper_data(kind, 3, code, banks=4, data=[(0x4300, 1), (0x8300, 2)])


def huc3_rtc_mailbox():
    def stage(command):
        return write(0x0000, 0xBB) + write(0xBFFF, command)

    def commit(flag=0):
        return write(0x0000, 0x0D) + write(0xB111, flag)

    def response(command, value):
        return (write(0x0000, 0x0C) + load(0xA000) + bytes([0xE6, 0x7F])
                + check((command << 4) | value))

    code = stage(0xD0) + commit() + stage(0xC7) + commit()
    code += stage(0xB6) + commit() + stage(0xBA) + commit()
    code += stage(0x47) + commit() + stage(0x91) + response(1, 0)
    code += commit(1) + response(1, 0) + commit() + response(1, 6)
    code += write(0, 0x0D) + load(0xBFFF) + bytes([0xE6, 1]) + check(1)
    code += stage(0x10) + response(1, 6) + commit() + response(1, 0xA)
    code += write(0, 0x0A) + write(0xBFFF, 0x84) + load(0xBFFF) + check(0x84)
    return mapper_data(0xFE, 3, code)


def mbc1_disabled_writes():
    """Pan Docs MBC1: low nibble $A enables RAM, every other value write-protects it."""
    endpoints = ((0xA000, 0x37), (0xBFFF, 0xC4))
    code = write(0x1FFF, 0xFA)
    for address, value in endpoints:
        code += write(address, value) + load(address) + check(value)
    for enable in (0, 0xA0, 9, 0xFB, 0xFF):
        code += write(0x1FFF, enable)
        for address, value in endpoints:
            code += load(address) + check(0xFF)
            code += write(address, value ^ 0xFF) + load(address) + check(0xFF)
        code += write(0x0000, 0xBA)
        for address, value in endpoints:
            code += load(address) + check(value)
    return mapper_data(3, 2, code)


def mbc1_mode_high_bits():
    """Pan Docs MBC1: only MODE bit zero can select the second RAM banking mode."""
    code = write(0x0000, 0x0A) + write(0x6000, 1)
    for bank in range(4):
        code += write(0x4000, bank) + write(0xA000, 0x75 + bank)
        code += write(0xBFFF, 0xC9 + bank)
    high_bits = (0, *(1 << bit for bit in range(1, 8)), 0xFE)
    for raw in high_bits:
        for mode in (1, 0):
            code += write(0x6000 if raw == 0 else 0x7FFF, raw | mode)
            for bank in range(4):
                effective = bank if mode else 0
                code += write(0x5FFF, 0xFC | bank)
                code += load(0xA000) + check(0x75 + effective)
                code += load(0xBFFF) + check(0xC9 + effective)
    return mapper_data(3, 3, code)


def mbc1_unmapped_ram(ram):
    code = write(0x0000, 0x0A) + write(0x6000, 1) + write(0x4000, 0)
    code += write(0xA000, 0x4B) + write(0xBFFF, 0x27) + write(0x4000, 3)
    if ram:
        code += load(0xA000) + check(0x4B) + load(0xBFFF) + check(0x27)
        code += write(0xBFFF, 0x96) + write(0x4000, 0) + load(0xBFFF) + check(0x96)
    else:
        code += load(0xA000) + check(0xFF) + load(0xBFFF) + check(0xFF)
    code += write(0x0000, 0) + load(0xA000) + check(0xFF) + load(0xBFFF) + check(0xFF)
    return mapper_data(2 if ram else 1, ram, code)


def mbc6_sram_windows():
    code = write(0x0000, 0x0A) + write(0x0800, 7)
    for i in range(8):
        code += write(0x0400, i) + write(0xA000, 0x40 + i) + write(0xAFFF, 0x60 + i)
    code += load(0xB000) + check(0x47) + load(0xBFFF) + check(0x67) + write(0x0400, 2)
    for i in reversed(range(8)):
        code += write(0x0800, i) + load(0xB000) + check(0x40 + i) + load(0xBFFF) + check(0x60 + i)
        code += load(0xA000) + check(0x42)
    code += write(0x0000, 0) + write(0xA000, 0) + write(0xB000, 0)
    code += load(0xA000) + check(0xFF) + load(0xB000) + check(0xFF)
    code += write(0x0000, 0x0A) + load(0xA000) + check(0x42) + load(0xB000) + check(0x40)
    return mapper_data(0x20, 3, code)


def mbc7_reserved():
    code = write(0x0000, 0x0A) + load(0xA060) + check(0xFF)
    code += write(0x0000, 0) + write(0x4000, 0x40) + load(0xA060) + check(0xFF)
    code += write(0x0000, 0x0A)
    for addr in (0xA060, 0xAB6F, 0xAF60):
        code += load(addr) + check(0)
    for addr in (0xA070, 0xA090, 0xAFFF, 0xB000, 0xBFFF):
        code += write(addr, 0x55) + load(addr) + check(0xFF)
    code += load(0xA060) + check(0) + write(0x4000, 0) + load(0xA060) + check(0xFF)
    return mapper_data(0x22, 0, code)


def huc1_rom_number():
    """Pan Docs and jrra's HuC1 measurements: the ROM selector accepts at least six bits."""
    first, last = 0x4000, 0x7FFF
    markers = [(0x3FFF, 0xF3)]
    code = b""
    for bank in range(1, 64):
        leading, trailing = 0x40 | bank, 0x80 | bank
        bank_offset = (bank - 1) * 0x4000
        markers.extend(((bank_offset + first, leading), (bank_offset + last, trailing)))
        for select in (0x2000, 0x3FFF):
            code += write(select, bank) + load(first) + check(leading)
            code += load(last) + check(trailing) + load(0x3FFF) + check(0xF3)
    assert 0x150 + 4 + len(code) + len(PASS) < FAIL_AT
    return mapper_data(0xFF, 3, code, banks=64, data=markers)


def huc1_write_routes():
    code = write(0, 0) + write(0xA000, 0x27) + write(0xBFFF, 0x64)
    code += write(0x0000, 0x0E) + load(0xA000) + check(0xC1)
    for addr, value in ((0x6000, 0), (0x6000, 1), (0x7FFF, 0xFF), (0x7FFF, 0x0E)):
        code += write(addr, value) + load(0xBFFF) + check(0xC1)
    code += write(0xA000, 0) + write(0xBFFF, 1)
    for mode in (0x01, 0x0B, 0x0F, 0xA5, 0xFF):
        code += write(0, 0x0E) + write(0, mode) + load(0xA000) + check(0x27)
        code += load(0xBFFF) + check(0x64)
    code += write(0, 0x0B) + write(0xBFFF, 0x95) + write(0, 0x01) + load(0xBFFF) + check(0x95)
    return mapper_data(0xFF, 3, code)


def huc3_invalid_routes():
    invalid = (*range(1, 0x0A), 0x0F)
    code = write(0, 0x0A) + write(0x4000, 2) + write(0xA000, 0x31) + write(0xBFFF, 0x53)
    for mode in invalid:
        code += write(0, 0xA0 | mode) + write(0xA000, 0x29) + write(0xBFFF, 0x95)
        code += load(0xA000) + check(0xFF) + load(0xBFFF) + check(0xFF)
        code += write(0, 0) + load(0xA000) + check(0x31) + load(0xBFFF) + check(0x53)
    code += write(0, 0x0C) + write(0xA000, 0xFF) + load(0xBFFF) + bytes([0xE6, 0x7F]) + check(0)
    code += write(0, 0x0E) + load(0xBFFF) + check(0xC1)
    for addr, value in ((0x6000, 0), (0x6000, 1), (0x7FFF, 0xFF), (0x7FFF, 0x0A)):
        code += write(addr, value) + load(0xBFFF) + check(0xC1)
    code += write(0xA000, 0) + write(0xBFFF, 1)
    code += write(0, 0x0A) + load(0xA000) + check(0x31) + load(0xBFFF) + check(0x53)
    return mapper_data(0xFE, 3, code)


def mbc7_single_enable_write(second):
    code = write(0, 0x0A) + write(0x4000, 0x40) + write(0xA000, 0x55) + write(0xA010, 0xAA)
    code += load(0xA030) + check(0x81) + load(0xA050) + check(0x81)
    gate = 0x4000 if second else 0
    code += write(gate, 0x41 if second else 0x09) + load(0xA030) + check(0xFF)
    code += write(0xA000, 0x55) + write(gate, 0x40 if second else 0x0A)
    code += load(0xA030) + check(0x81) + load(0xA050) + check(0x81)
    code += write(0xA000, 0x55) + load(0xA030) + check(0x80) + load(0xA050) + check(0x80)
    return mapper_data(0x22, 0, code)


def mbc7_all_unused_groups():
    code = write(0, 0x0A) + write(0x4000, 0x40) + write(0xA010, 0xAA)
    for group in range(9, 16):
        for addr in (0xA000 + 16 * group, 0xAF0F + 16 * group):
            code += write(addr, 0x55) + load(addr) + check(0xFF)
    code += load(0xA030) + check(0x81) + load(0xA050) + check(0x81)
    return mapper_data(0x22, 0, code)


def mbc2_a8_stripes(*, wrong_last=False):
    """Pan Docs MBC2: A8 routes writes throughout $0000–$3FFF; D4–D7 are ignored."""
    def low_ram(expected):
        return load(0xA1FF) + bytes([0xE6, 0x0F]) + check(expected)

    code = write(0x0000, 0x0A) + write(0xA1FF, 0xD6)
    for stripe in range(32):
        for edge in (0, 0xFF):
            low_address = stripe * 0x200 + edge
            high_address = low_address + 0x100
            bank = (stripe + (1 if edge else 0)) & 0x0F
            effective = bank or 1
            negative = wrong_last and high_address == 0x3FFF
            code += write(high_address, ((stripe | 1) << 4 & 0xF0) | bank)
            code += load(0x4300) + check(effective ^ negative) + low_ram(6)
            code += write(low_address, 0xAB) + load(0xA1FF) + check(0xFF)
            code += write(0xA1FF, 0xF1) + load(0x4300) + check(effective)
            code += write(low_address, 0xFA) + low_ram(6) + load(0x4300) + check(effective)
    for address in (0x4000, 0x40FF, 0x4100, 0x41FF, 0x7EFF, 0x7F00, 0x7FFF):
        code += write(address, 0xF4) + load(0x4300) + check(1) + low_ram(6)
    assert 0x150 + 4 + len(code) + len(PASS) < FAIL_AT
    return mapper_data(5, 0, code, banks=16,
                       data=[(bank * 0x4000 + 0x300, bank) for bank in range(1, 16)])


def mbc2_startup_and_bank_bits():
    code = load(0x4300) + check(1) + load(0xA000) + check(0xFF)
    code += write(0xA000, 0x27) + write(0x2000, 0xFA)
    code += load(0xA000) + bytes([0xE6, 0x0F]) + check(0x0F)
    for addr, bank in ((0x0100, 4), (0x2100, 8), (0x3FFF, 12), (0x0100, 1)):
        code += write(addr, 0xF0 | bank) + load(0x4300) + check(bank)
    code += write(0xA000, 0x27) + load(0xA000) + bytes([0xE6, 0x0F]) + check(7)
    return mapper_data(0x05, 0, code, banks=16,
                       data=[(bank * 0x4000 + 0x300, bank) for bank in (1, 4, 8, 12)])


def mbc5_unmapped_sram(ram):
    code = write(0x0000, 0x0A)
    if ram:
        for bank, value in ((0, 0x45), (1, 0x81), (3, 0x92)):
            code += write(0x4000, bank) + write(0xA000, value) + write(0xBFFF, value ^ 0x55)
        for bank, value in ((4, 0x45), (5, 0x81), (15, 0x92)):
            code += write(0x4000, bank) + load(0xA000) + check(value) + load(0xBFFF) + check(value ^ 0x55)
        code += write(0xBFFF, 0x26) + write(0x4000, 3) + load(0xBFFF) + check(0x26)
    else:
        for bank in (0, 1, 15):
            code += write(0x4000, bank) + write(0xA000, 0x29) + write(0xBFFF, 0x95)
            code += load(0xA000) + check(0xFF) + load(0xBFFF) + check(0xFF)
    return mapper_data(0x1A if ram else 0x19, ram, code)


def mbc5_sparse_rom():
    """Pan Docs MBC5: separate eight-bit low and one-bit high ROM selectors, including bank zero."""
    def read_pair(low, high):
        return load(0x6000) + check(low) + load(0x7FFE) + check(0x51 + high)

    code = write(0x3000, 0) + write(0x2000, 1) + read_pair(1, 0)
    for high in (0x00, 0x01, 0x02, 0x7F, 0xFE, 0xFF):
        for reg in (0x3000, 0x3FFF):
            code += write(0x2000, 0xFF) + write(reg, high) + read_pair(0xFF, high & 1)
            code += write(0x2FFF, 0) + read_pair(0, high & 1)
            code += write(0x2FFF, 0x80) + read_pair(0x80, high & 1)
            code += write(0x2000, 0xFF) + read_pair(0xFF, high & 1)
    code += write(0x3FFF, 0) + write(0x2FFF, 1) + read_pair(1, 0)
    code += load(0x2000) + check(0) + load(0x3FFE) + check(0x51)
    markers = [(bank * 0x4000 + offset, value)
               for bank in (0, 1, 0x80, 0xFF, 0x100, 0x180, 0x1FF)
               for offset, value in ((0x2000, bank & 0xFF), (0x3FFE, 0x51 + (bank >> 8)))]
    return mapper_data(0x19, 0, code, banks=512, data=markers)


def mbc5_wrapped_ram(kind, ram):
    """Pan Docs: disconnected SRAM bank lines wrap; on rumble boards bit 3 is not a bank line."""
    bank_count = {2: 1, 3: 4}[ram]
    code = write(0, 0x0A)
    for selector in range(16):
        code += write(0x4000 if selector % 2 else 0x5FFF, selector)
        code += write(0xA000, 0x20 + selector) + write(0xBFFF, 0x90 + selector)
        code += load(0xA000) + check(0x20 + selector) + load(0xBFFF) + check(0x90 + selector)
        for bank in range(bank_count):
            prior = selector - ((selector - bank) % bank_count)
            if prior >= 0:
                code += write(0x4000, bank)
                code += load(0xA000) + check(0x20 + prior) + load(0xBFFF) + check(0x90 + prior)
    return mapper_data(kind, ram, code)


def mbc6_a_keeps_b():
    code = write(0, 0x0A) + write(0x0800, 6) + write(0xB000, 0x2B) + write(0xBFFF, 0x51)
    code += write(0x0400, 0) + write(0xA000, 0x17) + write(0xAFFF, 0x64)
    code += write(0x0400, 2) + load(0xB000) + check(0x2B) + load(0xBFFF) + check(0x51)
    code += write(0xA000, 0x3A) + write(0xAFFF, 0x72) + write(0x0400, 0)
    code += load(0xA000) + check(0x17) + load(0xAFFF) + check(0x64)
    code += write(0x0400, 2) + load(0xA000) + check(0x3A) + load(0xAFFF) + check(0x72)
    return mapper_data(0x20, 3, code)


def mbc6_b_writes():
    code = write(0, 0x0A) + write(0x0400, 1) + write(0xA000, 0x16) + write(0xAFFF, 0x42)
    for bank, value in ((3, 0x52), (7, 0x79)):
        code += write(0x0800, bank) + write(0xB000, value) + write(0xBFFF, value ^ 0x60)
        code += load(0xA000) + check(0x16) + load(0xAFFF) + check(0x42)
        code += load(0xB000) + check(value) + load(0xBFFF) + check(value ^ 0x60)
    code += write(0x0800, 3) + load(0xB000) + check(0x52) + load(0xBFFF) + check(0x32)
    code += write(0x0400, 3) + load(0xA000) + check(0x52) + load(0xAFFF) + check(0x32)
    return mapper_data(0x20, 3, code)


def mbc3_short_sram_wrap():
    code = write(0, 0x0A) + write(0xA000, 0x31) + write(0xBFFF, 0x46)
    for bank in (1, 2, 3):
        code += write(0x4000, bank) + load(0xA000) + check(0x31) + load(0xBFFF) + check(0x46)
    code += write(0xA000, 0x74) + write(0xBFFF, 0x89) + write(0x4000, 0)
    code += load(0xA000) + check(0x74) + load(0xBFFF) + check(0x89)
    code += write(0, 0) + write(0xA000, 0x99) + load(0xA000) + check(0xFF)
    code += write(0, 0x0A) + load(0xA000) + check(0x74)
    return mapper_data(0x12, 2, code)


def huc_reserved_window(kind):
    rtc = kind == 0xFE
    ram_mode = 0x0A if rtc else 0
    ports = (0x6000, 0x6001, 0x60FF, 0x6100, 0x6200, 0x6400, 0x6800, 0x7000, 0x7FFF)
    code = write(0, ram_mode) + write(0x4000, 1) + write(0xA000, 0x19) + write(0xBFFF, 0x24)
    code += write(0x4000, 2) + write(0xA000, 0x63) + write(0xBFFF, 0x7C) + write(0x2000, 3)
    for i, addr in enumerate(ports):
        value = 1 if rtc else (1 + 29 * i) & 0xFF
        code += write(addr, value) + load(0x4300) + check(0x79)
        code += load(0xA000) + check(0x63) + load(0xBFFF) + check(0x7C)
    if rtc:
        code += write(0, 0x0B) + write(0xA000, 0x62) + write(0, 0x0D) + write(0xA000, 0xFE)
        code += write(0, 0x0C)
        for addr in ports:
            code += write(addr, 1) + load(0xA000) + bytes([0xE6, 0x7F]) + check(0x61)
    code += write(0, 0x0E) + write(0xA000, 1)
    for addr in ports:
        code += write(addr, 1) + load(0xBFFF) + check(0xC1)
    code += write(0, ram_mode) + load(0xA000) + check(0x63) + load(0xBFFF) + check(0x7C)
    code += load(0x4300) + check(0x79)
    code += write(0x4000, 1) + load(0xA000) + check(0x19) + load(0xBFFF) + check(0x24)
    return mapper_data(kind, 3, code, banks=4, data=[(0x4300, 0x15), (0xC300, 0x79)])


def mbc7_enable_eeprom_port():
    def pins(expect):
        return load(0xA080) + bytes([0xE6, 0xC2]) + check(expect)

    code = b""
    for first, second in ((0x0000, 0x4000), (0x1FFF, 0x5FFF)):
        code += write(first, 0x0A) + write(second, 0x40) + write(0xA080, 0x80) + pins(0x80)
        for gate, on in ((first, 0x0A), (second, 0x40)):
            code += write(gate, 0) + load(0xAF8F) + check(0xFF) + write(0xAF8F, 0x02)
            code += write(gate, on) + pins(0x80)
        code += write(0xAF8F, 2) + pins(2)
    return mapper_data(0x22, 0, code)


def main():
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    write_rgb_png(os.path.join(out, "ppu-lcdc0-monochrome.png"), ppu_lcdc0_monochrome_reference)
    write_rgb_png(os.path.join(out, "ppu-obp-scanline.png"), ppu_obp_scanline_reference)
    write_rgb_png(os.path.join(out, "ppu-cram-ramp.png"), ppu_cram_ramp_reference)
    for color, name, objects in ((False, "dmg", True), (True, "cgb", True), (False, "compat", False)):
        write_rgb_png(os.path.join(out, f"ppu-dmg-palettes-{name}.png"),
                      lambda x, y: ppu_dmg_palette_selectors_reference(x, y, color, objects))
    for mode in ("dmg", "cgb"):
        write_rgb_png(os.path.join(out, f"ppu-fine-scx-{mode}.png"),
                      lambda x, y: ppu_fine_scx_reference(x, y, mode == "cgb"))
    for wx, wy in WINDOW_EDGE_CASES:
        write_rgb_png(os.path.join(out, f"ppu-window-edge-{wx}-{wy}.png"),
                      lambda x, y: ppu_window_edge_reference(x, y, wx, wy))
    write_rgb_png(os.path.join(out, "ppu-mode2-selection.png"), ppu_mode2_selection_reference)
    for name, corruption in (("dmg", True), ("color", False)):
        with open(os.path.join(out, f"ppu-oam-plain-read-{name}.sav"), "wb") as f:
            f.write(ppu_oam_plain_read_reference(corruption))
    write_rgb_png(os.path.join(out, "ppu-wy-compare-early.png"),
                  lambda x, y: (255 if y < 32 else 0,) * 3)
    for mode in ("dmg", "cgb"):
        write_rgb_png(os.path.join(out, f"ppu-layers-{mode}.png"),
                      lambda x, y: ppu_layers_reference(x, y, mode == "cgb"))
    ROMS.update({
        "m161_remapped.gb": lambda: remapped_rom(m161=True),
        "m161_unknown_bank.gb": lambda: remapped_rom(m161=True, unknown=True),
        "wisdom_tree_remapped.gb": lambda: remapped_rom(m161=False),
        "ir_rp.gb": lambda: infrared_port(0),
        "ir_huc1.gb": lambda: infrared_port(0xFF),
        "ir_huc3.gb": lambda: infrared_port(0xFE),
        "ems_banked.gb": ems_banked,
        "mmm01_banked.gb": mmm01_banked,
        "mmm01_menu_first.gb": mmm01_menu_first,
        "mbc2_ram_echoes.gb": mbc2_ram_echoes,
        "mbc3_rtc_aliases.gb": mbc3_rtc_aliases,
        "cart-camera-gates.gb": camera_mapper_gates,
        "cart-mbc3-rtc-gate.gb": mbc3_ram_timer_gate,
        "cart-mbc3-window-clock.gb": lambda: mbc3_window_routes(0x10),
        "cart-mbc3-window-no-clock.gb": lambda: mbc3_window_routes(0x13),
        "mbc5_sram_banks.gb": mbc5_sram_banks,
        "huc1_ram_select.gb": lambda: huc_ram_select(0xFF),
        "huc3_ram_select.gb": lambda: huc_ram_select(0xFE),
        "huc3_rtc_mailbox.gb": huc3_rtc_mailbox,
        "mbc1_ram_wrap.gb": lambda: mbc1_unmapped_ram(2),
        "mbc1_ram_absent.gb": lambda: mbc1_unmapped_ram(0),
        "cart-mbc1m-distinct-code.gbc": mbc1m_distinct_code,
        "cart-mbc1-mode-mask.gb": mbc1_mode_high_bits,
        "cart-nomapper-00.gb": lambda: no_mapper_bus(0),
        "cart-nomapper-08.gb": lambda: no_mapper_bus(8),
        "cart-nomapper-09.gb": lambda: no_mapper_bus(9),
        "cart-mbc1-volatile.gb": lambda: cartridge_power_cycle(2),
        "cart-mbc1-battery.gb": lambda: cartridge_power_cycle(3),
        "cart-mbc2-a8-stripes.gb": mbc2_a8_stripes,
        "cart-mmm01-menu-last-save.gb": mmm01_power_cycle,
        "cart-mmm01-menu-first-save.gb": lambda: mmm01_power_cycle(True),
        "cart-mbc2-volatile.gb": lambda: cartridge_power_cycle(5),
        "cart-mbc2-battery.gb": lambda: cartridge_power_cycle(6),
        "cart-mbc3-rom-bank.gb": mbc3_rom_register,
        "cart-huc1-exact-ir-key.gb": huc1_ir_exact_key,
        "cart-huc1-rom-number.gb": huc1_rom_number,
        "cart-mbc1-disabled-writes.gb": mbc1_disabled_writes,
        "mbc6_sram_windows.gb": mbc6_sram_windows,
        "cart-mbc6-flash-select.gb": mbc6_flash_select,
        "cart-mbc6-flash-protect.gb": mbc6_flash_protect,
        "cart-mbc7-eeprom.gb": mbc7_eeprom_commands,
        "mbc7_reserved.gb": mbc7_reserved,
        "huc1_write_routes.gb": huc1_write_routes,
        "huc3_invalid_routes.gb": huc3_invalid_routes,
        "mbc7_first_gate_write.gb": lambda: mbc7_single_enable_write(False),
        "mbc7_second_gate_write.gb": lambda: mbc7_single_enable_write(True),
        "mbc7_all_unused_groups.gb": mbc7_all_unused_groups,
        "mbc3_short_sram_wrap.gb": mbc3_short_sram_wrap,
        "cart-mbc5-sparse-rom.gb": mbc5_sparse_rom,
        "cart-mbc5-wrap-plain-8k.gb": lambda: mbc5_wrapped_ram(0x1A, 2),
        "cart-mbc5-wrap-rumble-8k.gb": lambda: mbc5_wrapped_ram(0x1D, 2),
        "cart-mbc5-wrap-rumble-32k.gb": lambda: mbc5_wrapped_ram(0x1D, 3),
        "huc1_reserved_window.gb": lambda: huc_reserved_window(0xFF),
        "huc3_reserved_window.gb": lambda: huc_reserved_window(0xFE),
        "mbc7_enable_eeprom_port.gb": mbc7_enable_eeprom_port,
        "mbc2_startup_and_bank_bits.gb": mbc2_startup_and_bank_bits,
        "mbc5_ram_wrap.gb": lambda: mbc5_unmapped_sram(3),
        "mbc5_ram_absent.gb": lambda: mbc5_unmapped_sram(0),
        "mbc6_a_keeps_b.gb": mbc6_a_keeps_b,
        "mbc6_b_writes.gb": mbc6_b_writes,
    })
    for name, make in ROMS.items():
        with open(os.path.join(out, name), "wb") as f:
            f.write(make())
    sgb_direct_references(out)
    with open(os.path.join(out, "vram-bank-render.png"), "wb") as f:
        f.write(vram_bank_render_png())
    with open(os.path.join(out, "sgb-upload-atf.gb"), "wb") as f:
        f.write(sgb_upload_atf_rom())
    with open(os.path.join(out, "sgb-upload-atf-controls.gb"), "wb") as f:
        f.write(sgb_upload_atf_rom(True))
    for index in (21, 33):
        with open(os.path.join(out, f"sgb-upload-atf-{index}.png"), "wb") as f:
            f.write(sgb_upload_atf_png(index))
    for case in SGB_TRANSFER_CONTROLS:
        with open(os.path.join(out, f"sgb-transfer-display-{case}.gb"), "wb") as f:
            f.write(sgb_transfer_display_rom(case))
        with open(os.path.join(out, f"sgb-transfer-display-{case}.png"), "wb") as f:
            f.write(sgb_transfer_display_png(case))
    for name, index in (("stored", None), ("pal-set", 44), ("attr-set", 0)):
        with open(os.path.join(out, f"sgb-upload-atf-{name}.png"), "wb") as f:
            f.write(sgb_upload_atf_png(index))
    with open(os.path.join(out, "sgb-upload-palette.gb"), "wb") as f:
        f.write(sgb_upload_palette_rom())
    for name, selected in (("stored", False), ("selected", True)):
        with open(os.path.join(out, f"sgb-upload-palette-{name}.png"), "wb") as f:
            f.write(sgb_upload_palette_png(selected))
    for case in ("detect", "raw", "compressed"):
        with open(os.path.join(out, f"printer-{case}.gb"), "wb") as f:
            f.write(printer_fixture(case))
    with open(os.path.join(out, "printer-paper.bin"), "wb") as f:
        f.write(printer_reference())
    for case in SGB_PACKET_CASES:
        with open(os.path.join(out, f"sgb-packet-{case}.gb"), "wb") as f:
            f.write(sgb_packet_format_rom(case))
    for state in ("pending", "complete"):
        with open(os.path.join(out, f"sgb-packet-{state}.png"), "wb") as f:
            f.write(sgb_packet_format_png(state == "pending"))
    for case in SGB_COLOR_CASES:
        with open(os.path.join(out, f"sgb-color-{case}.gb"), "wb") as f:
            f.write(sgb_color_rom(case))
        with open(os.path.join(out, f"sgb-color-{case}.png"), "wb") as f:
            f.write(sgb_color_png(case))
    for case in SGB_RETAIL_CASES:
        with open(os.path.join(out, f"sgb-retail-{case}.gb"), "wb") as f:
            f.write(sgb_retail_rom(case))
        with open(os.path.join(out, f"sgb-retail-{case}.png"), "wb") as f:
            f.write(sgb_retail_png(case))
    for case in SGB_ATTR_CASES:
        with open(os.path.join(out, f"sgb-attr-{case}.gb"), "wb") as f:
            f.write(sgb_attribute_rom(case))
        with open(os.path.join(out, f"sgb-attr-{case}.png"), "wb") as f:
            f.write(sgb_attribute_png(case))
    for name, make in (("stat-usage.gb", stat_interrupt_usage),
                       ("stat-usage.gbc", lambda: stat_interrupt_usage(cgb=True)),
                       ("stat-usage-timing.gb", lambda: stat_interrupt_usage(timing=True)),
                       ("stat-usage-timing.gbc", lambda: stat_interrupt_usage(cgb=True, timing=True)),
                       ("stat-usage.png", stat_usage_png)):
        with open(os.path.join(out, name), "wb") as f:
            f.write(make())
    for name, level in (("ppu-bg-white.png", 255), ("ppu-window-black.png", 0)):
        with open(os.path.join(out, name), "wb") as f:
            f.write(solid_png(level))


if __name__ == "__main__":
    main()