import re
import sys
from pathlib import Path

OPS = {
    "lda": {"imm": 0xA9, "zp": 0xA5, "abs": 0xAD, "absx": 0xBD},
    "ldx": {"imm": 0xA2, "zp": 0xA6, "abs": 0xAE},
    "ldy": {"imm": 0xA0},
    "sta": {"zp": 0x85, "abs": 0x8D, "absx": 0x9D, "zpx": 0x95},
    "stx": {"zp": 0x86, "abs": 0x8E},
    "and": {"imm": 0x29},
    "eor": {"imm": 0x49, "zp": 0x45},
    "ora": {"imm": 0x09},
    "adc": {"imm": 0x69},
    "cmp": {"imm": 0xC9},
    "cpx": {"imm": 0xE0},
    "inc": {"zp": 0xE6, "abs": 0xEE},
    "rol": {"zp": 0x26},
    "bit": {"abs": 0x2C},
    "jmp": {"abs": 0x4C},
    "jsr": {"abs": 0x20},
    "bne": {"rel": 0xD0},
    "beq": {"rel": 0xF0},
    "bpl": {"rel": 0x10},
    "bmi": {"rel": 0x30},
    "bcc": {"rel": 0x90},
    "sei": {"imp": 0x78},
    "cli": {"imp": 0x58},
    "cld": {"imp": 0xD8},
    "clc": {"imp": 0x18},
    "txs": {"imp": 0x9A},
    "txa": {"imp": 0x8A},
    "tax": {"imp": 0xAA},
    "inx": {"imp": 0xE8},
    "iny": {"imp": 0xC8},
    "dex": {"imp": 0xCA},
    "dey": {"imp": 0x88},
    "rts": {"imp": 0x60},
    "rti": {"imp": 0x40},
    "nop": {"imp": 0xEA},
    "lsra": {"imp": 0x4A},
}


def num(text, labels):
    text = text.strip()
    if text.startswith("$"):
        return int(text[1:], 16)
    if text.isdigit():
        return int(text)
    return labels[text]


def operand(op, mnem, labels):
    if op is None:
        return "imp", 0
    if mnem == "lsr" and op == "a":
        return "imp", 0
    if op.startswith("#"):
        return "imm", num(op[1:], labels) & 0xFF
    m = re.fullmatch(r"(.+),x", op)
    indexed = bool(m)
    value = num(m.group(1) if m else op, labels)
    if mnem in ("bne", "beq", "bpl", "bmi", "bcc"):
        return "rel", value
    if indexed:
        return ("zpx" if value < 256 and "zpx" in OPS[mnem] else "absx"), value
    if value < 256 and "zp" in OPS[mnem]:
        return "zp", value
    return "abs", value


def parse(lines):
    items = []
    for line in lines:
        line = line.strip()
        if not line:
            continue
        if line.endswith(":"):
            items.append(("label", line[:-1]))
        elif line.startswith(".org"):
            items.append(("org", int(line.split()[1].replace("$", ""), 16)))
        elif line.startswith(".byte"):
            items.append(("byte", [x.strip() for x in line[5:].split(",")]))
        elif line.startswith(".word"):
            items.append(("word", [x.strip() for x in line[5:].split(",")]))
        else:
            parts = line.split(None, 1)
            mnem = parts[0]
            op = parts[1].strip() if len(parts) > 1 else None
            if mnem == "lsr":
                mnem = "lsra"
                op = None
            items.append(("ins", mnem, op))
    return items


def assemble(lines, base):
    items = parse(lines)
    labels = {}
    for final in (False, True):
        out = bytearray()
        pc = base
        for it in items:
            kind = it[0]
            if kind == "label":
                labels[it[1]] = pc
            elif kind == "org":
                out.extend(b"\xff" * (it[1] - pc))
                pc = it[1]
            elif kind == "byte":
                for x in it[1]:
                    out.append(num(x, labels) & 0xFF if final else 0)
                pc += len(it[1])
            elif kind == "word":
                for x in it[1]:
                    v = num(x, labels) if final else 0
                    out.extend([v & 0xFF, v >> 8])
                pc += 2 * len(it[1])
            else:
                mnem, op = it[1], it[2]
                if not final:
                    try:
                        mode, value = operand(op, mnem, labels)
                    except KeyError:
                        mode = "rel" if OPS[mnem].get("rel") else ("imm" if op and op.startswith("#") else ("absx" if op and op.endswith(",x") else "abs"))
                        value = 0
                else:
                    mode, value = operand(op, mnem, labels)
                code = OPS[mnem][mode]
                out.append(code)
                pc += 1
                if mode == "imp":
                    continue
                if mode in ("imm", "zp", "zpx"):
                    out.append(value & 0xFF)
                    pc += 1
                elif mode == "rel":
                    out.append((value - (pc + 1)) & 0xFF if final else 0)
                    pc += 1
                else:
                    out.extend([value & 0xFF, value >> 8])
                    pc += 2
    return bytes(out)


