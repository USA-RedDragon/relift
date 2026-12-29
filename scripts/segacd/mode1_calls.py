"""Authored Mode 1 probes for Sega Mega-CD BIOS Manual §7-1, pp. 38–43.

Only fixture data and checks are generated here. Each invocation uses an empty
and disposable internal backup RAM image. The backup RAM cases neither load nor boot a disc.
"""

from pathlib import Path
import struct
import subprocess
import tempfile

from mode1_probe import (REPORT_AT, STOP_KINDS, build_probe, isolated_options, read_probe, run_probe, stage_inputs,
                         words)

BRMINIT, BRMSTAT, BRMSERCH, BRMREAD, BRMWRITE, BRMDEL, BRMFORMAT, BRMDIR, BRMVERIFY = range(9)
NAMES = ("BRMINIT", "BRMSTAT", "BRMSERCH", "BRMREAD", "BRMWRITE", "BRMDEL", "BRMFORMAT", "BRMDIR", "BRMVERIFY")
SCRATCH = 0x10000
DISPLAY = 0x10700
FILE = 0x10800
MISSING = 0x10820
PAYLOAD = 0x10900
OUTPUT = 0x10A00
BASELINE = 0x10B00
GUARD = 0x4D27
ACTIVE = 0x1357
PASSED = 0x5AFE
FAILED = 0xBAAD
TIMED_OUT = 0x710E
NOT_RUN = 0x417E
ENTERED = 0x417F
SETUP = 0x5A00
SETUP_MISMATCH = 0x5B00
SELECT_TAG = 0x6200
PAD_MASKS = (0, 1, 2, 4, 5, 6, 8, 9, 10)
PAD_AXES = ("up", "down", "left", "right")
SAMPLE_NAME = b"RELIFT_TEST"
SAMPLE_DATA = bytes((index * 13 + 29) & 0xFF for index in range(64))


class Program:
    def __init__(self):
        self.code = []
        self.branches = []
        self.selected = False
        self.setup = None

    def emit(self, *items):
        self.code.extend(items)

    def store(self, address, value):
        self.emit(0x33FC, value, address >> 16, address)

    def write(self, address, data):
        for offset in range(0, len(data), 2):
            self.store(address + offset, int.from_bytes(data[offset:offset + 2], "big"))

    def guards(self, address, length, verify=False):
        check = self.memory if verify else self.store
        check(address - 2, GUARD)
        check(address + length, GUARD)

    def branch_on_mismatch(self, opcode=0x6600):
        self.emit(opcode, 0)
        result = FAILED if self.selected else NOT_RUN if self.setup is None else (SETUP_MISMATCH | self.setup)
        self.branches.append((len(self.code) - 1, result))

    def memory(self, address, value):
        self.emit(0x0C79, value, address >> 16, address)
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
        self.emit(0x31FC, marker, 0x8020, 0x0C78, marker, 0x8010, 0x66F8)

    def start(self):
        self.selected = True
        self.status(ACTIVE)

    def call(self, selector, a0=None, a1=None, *, d1=None, carry=None, entry=0x5F16, setup_tag=None,
             entry_carry=None):
        if not self.selected:
            self.setup = selector if setup_tag is None else setup_tag
            self.status(SETUP | self.setup)
        if a0 is not None:
            self.emit(0x41F9, a0 >> 16, a0)
        if a1 is not None:
            self.emit(0x43F9, a1 >> 16, a1)
        if d1 is not None:
            self.emit(0x223C, d1 >> 16, d1)
        if 0 <= selector < 128:
            self.emit(0x7000 | selector)
        else:
            self.emit(0x303C, selector)
        preset = not carry if carry is not None else entry_carry
        if preset is not None:
            self.emit(0x003C if preset else 0x023C, 1 if preset else 0xFE)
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
        self.emit(0x33C0, BASELINE >> 16, BASELINE)

    def allocated(self):
        self.call(BRMSTAT, a1=DISPLAY)
        self.reg(1, 1)
        self.address(1, DISPLAY)
        self.emit(0x5240, 0xB079, BASELINE >> 16, BASELINE)
        self.branch_on_mismatch()

    def empty(self):
        self.call(BRMSTAT, a1=DISPLAY)
        self.reg(1, 0)
        self.emit(0xB079, BASELINE >> 16, BASELINE)
        self.branch_on_mismatch()
        self.call(BRMSERCH, FILE, carry=True)

    def finish(self, guarded_backup=True):
        if guarded_backup:
            self.guards(SCRATCH, 0x640, verify=True)
            self.guards(DISPLAY, 12, verify=True)
        targets = {}
        for result in dict.fromkeys((PASSED, *(result for _, result in self.branches))):
            targets[result] = len(self.code)
            self.status(result)
            self.emit(0x60FE)
        for offset, outcome in self.branches:
            self.code[offset] = 2 * (targets[outcome] - offset)
        body = words(*self.code)
        return sub_module(body)


