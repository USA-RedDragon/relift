from contextlib import redirect_stderr
import hashlib
from io import StringIO
import json
from pathlib import Path
import re
import sys


ROM_SIZE = 128 * 1024
BUS_SIZE = 1 << 24
TRANSFERS = ("call", "jump", "fallthrough", "entry", "resume", "none")
FLOW_KINDS = ("call", "jump", "entry", "resume", "fallthrough", "return")
ADDRESS = re.compile(r"0x([0-9a-fA-F]{1,16})(?:[ \t].*)?")
UNIT_TABLE = re.compile(r"^static const rl_fn_entry fns\[\] = \{\n(.*?)^\};$", re.M | re.S)
UNIT_ROW = re.compile(
    r"\s*\{ UINT64_C\(0x([0-9a-f]+)\), ([0-9]+)u, "
    r"RL_FN_[A-Z_]+(?: \| RL_FN_[A-Z_]+)*, segacd_main_([0-9a-f]+) \},"
)


def require(condition):
    if not condition:
        raise ValueError


def stop_report(path):
    lines = path.read_text(encoding="utf-8").splitlines()
    require(lines and lines[0] == "relift stop report 1" and lines[-1] == "end of report")
    fields = {}
    for line in lines:
        key, sep, value = line.partition(": ")
        if sep and key in {"kind", "guest layer", "cpu id", "transfer", "site", "target", "at"}:
            require(key not in fields)
            fields[key] = value
    require(fields.get("kind") == "missed code" and fields.get("guest layer") == "segacd"
            and fields.get("cpu id") == "0")
    transfer = fields.get("transfer")
    require(transfer in TRANSFERS)
    field = "at" if transfer == "none" else "target"
    require(("at" in fields) != ("target" in fields))
    target = ADDRESS.fullmatch(fields.get(field, ""))
    require(target is not None)
    site = fields.get("site", "unknown")
    match = ADDRESS.fullmatch(site)
    require(site == "unknown" or match is not None)
    return int(target[1], 16), transfer, int(match[1], 16) if match is not None else None


def emitted_instructions(path):
    text = path.read_text(encoding="utf-8")
    require("\nconst rl_unit rl_unit_segacd_main = {\n" in text)
    tables = UNIT_TABLE.findall(text)
    require(len(tables) == 1)
    result = {}
    for line in tables[0].splitlines():
        match = UNIT_ROW.fullmatch(line)
        require(match is not None)
        address, length = int(match[1], 16), int(match[2])
        require(address == int(match[3], 16) and address not in result)
        if address < ROM_SIZE:
            require(address % 2 == 0 and length in (2, 4, 6, 8, 10) and address + length <= ROM_SIZE)
            result[address] = length
    require(result)
    return result


def aligned_matches(rom, value, width):
    needle = value.to_bytes(width, "big")
    return sum(rom.startswith(needle, pos) for pos in range(0, len(rom) - width + 1, 2))


def emitted_absolute_flow(rom, emitted, target, site):
    opcodes = {0x4EB8: ("call", 4), 0x4EB9: ("call", 6),
               0x4EF8: ("jump", 4), 0x4EF9: ("jump", 6)}
    references = set()
    for address, length in emitted.items():
        kind, expected_length = opcodes.get(int.from_bytes(rom[address:address + 2], "big"), (None, 0))
        if length == expected_length:
            dest = int.from_bytes(rom[address + 2:address + length], "big", signed=length == 4)
            if dest % BUS_SIZE == target:
                references.add((address, kind))
    site_calls = int((site, "call") in references)
    site_jumps = int((site, "jump") in references)
    return {
        "emitted_absolute_calls": sum(kind == "call" for _, kind in references),
        "emitted_absolute_jumps": sum(kind == "jump" for _, kind in references),
        "emitted_absolute_site_to_target": site_calls + site_jumps,
        "emitted_site_calls": site_calls,
        "emitted_site_jumps": site_jumps,
    }


CONTROL_EA = {
    (2, None): ("an", 2), (5, None): ("an_displacement", 4),
    (6, None): ("an_indexed", 4), (7, 0): ("abs_short", 4),
    (7, 1): ("abs_long", 6), (7, 2): ("pc_displacement", 4),
    (7, 3): ("pc_indexed", 4),
}
RETURNS = {0x4E75: "rts", 0x4E77: "rtr", 0x4E73: "rte"}
SITE_KINDS = tuple(f"{op}_{ea}" for op in ("jmp", "jsr") for ea, _ in CONTROL_EA.values()) + (
    *RETURNS.values(), "branch", "move", "movea", "unknown",
)


