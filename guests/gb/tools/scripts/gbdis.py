"""gbdis.py ROM BANK ADDR [N]: disassemble N instructions of an SM83 ROM, BANK and ADDR in hex."""
import sys
rom = open(sys.argv[1], "rb").read()
bank = int(sys.argv[2], 16); a = int(sys.argv[3], 16); n = int(sys.argv[4]) if len(sys.argv) > 4 else 24
R8 = ["b", "c", "d", "e", "h", "l", "(hl)", "a"]
R16 = ["bc", "de", "hl", "sp"]; R16S = ["bc", "de", "hl", "af"]
CC = ["nz", "z", "nc", "c"]
ALU = ["add a,", "adc a,", "sub", "sbc a,", "and", "xor", "or", "cp"]
def rd(x):
    if x < 0x4000: return rom[x]
    return rom[bank * 0x4000 + (x - 0x4000)]
def s8(v): return v - 256 if v > 127 else v
for _ in range(n):
    o = rd(a); L = 1; t = None
    if o == 0: t = "nop"
    elif o == 0x10: t = "stop"; L = 2
    elif o == 0x76: t = "halt"
    elif o == 0x08: t = "ld (%04x),sp" % (rd(a+1) | rd(a+2) << 8); L = 3
    elif o & 0xcf == 1: t = "ld %s,%04x" % (R16[o >> 4], rd(a+1) | rd(a+2) << 8); L = 3
    elif o & 0xcf == 9: t = "add hl,%s" % R16[o >> 4]
    elif o & 0xef == 2: t = "ld (%s),a" % ["bc", "de"][o >> 4]
    elif o & 0xef == 0xa: t = "ld a,(%s)" % ["bc", "de"][o >> 4]
    elif o == 0x22: t = "ld (hl+),a"
    elif o == 0x2a: t = "ld a,(hl+)"
    elif o == 0x32: t = "ld (hl-),a"
    elif o == 0x3a: t = "ld a,(hl-)"
    elif o & 0xcf == 3: t = "inc %s" % R16[o >> 4]
    elif o & 0xcf == 0xb: t = "dec %s" % R16[o >> 4]
    elif o & 0xc7 == 4: t = "inc %s" % R8[o >> 3 & 7]
    elif o & 0xc7 == 5: t = "dec %s" % R8[o >> 3 & 7]
    elif o & 0xc7 == 6: t = "ld %s,%02x" % (R8[o >> 3 & 7], rd(a+1)); L = 2
    elif o in (7, 0xf, 0x17, 0x1f, 0x27, 0x2f, 0x37, 0x3f): t = ["rlca","rrca","rla","rra","daa","cpl","scf","ccf"][o >> 3 & 7]
    elif o == 0x18: t = "jr %04x" % (a + 2 + s8(rd(a+1))); L = 2
    elif o & 0xe7 == 0x20: t = "jr %s,%04x" % (CC[o >> 3 & 3], a + 2 + s8(rd(a+1))); L = 2
    elif 0x40 <= o < 0x80: t = "ld %s,%s" % (R8[o >> 3 & 7], R8[o & 7])
    elif 0x80 <= o < 0xc0: t = "%s %s" % (ALU[o >> 3 & 7], R8[o & 7])
    elif o & 0xc7 == 0xc6: t = "%s %02x" % (ALU[o >> 3 & 7], rd(a+1)); L = 2
    elif o & 0xe7 == 0xc0: t = "ret %s" % CC[o >> 3 & 3]
    elif o == 0xc9: t = "ret"
    elif o == 0xd9: t = "reti"
    elif o & 0xcf == 0xc1: t = "pop %s" % R16S[o >> 4 & 3]
    elif o & 0xcf == 0xc5: t = "push %s" % R16S[o >> 4 & 3]
    elif o & 0xe7 == 0xc2: t = "jp %s,%04x" % (CC[o >> 3 & 3], rd(a+1) | rd(a+2) << 8); L = 3
    elif o == 0xc3: t = "jp %04x" % (rd(a+1) | rd(a+2) << 8); L = 3
    elif o & 0xe7 == 0xc4: t = "call %s,%04x" % (CC[o >> 3 & 3], rd(a+1) | rd(a+2) << 8); L = 3
    elif o == 0xcd: t = "call %04x" % (rd(a+1) | rd(a+2) << 8); L = 3
    elif o & 0xc7 == 0xc7: t = "rst %02x" % (o & 0x38)
    elif o == 0xe0: t = "ldh (ff%02x),a" % rd(a+1); L = 2
    elif o == 0xf0: t = "ldh a,(ff%02x)" % rd(a+1); L = 2
    elif o == 0xe2: t = "ld (c),a"
    elif o == 0xf2: t = "ld a,(c)"
    elif o == 0xea: t = "ld (%04x),a" % (rd(a+1) | rd(a+2) << 8); L = 3
    elif o == 0xfa: t = "ld a,(%04x)" % (rd(a+1) | rd(a+2) << 8); L = 3
    elif o == 0xe8: t = "add sp,%d" % s8(rd(a+1)); L = 2
    elif o == 0xf8: t = "ld hl,sp%+d" % s8(rd(a+1)); L = 2
    elif o == 0xe9: t = "jp hl"
    elif o == 0xf9: t = "ld sp,hl"
    elif o == 0xf3: t = "di"
    elif o == 0xfb: t = "ei"
    elif o == 0xcb:
        c = rd(a+1); L = 2
        t = "%s %s" % (["rlc","rrc","rl","rr","sla","sra","swap","srl"][c >> 3 & 7] if c < 0x40 else ["", "bit", "res", "set"][c >> 6] + " %d," % (c >> 3 & 7), R8[c & 7])
    else: t = "db %02x" % o
    print("%04x  %-20s %s" % (a, " ".join("%02x" % rd(a + i) for i in range(L)), t))
    a += L
