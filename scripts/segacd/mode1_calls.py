"""Authored Mode 1 probes for Sega Mega-CD BIOS Manual §7-1, pp. 38–43.

Only fixture data and checks are generated here. Each invocation uses an empty
and disposable internal backup RAM image. These cases neither load nor boot a disc.
"""

import struct

from mode1_probe import REPORT_AT, STOP_KINDS, run, words

BRMINIT, BRMSTAT, BRMSERCH, BRMREAD, BRMWRITE, BRMDEL, BRMFORMAT, BRMDIR, BRMVERIFY = range(9)
NAMES = ("BRMINIT", "BRMSTAT", "BRMSERCH", "BRMREAD", "BRMWRITE", "BRMDEL", "BRMFORMAT", "BRMDIR", "BRMVERIFY")
SCRATCH = 0x7000
DISPLAY = 0x7700
FILE = 0x7800
MISSING = 0x7820
PAYLOAD = 0x7900
OUTPUT = 0x7A00
BASELINE = 0x7B00
GUARD = 0x4D27
ACTIVE = 0x1357
PASSED = 0x5AFE
FAILED = 0xBAAD
NOT_RUN = 0x417E
SAMPLE_NAME = b"RELIFT_TEST"
SAMPLE_DATA = bytes((index * 13 + 29) & 0xFF for index in range(64))


class Program:
    def __init__(self):
        self.code = []
        self.branches = []
        self.selected = False

    def emit(self, *items):
        self.code.extend(items)

    def store(self, address, value):
        self.emit(0x31FC, value, address)

    def write(self, address, data):
        for offset in range(0, len(data), 2):
            self.store(address + offset, int.from_bytes(data[offset:offset + 2], "big"))

    def guards(self, address, length, verify=False):
        check = self.memory if verify else self.store
        check(address - 2, GUARD)
        check(address + length, GUARD)

    def branch_on_mismatch(self, opcode=0x6600):
        self.emit(opcode, 0)
        self.branches.append((len(self.code) - 1, FAILED if self.selected else NOT_RUN))

    def memory(self, address, value):
        self.emit(0x0C78, value, address)
        self.branch_on_mismatch()

    def check_bytes(self, address, data):
        for offset in range(0, len(data), 2):
            self.memory(address + offset, int.from_bytes(data[offset:offset + 2], "big"))

    def reg(self, register, value, byte=False):
        self.emit((0x0C00 if byte else 0x0C40) | register, value)
        self.branch_on_mismatch()

    def address(self, register, expected):
        self.emit(0x2408 | register, 0x0C82, expected >> 16, expected)
        self.branch_on_mismatch()

    def status(self, marker):
        self.store(0x8020, marker)
        self.emit(0x0C78, marker, 0x8010, 0x66F8)

    def start(self):
        self.selected = True
        self.status(ACTIVE)

    def call(self, selector, a0=None, a1=None, *, d1=None, carry=None, entry=0x5F16):
        if a0 is not None:
            self.emit(0x41F8, a0)
        if a1 is not None:
            self.emit(0x43F8, a1)
        if d1 is not None:
            self.emit(0x223C, d1 >> 16, d1)
        if 0 <= selector < 128:
            self.emit(0x7000 | selector)
        else:
            self.emit(0x303C, selector)
        if carry is not None:
            self.emit(0x023C if carry else 0x003C, 0xFE if carry else 1)
        self.emit(0x4EB8, entry)
        if carry is not None:
            self.branch_on_mismatch(0x6400 if carry else 0x6500)

    def init(self):
        self.call(BRMINIT, SCRATCH, DISPLAY, carry=True)
        self.reg(0, 2)
        self.reg(1, 1)
        self.address(1, DISPLAY)
        self.guards(SCRATCH, 0x640, verify=True)
        self.guards(DISPLAY, 12, verify=True)

    def file(self, name=FILE, mode=0):
        self.write(name, SAMPLE_NAME + bytes((mode,)) + words(1))

    def write_file(self, file=FILE):
        self.call(BRMWRITE, file, PAYLOAD, d1=0, carry=False)

    def read_file(self, length=64):
        self.guards(OUTPUT, length)
        self.write(OUTPUT, bytes([0xC3]) * length)
        self.call(BRMREAD, FILE, OUTPUT, carry=False)
        self.reg(0, 1)
        self.reg(1, 0 if length == 64 else 255, byte=True)
        self.check_bytes(OUTPUT, SAMPLE_DATA[:length])
        self.guards(OUTPUT, length, verify=True)

    def save_status(self):
        self.call(BRMSTAT, a1=DISPLAY)
        self.reg(1, 0)
        self.emit(0x4A40)
        self.branch_on_mismatch(0x6F00)
        self.emit(0x31C0, BASELINE)

    def empty(self):
        self.call(BRMSTAT, a1=DISPLAY)
        self.reg(1, 0)
        self.emit(0xB078, BASELINE)
        self.branch_on_mismatch()
        self.call(BRMSERCH, FILE, carry=True)

    def finish(self, guarded_backup=True):
        if guarded_backup:
            self.guards(SCRATCH, 0x640, verify=True)
            self.guards(DISPLAY, 12, verify=True)
        targets = {}
        for result in (PASSED, FAILED, NOT_RUN):
            targets[result] = len(self.code)
            self.status(result)
            self.emit(0x60FE)
        for offset, outcome in self.branches:
            self.code[offset] = 2 * (targets[outcome] - offset)
        body = words(*self.code)
        module = bytearray(0x30 + len(body))
        module[:12] = b"MAIN    ABI\0"
        module[12:48] = words(0x100, 0, 0, 0, 0, len(module), 0, 0x20, 0, 0,
                              0x10, 0x0A, 0x0A, 0x0A, 0, 0x4E75, 0x4E71, 0x4E71)
        module[0x30:] = body
        if len(module) > SCRATCH - 0x6000 - 2:
            raise ValueError("authored module overlaps scratch")
        return module