def word(rom, pos):
    return int.from_bytes(rom[pos:pos + 2], "big")


def control_kind(rom, pos):
    if pos is None or pos % 2 or not 0 <= pos <= len(rom) - 2:
        return "unknown"
    op = word(rom, pos)
    if op in RETURNS:
        return RETURNS[op]
    if op & 0xF000 == 0x6000 or op & 0xF0F8 == 0x50C8:
        size = 4 if op & 0xF000 == 0x5000 or op & 0xFF == 0 else 2
        return "branch" if pos + size <= len(rom) else "unknown"
    operation = {0x4EC0: "jmp", 0x4E80: "jsr"}.get(op & 0xFFC0)
    mode, reg = (op >> 3) & 7, op & 7
    ea = CONTROL_EA.get((mode, reg if mode == 7 else None))
    if operation is None or ea is None or pos + ea[1] > len(rom):
        return "unknown"
    if ea[0].endswith("_indexed") and word(rom, pos + 2) & 0x0700:
        return "unknown"
    return f"{operation}_{ea[0]}"


def move_kind(rom, pos):
    """Classify ordinary MOVE/MOVEA (not status-register or USP transfers)."""
    if pos is None or pos % 2 or not 0 <= pos <= len(rom) - 2:
        return None, None, 0
    op = word(rom, pos)
    width = {1: "byte", 2: "long", 3: "word"}.get(op >> 12)
    if width is None:
        return None, None, 0
    src_mode, src_reg = (op >> 3) & 7, op & 7
    dst_mode, dst_reg = (op >> 6) & 7, (op >> 9) & 7
    if width == "byte" and 1 in (src_mode, dst_mode) or dst_mode == 7 and dst_reg > 1:
        return None, None, 0

    length = 2
    for mode, reg in ((src_mode, src_reg), (dst_mode, dst_reg)):
        if mode < 5:
            continue
        if mode == 7 and reg > 4:
            return None, None, 0
        if mode == 6 or (mode, reg) == (7, 3):
            if pos + length + 2 > len(rom) or word(rom, pos + length) & 0x0700:
                return None, None, 0
        length += 4 if mode == 7 and (reg == 1 or reg == 4 and width == "long") else 2
    if pos + length > len(rom):
        return None, None, 0
    return "movea" if dst_mode == 1 else "move", width, length


def emitted_predecessor_count(emitted, site):
    if site not in emitted:
        return 0
    ends = {}
    for pos, length in emitted.items():
        end = pos + length
        ends[end] = pos if end not in ends else None
    count = 0
    while (site := ends.get(site)) is not None:
        count += 1
    return count


def target_decode(rom, target):
    try:
        with redirect_stderr(StringIO()):
            import capstone
            decoder = capstone.Cs(capstone.CS_ARCH_M68K,
                                  capstone.CS_MODE_BIG_ENDIAN | capstone.CS_MODE_M68K_000)
            data = rom[target:target + 10] if target % 2 == 0 else b""
            inst = next(decoder.disasm_lite(data.ljust(10, b"\xff"), target, 1), None) if data else None
    except Exception:
        return 0, 0
    if inst is not None:
        address, size, mnemonic, _ = inst
        if (address == target and size in (2, 4, 6, 8, 10) and size <= len(data)
                and mnemonic not in ("dc.w", "illegal")):
            return 1, size
    return 1, 0


def bus_address(value):
    require(type(value) is int and 0 <= value < BUS_SIZE)
    return value