def sub_module(body):
    module = bytearray(0x30)
    module[:12] = b"MAIN    ABI\0"
    module[12:48] = words(0x100, 0, 0, 0, 0, 0x30 + len(body), 0, 0x20, 0, 0,
                          0x10, 0x0A, 0x0A, 0x0A, 0, 0x4E75, 0x4E71, 0x4E71)
    return module + body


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
    if selector in (BRMDEL, BRMFORMAT):
        p.allocated()
        p.call(BRMSERCH, FILE, d1=0xFF, carry=False)
        p.reg(0, 1)
        p.reg(1, 0, byte=True)
    p.start()
    if selector == BRMSTAT:
        p.allocated()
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


def mux_module(cases):
    p = Program()
    p.emit(0x3038, 0x8012, 0x0040, SELECT_TAG, 0x31C0, 0x8022)
    p.status(ENTERED)
    branch_fields = []
    for mask in PAD_MASKS[:len(cases)]:
        p.emit(0x0C40, SELECT_TAG | mask, 0x6700, 0)
        branch_fields.append((len(p.code) - 1) * 2)
    p.emit(0x60FE)
    body = bytearray(words(*p.code))
    for at, (_, module) in zip(branch_fields, cases, strict=True):
        struct.pack_into(">h", body, at, len(body) - at)
        body.extend(module[0x30:])
    if 0x6030 + len(body) >= SCRATCH - 2:
        raise ValueError("authored module overlaps its scratch area")
    return sub_module(body)


def stop_kind(stop):
    allowed = {kind.decode("ascii") for kind in STOP_KINDS} | {"other"}
    if stop and (kind := stop[0].removeprefix("stop\t")) in allowed:
        return kind
    return None


def report_call(data, returncode, stop, released, termination, bad_report, mask, waits=None):
    if bad_report or len(data) < REPORT_AT + 4:
        return "not run: report missing"
    status, selection = struct.unpack_from(">HH", data, REPORT_AT)
    kind = stop_kind(stop)
    if status == 0:
        run_end, sub_end = termination or ("unavailable", "unavailable")
        reason = f"; stop {kind}" if kind else ""
        table = next((label for line in stop if (label := line.removeprefix("table_stop\t")) != line), None)
        if table:
            reason += f"; table {table}"
        release = {0: "not released", 1: "released"}.get(released, "unavailable")
        waiting = ""
        if run_end == "frame limit" and waits:
            main_wait, sub_wait = waits[:2]
            sub_wait = sub_wait if sub_end == "still running" else "unclassified"
            waiting = f"; Main wait {main_wait}; Sub wait {sub_wait}"
        return f"not run: module never entered{reason}; run end {run_end}; Sub end {sub_end}; Sub release {release}{waiting}"
    if selection != SELECT_TAG | mask:
        return "not run: case selection mismatch"
    if status == TIMED_OUT:
        return "not run: timeout waiting for data"
    if status == FAILED:
        return "fail"
    if status == PASSED and returncode == 0:
        return "pass"
    selector = status & 0xFF
    setup = status & 0xFF00
    cd_setup = {0x0A: "DRVOPEN", 0x10: "DRVINIT", 0x11: "MSCPLAY", 0x14: "MSCPLAYT",
                0x16: "MSCSEEKT", 0xC5: "MSCSCANFF", 0xC8: "ROMPAUSEON",
                0x17: "ROMREAD", 0x80: "CDBCHK", 0x81: "CDBSTAT",
                0x87: "CDCSTART", 0x89: "CDCSTOP", 0x8A: "CDCSTAT", 0x8B: "CDCREAD",
                0x8C: "CDCTRN", 0x8D: "CDCACK",
                0x8E: "SCDINIT", 0x8F: "SCDSTART", 0x93: "SCDPQ", 0xC3: "MSCPAUSEON",
                0xD0: "CBTINIT", 0xD1: "CBTINT", 0xD2: "CBTOPENDISC", 0xD3: "CBTOPENSTAT"}
    name = NAMES[selector] if selector < len(NAMES) else cd_setup.get(selector)
    if setup == SETUP_MISMATCH and name:
        return f"not run: setup mismatch in {name}"
    if setup == SETUP and name:
        return f"not run: setup stopped at {kind or 'incomplete'} in {name}"
    if status == ENTERED:
        return f"not run: setup stopped at {kind or 'incomplete'}"
    if status not in (ACTIVE, PASSED):
        return "not run: report missing"
    if kind:
        return f"stop: {kind}"
    if returncode:
        return "stop: run failed"
    if termination and termination[0] == "frame limit":
        return "stop: frame limit"
    return "stop: incomplete"