def backup_program(selector):
    p = Program()
    p.guards(SCRATCH, 0x640)
    p.guards(DISPLAY, 12)
    if selector == BRMINIT:
        p.start()
        p.init()
        return p.finish()

    p.init()
    p.call(BRMFORMAT, carry=False)
    p.file()
    p.write(MISSING, b"RELIFT_NONE\0")
    p.write(PAYLOAD, SAMPLE_DATA)
    if selector in (BRMSTAT, BRMDEL, BRMFORMAT):
        p.save_status()
    if selector != BRMWRITE:
        p.write_file()
    p.start()
    if selector == BRMSTAT:
        p.call(BRMSTAT, a1=DISPLAY)
        p.reg(1, 1)
        p.address(1, DISPLAY)
        p.emit(0x5240, 0xB078, BASELINE)
        p.branch_on_mismatch()
    elif selector == BRMSERCH:
        p.call(BRMSERCH, FILE, carry=False)
        p.reg(0, 1)
        p.reg(1, 0, byte=True)
        p.emit(0x2408, 0x0282, 0x00FF, 0, 0x0C82, 0x00FE, 0)
        p.branch_on_mismatch()
        p.call(BRMSERCH, MISSING, carry=True)
    elif selector == BRMREAD:
        p.read_file()
        p.call(BRMREAD, MISSING, OUTPUT, carry=True)
        p.check_bytes(OUTPUT, SAMPLE_DATA)
        p.guards(OUTPUT, 64, verify=True)
        p.file(mode=255)
        p.write_file()
        p.file()
        p.read_file(32)
    elif selector == BRMWRITE:
        p.write_file()
        p.read_file()
        p.file(mode=255)
        p.write_file()
        p.file()
        p.read_file(32)
    elif selector == BRMDEL:
        p.call(BRMDEL, FILE, carry=False)
        p.empty()
        p.call(BRMDEL, FILE, carry=True)
    elif selector == BRMFORMAT:
        p.call(BRMFORMAT, carry=False)
        p.empty()
    elif selector == BRMDIR:
        p.guards(OUTPUT, 16)
        p.write(OUTPUT, bytes([0xC3]) * 16)
        p.call(BRMDIR, FILE, OUTPUT, d1=1, carry=False)
        p.check_bytes(OUTPUT, SAMPLE_NAME + b"\0")
        p.memory(OUTPUT + 14, 1)
        p.guards(OUTPUT, 16, verify=True)
        p.write(OUTPUT, bytes([0xC3]) * 16)
        p.call(BRMDIR, FILE, OUTPUT, d1=0x10001, carry=False)
        p.check_bytes(OUTPUT, bytes([0xC3]) * 16)
        p.guards(OUTPUT, 16, verify=True)
    elif selector == BRMVERIFY:
        p.call(BRMVERIFY, FILE, PAYLOAD, carry=False)
        p.store(PAYLOAD + 62, 0x9E4C)
        p.call(BRMVERIFY, FILE, PAYLOAD, carry=True)
        p.reg(0, 0xFFFF)
        p.call(BRMVERIFY, MISSING, PAYLOAD, carry=True)
        p.reg(0, 0)
    return p.finish()


def report_call(data, returncode, stop, _released, termination):
    (status,) = struct.unpack_from(">H", data, REPORT_AT) if len(data) >= REPORT_AT + 2 else (0,)
    if status == FAILED:
        return "fail", ()
    if status == PASSED and returncode == 0:
        return "pass", ()
    if status not in (ACTIVE, PASSED):
        return "not run", ()
    allowed = {kind.decode("ascii") for kind in STOP_KINDS} | {"other"}
    if stop and (kind := stop[0].removeprefix("stop\t")) in allowed:
        return f"stop: {kind}", ()
    if returncode:
        return "stop: run failed", ()
    if termination and termination[0] == "frame limit":
        return "stop: frame limit", ()
    return "stop: incomplete", ()


def run_group(cases, images, relift, timeout):
    verdicts = set()
    for image in images:
        for name, module in cases:
            result, _ = run(image, relift, timeout, module=module, report_result=report_call)
            verdicts.add(result)
            print(f"{name}\t{result}", flush=True)
    return 1 if "fail" in verdicts else 2 if verdicts - {"pass"} else 0


def backup_ram(images, relift, timeout):
    return run_group([(name, backup_program(selector)) for selector, name in enumerate(NAMES)], images, relift, timeout)