def serial_write(value, addr):
    lines = ["lda #$%02x" % value]
    for i in range(5):
        lines.append("sta $%04x" % addr)
        if i < 4:
            lines.append("lsr a")
    return lines


COMMON_INIT = [
    "sei",
    "cld",
    "lda #$40",
    "sta $4017",
    "ldx #$ff",
    "txs",
    "lda #$00",
    "sta $2000",
    "sta $2001",
    "sta $00",
    "sta $01",
    "bit $2002",
    "w1:",
    "bit $2002",
    "bpl w1",
    "w2:",
    "bit $2002",
    "bpl w2",
    "lda #$3f",
    "sta $2006",
    "lda #$00",
    "sta $2006",
    "ldx #$00",
    "pl:",
    "lda pal,x",
    "sta $2007",
    "inx",
    "cpx #$20",
    "bne pl",
    "lda #$20",
    "sta $2006",
    "lda #$00",
    "sta $2006",
    "ldy #$04",
    "nt1:",
    "ldx #$00",
    "nt2:",
    "txa",
    "eor $01",
    "sta $2007",
    "inx",
    "bne nt2",
    "dey",
    "bne nt1",
    "lda #$00",
    "sta $2003",
    "ldx #$00",
    "sp:",
    "lda spr,x",
    "sta $2004",
    "inx",
    "cpx #$08",
    "bne sp",
    "ldx #$00",
    "cp:",
    "lda ramcode,x",
    "sta $0300,x",
    "inx",
    "cpx #$03",
    "bne cp",
]

CHR_FILL = [
    "lda #$00",
    "sta $2006",
    "sta $2006",
    "ldy #$20",
    "cf1:",
    "ldx #$00",
    "cf2:",
    "stx $2007",
    "inx",
    "bne cf2",
    "dey",
    "bne cf1",
]

PAD_READ = [
    "lda #$01",
    "sta $4016",
    "lda #$00",
    "sta $4016",
    "ldx #$08",
    "rd:",
    "lda $4016",
    "lsr a",
    "rol $02",
    "dex",
    "bne rd",
]

TAIL_DATA = [
    "pal:",
    ".byte $0f,$01,$21,$30,$0f,$06,$16,$26,$0f,$09,$19,$29,$0f,$02,$12,$22",
    ".byte $0f,$11,$21,$31,$0f,$15,$25,$35,$0f,$1a,$2a,$3a,$0f,$0c,$1c,$2c",
    "spr:",
    ".byte $20,$01,$00,$30,$40,$02,$01,$50",
    "ramcode:",
    ".byte $e6,$10,$60",
]


def nmi_common(extra):
    return ["nmi:", "inc $00", "bne n1", "inc $01", "n1:"] + PAD_READ + extra + [
        "jsr $0300",
        "lda $02",
        "sta $2005",
        "lda $00",
        "sta $2005",
        "rti",
    ]


def vectors(base, nmi, reset, irq):
    return [".org $%04x" % (base + 0x3FFA), ".word %s,%s,%s" % (nmi, reset, irq)]


def banked(mapper, bankswitch, prg_banks=4):
    reset = ["reset:"]
    if mapper == 1:
        reset += ["lda #$80", "sta $8000"] + serial_write(0x0E, 0x8000)
    reset += COMMON_INIT + CHR_FILL + [
        "lda #$00",
        "sta $2006",
        "sta $2006",
        "lda #$90",
        "sta $2000",
        "lda #$1e",
        "sta $2001",
        "cli",
        "fv:",
        "jmp fv",
    ]
    nmi = nmi_common(["lda $00", "and #$03"] + bankswitch + ["jsr $8000"])
    body = reset + nmi + ["irq:", "rti"] + TAIL_DATA + vectors(0xC000, "nmi", "reset", "irq")
    last = assemble(body, 0xC000)
    assert len(last) == 0x4000
    banks = []
    for n in range(prg_banks - 1):
        code = assemble(["lda #$%02x" % (n + 1), "sta $10", "inc $20", "rts"], 0x8000)
        banks.append(code + b"\xff" * (0x4000 - len(code)))
    banks.append(last)
    header = bytes([0x4E, 0x45, 0x53, 0x1A, prg_banks, 0, (mapper & 0xF) << 4 | 1, mapper & 0xF0]) + bytes(8)
    return header + b"".join(banks)