def run_selected(exe, root, mask, timeout, observe=None, *, trace=True, frames=300):
    root.mkdir()
    opts, reports = isolated_options(root, root, timeout)
    opts["env"]["RELIFT_INPUT_SCRIPT"] = ",".join(
        f"0+300:p1.{axis}={(mask >> bit) & 1}" for bit, axis in enumerate(PAD_AXES)
    )
    if not trace:
        opts["env"].pop("RELIFT_SEGACD_PRG_TRACE", None)
    code = run_probe(exe, opts, frames)
    data, stop, released, termination, waits, bad_report = read_probe(exe, reports, root)
    verdict = report_call(data, code, stop, released, termination, bad_report, mask, waits)
    return observe(reports, mask, verdict) if observe else verdict


def image_results(cases, image, relift, timeout, module, prepare=None, observe=None, frames=300):
    if image is None or not image.is_file():
        yield from ["not run: no firmware"] * len(cases)
        return
    if not relift:
        yield from ["not run: CLI unavailable"] * len(cases)
        return
    try:
        with tempfile.TemporaryDirectory(prefix="segacd-mode1-group-") as directory:
            root = Path(directory)
            project = stage_inputs(root, image, module, multiplex=True)
            if prepare:
                prepare(project)
            opts, _ = isolated_options(root, project, timeout)
            try:
                exe = build_probe(relift, root, opts)
            except subprocess.TimeoutExpired:
                yield from ["not run: timeout during build"] * len(cases)
                return
            if exe is None:
                yield from ["not run: build failed"] * len(cases)
                return
            for index, mask in enumerate(PAD_MASKS[:len(cases)]):
                try:
                    yield run_selected(exe, root / f"case-{index}", mask, timeout, observe, frames=frames)
                except subprocess.TimeoutExpired:
                    yield "not run: timeout during run"
                except OSError:
                    yield "not run: I/O error"
    except OSError:
        yield from ["not run: I/O error"] * len(cases)


def run_group(cases, images, relift, timeout, prepare=None, observe=None, *, frames=300):
    verdicts = set()
    module = mux_module(cases)
    for image in images:
        results = image_results(cases, image, relift, timeout, module, prepare, observe, frames)
        for (name, _), result in zip(cases, results, strict=True):
            verdicts.add(result)
            print(f"{name}\t{result}", flush=True)
    if verdicts & {"fail", "fail; A0 unchanged then advanced", "fail; A0 advanced then unchanged"}:
        return 1
    return 2 if verdicts - {"pass", "pass; A0 unchanged", "pass; A0 advanced"} else 0


def backup_ram(images, relift, timeout):
    return run_group([(name, backup_program(selector)) for selector, name in enumerate(NAMES)], images, relift, timeout)