def owner_evidence(path, rom, target, transfer, site):
    data = json.loads(path.read_text(encoding="utf-8"))
    require(type(data) is dict and set(data) == {"rom_sha256", "decoded", "routines", "references"})
    require(data["rom_sha256"] == hashlib.sha256(rom).hexdigest())
    require(all(type(data[key]) is list for key in ("decoded", "routines", "references")))
    reachable = {}
    speculative = {}
    for row in data["decoded"]:
        require(type(row) is list and len(row) == 3)
        address, length, provenance = row
        bus_address(address)
        end = ROM_SIZE if address < ROM_SIZE else BUS_SIZE
        require(type(length) is int and length in (2, 4, 6, 8, 10)
                and address % 2 == 0 and address + length <= end)
        require(provenance in ("reachable", "speculative"))
        decoded = reachable if provenance == "reachable" else speculative
        require(address not in decoded)
        decoded[address] = length
    routines = {bus_address(address) for address in data["routines"]}
    require(routines <= reachable.keys())
    references = set()
    for row in data["references"]:
        require(type(row) is list and len(row) == 3)
        source, dest, kind = row
        bus_address(source)
        bus_address(dest)
        require(kind in (*FLOW_KINDS, "table", "constant"))
        if dest == target:
            references.add((source, kind))
    flow = {(source, kind) for source, kind in references if kind in FLOW_KINDS and source in reachable}
    return {
        "reachable_boundary": int(target in reachable),
        "inside_reachable_instruction": int(any(a < target < a + n for a, n in reachable.items())),
        "plausible_boundary": int(target in speculative and target not in reachable),
        "routine_entry": int(target in routines),
        "table_references": sum(kind == "table" for _, kind in references),
        "constant_references": sum(kind == "constant" for _, kind in references),
        "reachable_flow_references": len(flow),
        "reachable_site_to_target": int(any(source == site for source, _ in flow)),
        "reachable_site_matches_reported_transfer": int((site, transfer) in flow),
    }


def diagnose(args):
    require(2 <= len(args) <= 4)
    rom = Path(args[0]).read_bytes()
    require(len(rom) == ROM_SIZE)
    target, transfer, site = stop_report(Path(args[1]))
    unit = Path(args[2]) if len(args) >= 3 and args[2] != "-" else None
    evidence = Path(args[3]) if len(args) == 4 else None
    emitted = {} if unit is None else emitted_instructions(unit)
    move, width, move_length = move_kind(rom, site)
    kind = move or control_kind(rom, site)
    emitted_length = emitted.get(site, 0)
    decoder_available, decode_length = target_decode(rom, target)
    report = {
        "site_emitted": int(site in emitted),
        "site_emitted_length": emitted_length,
        "site_contiguous_emitted_predecessors": emitted_predecessor_count(emitted, site),
        "site_fallthrough_matches_target": int(move is not None and move_length == emitted_length
                                               and site + emitted_length == target),
        **{f"site_kind_{name}": int(kind == name) for name in SITE_KINDS},
        **{f"site_move_{name}": int(width == name) for name in ("byte", "word", "long")},
        "decoder_available": decoder_available,
        "decoder_unavailable": 1 - decoder_available,
        "target_direct_decode_plausible": int(decode_length != 0),
        "target_direct_decode_length": decode_length,
        "target_even": int(target % 2 == 0),
        "target_in_boot_rom": int(target < ROM_SIZE),
        **{f"transfer_{kind}": int(kind == transfer) for kind in TRANSFERS},
        "raw_be_long_matches": aligned_matches(rom, target, 4) if target < 1 << 32 else 0,
        "raw_be_short_matches": aligned_matches(rom, target & 0xFFFF, 2)
        if target < 0x8000 or 0xFF8000 <= target < BUS_SIZE else 0,
        "reset_vector_matches": int(int.from_bytes(rom[4:8], "big") % BUS_SIZE == target),
        "relift_unit_supplied": int(unit is not None),
        "emitted_boundary": int(target in emitted),
        "inside_emitted_instruction": int(any(a < target < a + n for a, n in emitted.items())),
        **emitted_absolute_flow(rom, emitted, target, site),
        "evidence_supplied": int(evidence is not None),
        "reachable_boundary": 0,
        "inside_reachable_instruction": 0,
        "plausible_boundary": 0,
        "routine_entry": 0,
        "table_references": 0,
        "constant_references": 0,
        "reachable_flow_references": 0,
        "reachable_site_to_target": 0,
        "reachable_site_matches_reported_transfer": 0,
    }
    if evidence is not None:
        report.update(owner_evidence(evidence, rom, target, transfer, site))
    return report


def main():
    try:
        report = diagnose(sys.argv[1:])
        status = 0
    except (Exception, KeyboardInterrupt):
        report = {"input_errors": 1}
        status = 2
    try:
        sys.stdout.write(json.dumps(report, sort_keys=True) + "\n")
        sys.stdout.flush()
    except (OSError, KeyboardInterrupt):
        sys.stdout = None
        return 2
    return status


if __name__ == "__main__":
    sys.exit(main())