def nrom():
    reset = ["reset:"] + COMMON_INIT + [
        "lda #$90",
        "sta $2000",
        "lda #$1e",
        "sta $2001",
        "fv:",
        "jmp fv",
    ]
    nmi = nmi_common([])
    body = reset + nmi + ["irq:", "rti"] + TAIL_DATA + vectors(0x8000 + 0x4000, "nmi", "reset", "irq")
    code = assemble(body, 0xC000)
    assert len(code) == 0x4000
    chr_rom = bytearray()
    for tile in range(512):
        for row in range(8):
            chr_rom.append((tile * 7 + row * 29) & 0xFF)
        for row in range(8):
            chr_rom.append((tile * 13 + row * 3) & 0xFF)
    header = bytes([0x4E, 0x45, 0x53, 0x1A, 1, 1, 0x01, 0x00]) + bytes(8)
    return header + code + bytes(chr_rom[:0x2000])


def mmc3():
    reset = ["reset:", "lda #$00", "sta $e000"] + COMMON_INIT + CHR_FILL + [
        "lda #$06",
        "sta $8000",
        "lda #$00",
        "sta $8001",
        "lda #$07",
        "sta $8000",
        "lda #$01",
        "sta $8001",
        "lda #$00",
        "sta $a000",
        "lda #$07",
        "sta $c000",
        "sta $c001",
        "sta $e001",
        "lda #$00",
        "sta $2006",
        "sta $2006",
        "lda #$88",
        "sta $2000",
        "lda #$1e",
        "sta $2001",
        "cli",
        "fv:",
        "jmp fv",
    ]
    nmi = nmi_common(
        [
            "lda #$06",
            "sta $8000",
            "lda $00",
            "and #$01",
            "sta $8001",
            "jsr $8000",
            "lda #$07",
            "sta $c000",
            "sta $c001",
            "sta $e001",
        ]
    )
    irq = ["irq:", "inc $30", "sta $e000", "sta $e001", "rti"]
    body = reset + nmi + irq + TAIL_DATA + vectors(0xC000, "nmi", "reset", "irq")
    last = assemble(body, 0xC000)
    assert len(last) == 0x4000
    sw0 = assemble(["lda #$01", "sta $10", "inc $20", "rts"], 0x8000)
    sw1 = assemble(["lda #$02", "sta $10", "inc $21", "rts"], 0x8000)
    banks = [sw0 + b"\xff" * (0x2000 - len(sw0)), sw1 + b"\xff" * (0x2000 - len(sw1))]
    header = bytes([0x4E, 0x45, 0x53, 0x1A, 2, 0, 0x41, 0x00]) + bytes(8)
    return header + b"".join(banks) + last


def fds_bios():
    code = assemble(
        [
            "reset:",
            "sei",
            "cld",
            "ldx #$ff",
            "txs",
            "lda #$00",
            "sta $2000",
            "sta $2001",
            "bit $2002",
            "w1:",
            "bit $2002",
            "bpl w1",
            "lda #$3f",
            "sta $2006",
            "lda #$00",
            "sta $2006",
            "lda #$21",
            "sta $2007",
            "lda #$90",
            "sta $2000",
            "lda #$1e",
            "sta $2001",
            "fv:",
            "jmp fv",
            "nmi:",
            "inc $00",
            "rti",
            ".org $fffa",
            ".word nmi,reset,nmi",
        ],
        0xE000,
    )
    return code


def fds_disk():
    side = bytearray(65500)
    side[0] = 1
    side[1:15] = b"*NINTENDO-HVC*"
    side[0x38] = 2
    side[0x39] = 1
    side[0x3A] = 3
    side[0x3B] = 0
    side[0x3C:0x3C + 8] = b"TESTFILE"
    side[0x3D + 8] = 0x00
    side[0x3A + 0x0D] = 4
    side[0x3A + 0x0E] = 0
    side[0x4A] = 4
    side[0x4B:0x4F] = b"\x01\x02\x03\x04"
    return b"FDS\x1a\x01" + bytes(11) + bytes(side)


def main():
    if len(sys.argv) != 2:
        sys.exit("usage: make-rom.py OUTDIR")
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    (out / "nrom.nes").write_bytes(nrom())
    (out / "uxrom.nes").write_bytes(banked(2, ["sta $8000"]))
    (out / "mmc1.nes").write_bytes(banked(1, serial_write_a()))
    (out / "mmc3.nes").write_bytes(mmc3())
    (out / "fds-test.bios").write_bytes(fds_bios())
    (out / "fds-test.fds").write_bytes(fds_disk())


def serial_write_a():
    lines = []
    for i in range(5):
        lines.append("sta $e000")
        if i < 4:
            lines.append("lsr a")
    return lines


main()
