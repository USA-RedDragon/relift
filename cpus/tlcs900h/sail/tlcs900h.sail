/*!
The Toshiba TLCS-900/H instruction set: the base page, the source-memory
pages (prefixes 0x80-0xAF, 0xC0-0xC5, 0xD0-0xD5, 0xE0-0xE5 by operand size),
the register pages (0xC7-0xCF, 0xD7-0xDF, 0xE7-0xEF by size), the
destination-memory page (0xB0-0xBF, 0xF0-0xF5) and the interrupt entries.
Part of relift, MIT licensed.

The semantics, the flag rules and the clock counts follow the TLCS-900/H
core of ares (component/processor/tlcs900h, ISC licence, Copyright (c)
2004-2025 ares team, Near et al; see the notice at the end of this file),
from which they are ported, and the TLCS-900/H data book where ares leaves
a value open: TSET sets Z to the complement of the bit, MDEC adds the
modulus when the register is a multiple of it, DIV and DIVS set V when the
quotient does not fit or the divisor is zero. A flag the data book calls
undefined keeps its value.

State: the live register bank XWA XBC XDE XHL (the bank RFP selects), the
four stored banks B0XWA to B3XHL, XIX XIY XIZ XSP, RFP, IFF, the flags S Z
H V N C and their alternate set (F'), the micro-DMA control registers DMAS,
DMAD and DMAM 0 to 3, INTNEST, and REP, 1 while a repeat (LDIR, LDDR, CPIR,
CPDR) goes on, which ares runs as one instruction: its next round neither
fetches the bytes again nor charges the clocks before the first round. A
bank holds the current values of its registers while it is not the current
one; SetRFP stores the live bank and loads the new one. PC holds the address
of the instruction (24 bits).


An instruction is Begin() and then one clause of its page's decode function;
the generator runs both, as Step does. Page says which page the template is
for (0 base, 1 to 3 source memory of 1, 2 or 4 bytes, 4 to 6 register of 1,
2 or 4 bytes, 7 destination memory, 8 interrupt entry); it, FetchAddr (the
address of the next instruction byte), EA (the memory operand's address),
RCode (the register page's register, as an 8-bit register code), Ldar (the
LDAR form of the destination page) and Clk (the clock so far) are lift-time
values of the model, not guest state.

Every data access is a cut call with the clock count at which it happens:
the count of the clocks ares charges before it. MemFetch is an instruction
byte; MemRead and MemWrite move 1, 2 or 4 bytes, little-endian, and
StackRead and StackWrite are the stack's, which ares makes without first
spending the clocks its prefetch counter holds. SpendIf charges clocks when
a run-time condition holds, outside Clk. Resume says the instruction goes
on with a repeat. Cycles gives the instruction's total. BranchAt is a
control transfer at the clock so far (BranchTo); an instruction without one
goes on to the next. Decide marks the condition of a
conditional CALL or RET, whose taken path has bus accesses. TLCS_Halt is
HALT, for the per-CPU layer.
*/

default Order dec

$include <prelude.sail>

union exception = {
    Error_Undefined : unit
}

register XWA : bits(32)
register XBC : bits(32)
register XDE : bits(32)
register XHL : bits(32)
register XIX : bits(32)
register XIY : bits(32)
register XIZ : bits(32)
register XSP : bits(32)
register B0XWA : bits(32)
register B0XBC : bits(32)
register B0XDE : bits(32)
register B0XHL : bits(32)
register B1XWA : bits(32)
register B1XBC : bits(32)
register B1XDE : bits(32)
register B1XHL : bits(32)
register B2XWA : bits(32)
register B2XBC : bits(32)
register B2XDE : bits(32)
register B2XHL : bits(32)
register B3XWA : bits(32)
register B3XBC : bits(32)
register B3XDE : bits(32)
register B3XHL : bits(32)
register RFP : bits(2)
register IFF : bits(3)
register SF : bits(1)
register ZF : bits(1)
register HF : bits(1)
register VF : bits(1)
register NF : bits(1)
register CF : bits(1)
register SA : bits(1)
register ZA : bits(1)
register HA : bits(1)
register VA : bits(1)
register NA : bits(1)
register CA : bits(1)
register DMAS0 : bits(32)
register DMAS1 : bits(32)
register DMAS2 : bits(32)
register DMAS3 : bits(32)
register DMAD0 : bits(32)
register DMAD1 : bits(32)
register DMAD2 : bits(32)
register DMAD3 : bits(32)
register DMAM0 : bits(32)
register DMAM1 : bits(32)
register DMAM2 : bits(32)
register DMAM3 : bits(32)
register INTNEST : bits(16)
register REP : bits(1)
register PC : bits(24)

/** Lift-time values of the model. */
register Page : bits(4)
register FetchAddr : bits(24)
register EA : bits(32)
register RCode : bits(8)
register Ldar : bits(1)
register Clk : bits(16)
register Pre : bits(8)

enum BranchType = {BranchType_JMP, BranchType_CALL, BranchType_RET}

val MemFetch : (bits(24), int) -> bits(8)

val MemRead : (bits(24), int, int) -> bits(32)

val MemWrite : (bits(24), bits(32), int, int) -> unit

val StackRead : (bits(24), int, int) -> bits(32)

val StackWrite : (bits(24), bits(32), int, int) -> unit

val SpendIf : (bool, int, int) -> unit

val Resume : bool -> unit

val Cycles : int -> unit

val BranchAt : (bits(24), BranchType, int) -> unit

val BranchTo : (bits(24), BranchType) -> unit

function BranchTo (t, k) = BranchAt(t, k, unsigned(Clk))

val Decide : bool -> bool

val TLCS_Halt : unit -> unit

val GetR32 : bits(3) -> bits(32)

val SetR32 : (bits(3), bits(32)) -> unit

val GetBank : (bits(2), bits(2)) -> bits(32)

val SetBank : (bits(2), bits(2), bits(32)) -> unit

val ModeSet : (bits(32), bits(16), bits(24), bits(1)) -> unit

val ModeEA : unit -> bits(32)

val ModeClk : unit -> bits(16)

val ModeNext : unit -> bits(24)

val ModeLdar : unit -> bits(1)

val mult_bits = pure "mult_bits" : forall 'n. (bits('n), bits('n)) -> bits('n)

val ZeroExtend : forall 'n 'm, 'm >= 'n. (bits('n), int('m)) -> bits('m)

function ZeroExtend (x, m) = sail_zero_extend(x, m)

val SignExtend : forall 'n 'm, 'm >= 'n. (bits('n), int('m)) -> bits('m)

function SignExtend (x, m) = sail_sign_extend(x, m)

val Bit : bool -> bits(1)

function Bit (b) = if b then 0b1 else 0b0

val Undefined : unit -> unit

function Undefined () = throw(Error_Undefined())

/** 1 when x has an even number of set bits. */

val Parity8 : bits(8) -> bits(1)

function Parity8 (x) = {
    let a : bits(4) = xor_vec(x[7 .. 4], x[3 .. 0]);
    let b : bits(2) = xor_vec(a[3 .. 2], a[1 .. 0]);
    not_vec(xor_vec([b[1]], [b[0]]))
}

/** Operand sizes are 1, 2 or 4 bytes; a value of any size is held in 32
   bits, zero above its size. */

val SizeOf : unit -> int

function SizeOf () = match Page {
    0b0001 => 1,
    0b0010 => 2,
    0b0011 => 4,
    0b0100 => 1,
    0b0101 => 2,
    0b0110 => 4,
    _ => 1
}

val Trunc : (bits(32), int) -> bits(32)

function Trunc (x, sz) = {
    if sz == 1 then ZeroExtend(x[7 .. 0], 32)
    else if sz == 2 then ZeroExtend(x[15 .. 0], 32)
    else x
}

val SExt : (bits(32), int) -> bits(32)

function SExt (x, sz) = {
    if sz == 1 then SignExtend(x[7 .. 0], 32)
    else if sz == 2 then SignExtend(x[15 .. 0], 32)
    else x
}

val Msb : (bits(32), int) -> bits(1)

function Msb (x, sz) = {
    if sz == 1 then [x[7]]
    else if sz == 2 then [x[15]]
    else [x[31]]
}

val IsZero : (bits(32), int) -> bits(1)

function IsZero (x, sz) = Bit(Trunc(x, sz) == 0x00000000)

/** The parity flag of a logic result; a 4-byte result leaves V as it was. */

val ParityV : (bits(32), int) -> unit

function ParityV (x, sz) = {
    if sz == 1 then VF = Parity8(x[7 .. 0])
    else if sz == 2 then VF = Parity8(xor_vec(x[15 .. 8], x[7 .. 0]))
    else ()
}

/** The clock. */

val Spend : int -> unit

function Spend (n) = {
    Clk = Clk + n
}

val Done : unit -> unit

function Done () = Cycles(unsigned(Clk))

/** Instruction bytes. */

val Imm8 : unit -> bits(8)

function Imm8 () = {
    let v = MemFetch(FetchAddr, unsigned(Clk));
    FetchAddr = FetchAddr + 0x000001;
    v
}

val Imm16 : unit -> bits(16)

function Imm16 () = {
    let lo = Imm8();
    let hi = Imm8();
    hi @ lo
}

val Imm24 : unit -> bits(24)

function Imm24 () = {
    let lo = Imm16();
    let hi = Imm8();
    hi @ lo
}

val Imm32 : unit -> bits(32)

function Imm32 () = {
    let lo = Imm16();
    let hi = Imm16();
    hi @ lo
}

val ImmSz : int -> bits(32)

function ImmSz (sz) = {
    if sz == 1 then ZeroExtend(Imm8(), 32)
    else if sz == 2 then ZeroExtend(Imm16(), 32)
    else Imm32()
}

/** The address of the next instruction. */

val NextPC : unit -> bits(24)

function NextPC () = FetchAddr

/** Memory, at the clock so far. */

val Rd : (bits(32), int) -> bits(32)

function Rd (a, sz) = MemRead(a[23 .. 0], sz, unsigned(Clk))

val Wr : (bits(32), bits(32), int) -> unit

function Wr (a, v, sz) = MemWrite(a[23 .. 0], Trunc(v, sz), sz, unsigned(Clk))

/** The live registers by their 3-bit number: XWA XBC XDE XHL XIX XIY XIZ
   XSP. */

val R32 : bits(3) -> bits(32)

function R32 (i) = GetR32(i)

val R32_write : (bits(3), bits(32)) -> unit

function R32_write (i, v) = SetR32(i, v)

/** The stored banks: bank n, register i (XWA XBC XDE XHL). */

val Stored : (bits(2), bits(2)) -> bits(32)

function Stored (n, i) = GetBank(n, i)

val Stored_write : (bits(2), bits(2), bits(32)) -> unit

function Stored_write (n, i, v) = SetBank(n, i, v)

/** Register i of bank n, which may be the live one: n is known at lift
   time, RFP only when the instruction runs. */

val Bank : (bits(2), bits(2)) -> bits(32)

function Bank (n, i) = if RFP == n then R32(0b0 @ i) else Stored(n, i)

val Bank_write : (bits(2), bits(2), bits(32)) -> unit

function Bank_write (n, i, v) = {
    if RFP == n then R32_write(0b0 @ i, v) else Stored_write(n, i, v)
}

/** Register i of the bank before the current one, never the live bank. */

val Prev : bits(2) -> bits(32)

function Prev (i) = {
    let p = RFP - 0b01;
    if p == 0b00 then Stored(0b00, i)
    else if p == 0b01 then Stored(0b01, i)
    else if p == 0b10 then Stored(0b10, i)
    else Stored(0b11, i)
}

val Prev_write : (bits(2), bits(32)) -> unit

function Prev_write (i, v) = {
    let p = RFP - 0b01;
    if p == 0b00 then Stored_write(0b00, i, v)
    else if p == 0b01 then Stored_write(0b01, i, v)
    else if p == 0b10 then Stored_write(0b10, i, v)
    else Stored_write(0b11, i, v)
}

/** The 32-bit register an 8-bit register code names: 0x00-0x3F a bank
   by number, 0xD0-0xDF the previous bank, 0xE0-0xEF the current bank,
   0xF0-0xFF XIX XIY XIZ XSP; bits 1 and 0 pick the byte. */

val Code32 : bits(8) -> bits(32)

function Code32 (c) = {
    let i = c[3 .. 2];
    if c[7 .. 6] == 0b00 then Bank(c[5 .. 4], i)
    else if c[7 .. 4] == 0xD then Prev(i)
    else if c[7 .. 4] == 0xE then R32(0b0 @ i)
    else if c[7 .. 4] == 0xF then R32(0b1 @ i)
    else {
        Undefined();
        0x00000000
    }
}

val Code32_write : (bits(8), bits(32)) -> unit

function Code32_write (c, v) = {
    let i = c[3 .. 2];
    if c[7 .. 6] == 0b00 then Bank_write(c[5 .. 4], i, v)
    else if c[7 .. 4] == 0xD then Prev_write(i, v)
    else if c[7 .. 4] == 0xE then R32_write(0b0 @ i, v)
    else if c[7 .. 4] == 0xF then R32_write(0b1 @ i, v)
    else Undefined()
}

/** The part of a 32-bit value a code of size sz names, and the value with
   that part replaced. */

val Part : (bits(32), bits(2), int) -> bits(32)

function Part (v, o, sz) = {
    if sz == 1 then {
        if o == 0b00 then ZeroExtend(v[7 .. 0], 32)
        else if o == 0b01 then ZeroExtend(v[15 .. 8], 32)
        else if o == 0b10 then ZeroExtend(v[23 .. 16], 32)
        else ZeroExtend(v[31 .. 24], 32)
    } else if sz == 2 then {
        if [o[1]] == 0b0 then ZeroExtend(v[15 .. 0], 32) else ZeroExtend(v[31 .. 16], 32)
    } else v
}

val Merge : (bits(32), bits(2), int, bits(32)) -> bits(32)

function Merge (v, o, sz, x) = {
    if sz == 1 then {
        if o == 0b00 then v[31 .. 8] @ x[7 .. 0]
        else if o == 0b01 then v[31 .. 16] @ x[7 .. 0] @ v[7 .. 0]
        else if o == 0b10 then v[31 .. 24] @ x[7 .. 0] @ v[15 .. 0]
        else x[7 .. 0] @ v[23 .. 0]
    } else if sz == 2 then {
        if [o[1]] == 0b0 then v[31 .. 16] @ x[15 .. 0] else x[15 .. 0] @ v[15 .. 0]
    } else x
}

val CodeRead : (bits(8), int) -> bits(32)

function CodeRead (c, sz) = Part(Code32(c), c[1 .. 0], sz)

val CodeWrite : (bits(8), int, bits(32)) -> unit

function CodeWrite (c, sz, x) = Code32_write(c, Merge(Code32(c), c[1 .. 0], sz, x))

/** The register code of a 3-bit register number of size sz: W A B C D E
   H L for bytes, WA BC DE HL IX IY IZ SP for words, XWA to XSP for
   longs. */

val R3Code : (bits(3), int) -> bits(8)

function R3Code (r, sz) = {
    if sz == 1 then 0b1110 @ r[2 .. 1] @ 0b0 @ not_vec([r[0]])
    else 0b111 @ r @ 0b00
}

/** A 3-bit register (the register field of an opcode, known when the
   template is generated). */

val R3 : (bits(3), int) -> bits(32)

function R3 (r, sz) = {
    if sz == 1 then {
        let v = R32(0b0 @ r[2 .. 1]);
        if [r[0]] == 0b0 then ZeroExtend(v[15 .. 8], 32) else ZeroExtend(v[7 .. 0], 32)
    } else Trunc(R32(r), sz)
}

val R3_write : (bits(3), int, bits(32)) -> unit

function R3_write (r, sz, x) = {
    if sz == 1 then {
        let i = 0b0 @ r[2 .. 1];
        let v = R32(i);
        if [r[0]] == 0b0 then R32_write(i, v[31 .. 16] @ x[7 .. 0] @ v[7 .. 0])
        else R32_write(i, v[31 .. 8] @ x[7 .. 0])
    } else if sz == 2 then {
        let v = R32(r);
        R32_write(r, v[31 .. 16] @ x[15 .. 0])
    } else R32_write(r, x)
}

/** The register twice the size holding a register code's register (MUL,
   DIV). */

val Wide : (bits(8), int) -> bits(8)

function Wide (c, sz) = if sz == 1 then c & 0xFE else c & 0xFC

/** A, WA and the counter BC. */

val A_read : unit -> bits(32)

function A_read () = ZeroExtend(XWA[7 .. 0], 32)

val A_write : bits(8) -> unit

function A_write (v) = {
    XWA = XWA[31 .. 8] @ v
}

val BC_read : unit -> bits(16)

function BC_read () = XBC[15 .. 0]

val BC_write : bits(16) -> unit

function BC_write (v) = {
    XBC = XBC[31 .. 16] @ v
}

/** The flags and the status register: S Z 0 H 0 V N C in F; SR has 1,
   IFF, 1 (MAX), 0, RFP and F from bit 15 down. */

val F_read : unit -> bits(8)

function F_read () = SF @ ZF @ 0b0 @ HF @ 0b0 @ VF @ NF @ CF

val F_write : bits(8) -> unit

function F_write (v) = {
    SF = [v[7]];
    ZF = [v[6]];
    HF = [v[4]];
    VF = [v[2]];
    NF = [v[1]];
    CF = [v[0]]
}

val FA_read : unit -> bits(8)

function FA_read () = SA @ ZA @ 0b0 @ HA @ 0b0 @ VA @ NA @ CA

val FA_write : bits(8) -> unit

function FA_write (v) = {
    SA = [v[7]];
    ZA = [v[6]];
    HA = [v[4]];
    VA = [v[2]];
    NA = [v[1]];
    CA = [v[0]]
}

/** The bank switch: the live bank goes back to its store and bank n
   becomes the live one. */

val SaveBank : unit -> unit

function SaveBank () = {
    if RFP == 0b00 then {
        B0XWA = XWA;
        B0XBC = XBC;
        B0XDE = XDE;
        B0XHL = XHL
    } else if RFP == 0b01 then {
        B1XWA = XWA;
        B1XBC = XBC;
        B1XDE = XDE;
        B1XHL = XHL
    } else if RFP == 0b10 then {
        B2XWA = XWA;
        B2XBC = XBC;
        B2XDE = XDE;
        B2XHL = XHL
    } else {
        B3XWA = XWA;
        B3XBC = XBC;
        B3XDE = XDE;
        B3XHL = XHL
    }
}

val LoadBank : bits(2) -> unit

function LoadBank (n) = {
    if n == 0b00 then {
        XWA = B0XWA;
        XBC = B0XBC;
        XDE = B0XDE;
        XHL = B0XHL
    } else if n == 0b01 then {
        XWA = B1XWA;
        XBC = B1XBC;
        XDE = B1XDE;
        XHL = B1XHL
    } else if n == 0b10 then {
        XWA = B2XWA;
        XBC = B2XBC;
        XDE = B2XDE;
        XHL = B2XHL
    } else {
        XWA = B3XWA;
        XBC = B3XBC;
        XDE = B3XDE;
        XHL = B3XHL
    }
}

val SetRFP : bits(2) -> unit

function SetRFP (n) = {
    SaveBank();
    RFP = n;
    LoadBank(n)
}

val SR_read : unit -> bits(32)

function SR_read () = ZeroExtend(0b1 @ IFF @ 0b10 @ RFP @ F_read(), 32)

val SR_write : bits(32) -> unit

function SR_write (v) = {
    F_write(v[7 .. 0]);
    IFF = v[14 .. 12];
    SetRFP(v[9 .. 8])
}

/** The micro-DMA control registers by code: DMAS 0x00-0x0F, DMAD
   0x10-0x1F, DMAM 0x20-0x2F, INTNEST 0x3C; bits 1 and 0 pick the
   part. */

val CR32 : bits(8) -> bits(32)

function CR32 (c) = match c[7 .. 2] {
    0b000000 => DMAS0,
    0b000001 => DMAS1,
    0b000010 => DMAS2,
    0b000011 => DMAS3,
    0b000100 => DMAD0,
    0b000101 => DMAD1,
    0b000110 => DMAD2,
    0b000111 => DMAD3,
    0b001000 => DMAM0,
    0b001001 => DMAM1,
    0b001010 => DMAM2,
    0b001011 => DMAM3,
    0b001111 => ZeroExtend(INTNEST, 32),
    _ => {
        Undefined();
        0x00000000
    }
}

val CR32_write : (bits(8), bits(32)) -> unit

function CR32_write (c, v) = match c[7 .. 2] {
    0b000000 => DMAS0 = v,
    0b000001 => DMAS1 = v,
    0b000010 => DMAS2 = v,
    0b000011 => DMAS3 = v,
    0b000100 => DMAD0 = v,
    0b000101 => DMAD1 = v,
    0b000110 => DMAD2 = v,
    0b000111 => DMAD3 = v,
    0b001000 => DMAM0 = v,
    0b001001 => DMAM1 = v,
    0b001010 => DMAM2 = v,
    0b001011 => DMAM3 = v,
    0b001111 => INTNEST = v[15 .. 0],
    _ => Undefined()
}

/** Conditions: F LT LE ULE OV MI EQ ULT, then their negations T GE GT UGT
   NOV PL NE UGE. */

val Cond : bits(4) -> bool

function Cond (cc) = {
    let c : bool = match cc[2 .. 0] {
        0b000 => false,
        0b001 => xor_vec(SF, VF) == 0b1,
        0b010 => (ZF | xor_vec(SF, VF)) == 0b1,
        0b011 => (CF | ZF) == 0b1,
        0b100 => VF == 0b1,
        0b101 => SF == 0b1,
        0b110 => ZF == 0b1,
        0b111 => CF == 0b1
    };
    if [cc[3]] == 0b1 then not_bool(c) else c
}

/** The stack: XSP moves down before a push and up after a pop. */

val Push : (bits(32), int) -> unit

function Push (v, sz) = {
    XSP = XSP - sz;
    StackWrite(XSP[23 .. 0], Trunc(v, sz), sz, unsigned(Clk))
}

val Pop : int -> bits(32)

function Pop (sz) = {
    let v = StackRead(XSP[23 .. 0], sz, unsigned(Clk));
    XSP = XSP + sz;
    v
}

/** Flags. */

val SetSZ : (bits(32), int) -> unit

function SetSZ (r, sz) = {
    SF = Msb(r, sz);
    ZF = IsZero(r, sz)
}

val Add : (bits(32), bits(32), bits(1), int) -> bits(32)

function Add (x, y, c, sz) = {
    let r = Trunc(x + y + ZeroExtend(c, 32), sz);
    let carries = xor_vec(xor_vec(x, y), r);
    let overflow = xor_vec(x, r) & xor_vec(y, r);
    CF = Msb(xor_vec(carries, overflow), sz);
    NF = 0b0;
    VF = Msb(overflow, sz);
    if sz != 4 then HF = [carries[4]];
    SetSZ(r, sz);
    r
}

val Sub : (bits(32), bits(32), bits(1), int) -> bits(32)

function Sub (x, y, c, sz) = {
    let r = Trunc(x - y - ZeroExtend(c, 32), sz);
    let carries = xor_vec(xor_vec(x, y), r);
    let overflow = xor_vec(x, r) & xor_vec(y, x);
    CF = Msb(xor_vec(carries, overflow), sz);
    NF = 0b1;
    VF = Msb(overflow, sz);
    if sz != 4 then HF = [carries[4]];
    SetSZ(r, sz);
    r
}

val Logic : (bits(32), bits(1), int) -> bits(32)

function Logic (r, h, sz) = {
    CF = 0b0;
    NF = 0b0;
    ParityV(r, sz);
    HF = h;
    SetSZ(r, sz);
    r
}

val Inc : (bits(32), bits(32), int) -> bits(32)

function Inc (x, y, sz) = {
    let r = Trunc(x + y, sz);
    NF = 0b0;
    VF = Msb(xor_vec(x, r) & xor_vec(y, r), sz);
    HF = [xor_vec(xor_vec(x, y), r)[4]];
    SetSZ(r, sz);
    r
}

val Dec : (bits(32), bits(32), int) -> bits(32)

function Dec (x, y, sz) = {
    let r = Trunc(x - y, sz);
    NF = 0b1;
    VF = Msb(xor_vec(x, y) & xor_vec(x, r), sz);
    HF = [xor_vec(xor_vec(x, y), r)[4]];
    SetSZ(r, sz);
    r
}

/** ADD ADC SUB SBC AND XOR OR CP, by the operation number of the
   immediate forms (0xC8-0xCF); CP gives x back. */

val Alu : (bits(3), bits(32), bits(32), int) -> bits(32)

function Alu (op, x, y, sz) = match op {
    0b000 => Add(x, y, 0b0, sz),
    0b001 => Add(x, y, CF, sz),
    0b010 => Sub(x, y, 0b0, sz),
    0b011 => Sub(x, y, CF, sz),
    0b100 => Logic(x & y, 0b1, sz),
    0b101 => Logic(xor_vec(x, y), 0b0, sz),
    0b110 => Logic(x | y, 0b0, sz),
    0b111 => {
        let r = Sub(x, y, 0b0, sz);
        x
    }
}

/** The operation number of a register-pair opcode's high bits: 0x80 ADD,
   0x90 ADC, 0xA0 SUB, 0xB0 SBC, 0xC0 AND, 0xD0 XOR, 0xE0 OR, 0xF0 CP. */

val PairOp : bits(3) -> bits(3)

function PairOp (h) = h

/** Shifts and rotates by n (1 to 16; 0 is 16): RLC RRC RL RR SLA SRA SLL
   SRL by their operation number, with the flags. */

val ShiftBy : (bits(3), bits(32), bits(5), int) -> bits(32)

function ShiftBy (op, x, n, sz) = {
    let w : int = 8 * sz;
    let x64 : bits(64) = ZeroExtend(Trunc(x, sz), 64);
    let k : int = unsigned(n);
    let (r, c) : (bits(64), bits(1)) = match op {
        0b000 => {
            let m : int = if sz == 1 then unsigned(n[2 .. 0]) else if sz == 2 then unsigned(n[3 .. 0]) else k;
            let v = sail_shiftleft(x64, m) | sail_shiftright(x64, w - m);
            (v, [v[0]])
        },
        0b001 => {
            let m : int = if sz == 1 then unsigned(n[2 .. 0]) else if sz == 2 then unsigned(n[3 .. 0]) else k;
            let v = sail_shiftright(x64, m) | sail_shiftleft(x64, w - m);
            let t = Trunc(v[31 .. 0], sz);
            (ZeroExtend(t, 64), Msb(t, sz))
        },
        0b010 => {
            let m : int = if sz == 1 & k >= 9 then k - 9 else k;
            let v = x64 | sail_shiftleft(ZeroExtend(CF, 64), w);
            let u = sail_shiftleft(v, m) | sail_shiftright(v, w + 1 - m);
            let s = sail_shiftright(u, w);
            (u, [s[0]])
        },
        0b011 => {
            let m : int = if sz == 1 & k >= 9 then k - 9 else k;
            let v = x64 | sail_shiftleft(ZeroExtend(CF, 64), w);
            let u = sail_shiftright(v, m) | sail_shiftleft(v, w + 1 - m);
            let s = sail_shiftright(u, w);
            (u, [s[0]])
        },
        0b101 => {
            let s64 : bits(64) = SignExtend(SExt(x, sz), 64);
            let v = sail_arith_shiftright(s64, k);
            let t = sail_arith_shiftright(s64, k - 1);
            (v, [t[0]])
        },
        0b111 => {
            let v = sail_shiftright(x64, k);
            let t = sail_shiftright(x64, k - 1);
            (v, [t[0]])
        },
        _ => {
            let v = sail_shiftleft(x64, k);
            let t = sail_shiftright(v, w);
            (v, [t[0]])
        }
    };
    let res = Trunc(r[31 .. 0], sz);
    CF = c;
    NF = 0b0;
    HF = 0b0;
    ParityV(res, sz);
    SetSZ(res, sz);
    res
}

/** The count of a shift: the low four bits, 0 meaning 16. */

val Count : bits(8) -> bits(5)

function Count (a) = if a[3 .. 0] == 0x0 then 0b10000 else 0b0 @ a[3 .. 0]

/** A shift's clock: base plus 2 for every four of its count. */

val ShiftDone : (bits(5), int) -> unit

function ShiftDone (n, base) = {
    if n == 0b10000 then {
        Spend(base + 8);
        Done()
    } else if n[3 .. 2] == 0b11 then {
        Spend(base + 6);
        Done()
    } else if n[3 .. 2] == 0b10 then {
        Spend(base + 4);
        Done()
    } else if n[3 .. 2] == 0b01 then {
        Spend(base + 2);
        Done()
    } else {
        Spend(base);
        Done()
    }
}

/** Bit b of x, and x with bit b set to v. */

val BitOf : (bits(32), bits(5)) -> bits(1)

function BitOf (x, b) = {
    let s = sail_shiftright(x, unsigned(b));
    [s[0]]
}

val WithBit : (bits(32), bits(5), bits(1)) -> bits(32)

function WithBit (x, b, v) = {
    let m = sail_shiftleft(0x00000001, unsigned(b));
    if v == 0b1 then x | m else x & not_vec(m)
}

/** The bit number of a bit operation on a value of size sz. */

val BitNum : (bits(8), int) -> bits(5)

function BitNum (b, sz) = {
    if sz == 1 then 0b00 @ b[2 .. 0]
    else if sz == 2 then 0b0 @ b[3 .. 0]
    else b[4 .. 0]
}

/** Multiply and divide: x of size sz times y into twice the size; a
   dividend of twice the size by a divisor of size sz into the quotient
   (low half) and the remainder (high half). */

val Mul : (bits(32), bits(32), int, bool) -> bits(32)

function Mul (x, y, sz, s) = {
    if s then mult_bits(SExt(x, sz), SExt(y, sz)) else mult_bits(Trunc(x, sz), Trunc(y, sz))
}

val Div : (bits(32), bits(32), int, bool) -> bits(32)

function Div (x, y, sz, s) = {
    let w : int = 8 * sz;
    let d = Trunc(y, sz);
    let zero : bool = d == 0x00000000;
    let one : bits(32) = if zero then 0x00000001 else d;
    if s then {
        let xs : int = signed(SExt(x, 2 * sz));
        let ys : int = signed(SExt(one, sz));
        let q : int = tdiv_int(xs, ys);
        let r : int = tmod_int(xs, ys);
        let qb : bits(64) = get_slice_int(64, q, 0);
        let rb : bits(64) = get_slice_int(64, r, 0);
        let hi = sail_arith_shiftright(SignExtend(Trunc(x, 2 * sz), 64), w);
        let qs : bits(32) = if zero then Trunc(not_vec(hi[31 .. 0]), sz) else Trunc(qb[31 .. 0], sz);
        let rs : bits(32) = if zero then Trunc(x, sz) else Trunc(rb[31 .. 0], sz);
        let fits : bool = SExt(qb[31 .. 0], sz) == qb[31 .. 0] & (qb[63 .. 32] == sail_ones(32) | qb[63 .. 32] == sail_zeros(32));
        VF = Bit(zero | not_bool(fits));
        Trunc(sail_shiftleft(rs, w) | qs, 2 * sz)
    } else {
        let xu : int = unsigned(Trunc(x, 2 * sz));
        let yu : int = unsigned(Trunc(one, sz));
        let q : int = tdiv_int(xu, yu);
        let r : int = tmod_int(xu, yu);
        let qb : bits(64) = get_slice_int(64, q, 0);
        let rb : bits(64) = get_slice_int(64, r, 0);
        let hi = sail_shiftright(ZeroExtend(Trunc(x, 2 * sz), 64), w);
        let qs : bits(32) = if zero then Trunc(not_vec(hi[31 .. 0]), sz) else Trunc(qb[31 .. 0], sz);
        let rs : bits(32) = if zero then Trunc(x, sz) else Trunc(rb[31 .. 0], sz);
        let fits : bool = Trunc(qb[31 .. 0], sz) == qb[31 .. 0];
        VF = Bit(zero | not_bool(fits));
        Trunc(sail_shiftleft(rs, w) | qs, 2 * sz)
    }
}

/** Decimal adjust of a byte. */

val Daa : bits(32) -> bits(32)

function Daa (x) = {
    let input = x[7 .. 0];
    var v : bits(8) = input;
    if CF == 0b1 | unsigned(v) > 153 then {
        v = if NF == 0b1 then v - 0x60 else v + 0x60
    };
    if HF == 0b1 | unsigned(v[3 .. 0]) > 9 then {
        v = if NF == 0b1 then v - 0x06 else v + 0x06
    };
    if NF == 0b0 then {
        if unsigned(v) < unsigned(input) then CF = 0b1
    } else {
        if unsigned(v) > unsigned(input) then CF = 0b1
    };
    VF = Parity8(v);
    HF = [xor_vec(v, input)[4]];
    ZF = Bit(v == 0x00);
    SF = [v[7]];
    ZeroExtend(v, 32)
}

/** Control transfers. */

val Jump : (bits(32), BranchType) -> unit

function Jump (t, k) = BranchTo(t[23 .. 0], k)

/** An interrupt or SWI: PC (ret) and SR pushed, PC from the vector table
   at 0xFFFF00, INTNEST counted up. */

val Interrupt : (bits(8), bits(24)) -> unit

function Interrupt (vector, ret) = {
    REP = 0b0;
    Spend(34);
    Push(ZeroExtend(ret, 32), 4);
    Push(SR_read(), 2);
    let t = Rd(0x00FFFF00 | ZeroExtend(vector, 32), 4);
    INTNEST = INTNEST + 0x0001;
    Jump(t, BranchType_CALL);
    Done()
}

/** The addressing modes of the memory pages, from the prefix byte p:
   (r32) and (r32+d8) by the 3-bit register, (n8), (n16), (n24), the
   register-code forms of 0xC3 (r, r+d16, r+r8, r+r16; the destination
   page also has LDAR's PC+d16), predecrement and postincrement. The
   clocks are the ones ares charges for the mode. */

val MemMode : bits(8) -> unit

function MemMode (p) = {
    if p[7 .. 6] == 0b10 then {
        if [p[3]] == 0b0 then EA = R32(p[2 .. 0])
        else {
            let d = Imm8();
            EA = R32(p[2 .. 0]) + SignExtend(d, 32);
            Spend(2)
        }
    } else {
        match p[2 .. 0] {
            0b000 => {
                EA = ZeroExtend(Imm8(), 32);
                Spend(2)
            },
            0b001 => {
                EA = ZeroExtend(Imm16(), 32);
                Spend(4)
            },
            0b010 => {
                EA = ZeroExtend(Imm24(), 32);
                Spend(6)
            },
            0b011 => {
                let c = Imm8();
                if c[1 .. 0] == 0b00 then {
                    EA = Code32(c);
                    Spend(2)
                } else if c[1 .. 0] == 0b01 then {
                    let d = Imm16();
                    EA = Code32(c) + SignExtend(d, 32);
                    Spend(6)
                } else if c == 0x03 then {
                    let r = Imm8();
                    let x = Imm8();
                    EA = Code32(r) + SignExtend(CodeRead(x, 1)[7 .. 0], 32);
                    Spend(6)
                } else if c == 0x07 then {
                    let r = Imm8();
                    let x = Imm8();
                    EA = Code32(r) + SignExtend(CodeRead(x, 2)[15 .. 0], 32);
                    Spend(6)
                } else if c == 0x13 & p == 0xF3 then {
                    let d = Imm16();
                    EA = ZeroExtend(FetchAddr, 32) + SignExtend(d, 32);
                    Ldar = 0b1
                } else Undefined()
            },
            0b100 => {
                let c = Imm8();
                Spend(2);
                let v = Code32(c);
                let n : bits(32) = match c[1 .. 0] {
                    0b00 => v - 0x00000001,
                    0b01 => v - 0x00000002,
                    0b10 => v - 0x00000004,
                    _ => {
                        Undefined();
                        v
                    }
                };
                Code32_write(c, n);
                EA = n
            },
            0b101 => {
                let c = Imm8();
                Spend(2);
                let v = Code32(c);
                let n : bits(32) = match c[1 .. 0] {
                    0b00 => v + 0x00000001,
                    0b01 => v + 0x00000002,
                    0b10 => v + 0x00000004,
                    _ => {
                        Undefined();
                        v
                    }
                };
                Code32_write(c, n);
                EA = v
            },
            _ => Undefined()
        }
    }
}

/** The register of the register pages: 0xC7 (and 0xD7, 0xE7) take a
   register code byte, 0xC8-0xCF a 3-bit register. */

val RegMode : bits(8) -> unit

function RegMode (p) = {
    if p[3 .. 0] == 0x7 then {
        RCode = Imm8();
        Spend(2)
    } else RCode = R3Code(p[2 .. 0], SizeOf())
}

/** The start of every instruction: the first byte, the register page's
   register, and on the prefixed pages the opcode byte after the mode
   bytes. On the memory pages the addressing mode is its own template
   (__DecodeMode), run first: ModeEA, ModeClk, ModeNext and ModeLdar give
   what it left (EA, its clocks, the address after its bytes, LDAR). */

val Begin : unit -> unit

function Begin () = {
    Clk = 0x0000;
    Ldar = 0b0;
    let p = MemFetch(PC, 0);
    Pre = p;
    FetchAddr = PC + 0x000001;
    match Page {
        0b0000 => (),
        0b0100 => RegMode(p),
        0b0101 => RegMode(p),
        0b0110 => RegMode(p),
        _ => {
            EA = ModeEA();
            Clk = ModeClk();
            FetchAddr = ModeNext();
            Ldar = ModeLdar()
        }
    };
    if Page != 0b0000 then {
        let op = Imm8();
        ()
    }
}

/** The addressing mode of a memory page's first byte p, as a template of
   its own. */

val ModeOf : bits(8) -> unit

function ModeOf (p) = {
    Clk = 0x0000;
    Ldar = 0b0;
    let b = MemFetch(PC, 0);
    FetchAddr = PC + 0x000001;
    MemMode(p);
    ModeSet(EA, Clk, FetchAddr, Ldar)
}

val __DecodeMode : bits(8) -> unit

scattered function __DecodeMode

function clause __DecodeMode (0b10 @ x : bits(6)) = ModeOf(0b10 @ x)

function clause __DecodeMode (0b11 @ x : bits(6)) = ModeOf(0b11 @ x)

end __DecodeMode

/** The base page. */

function execute_NOP () -> unit = {
    Spend(4);
    Done()
}

function execute_PUSH_SR () -> unit = {
    Spend(4);
    Push(SR_read(), 2);
    Done()
}

function execute_POP_SR () -> unit = {
    Spend(6);
    SR_write(Pop(2));
    Done()
}

function execute_HALT () -> unit = {
    Spend(12);
    Done();
    TLCS_Halt()
}

function execute_EI () -> unit = {
    let n = Imm8();
    Spend(6);
    if n[2 .. 0] == 0b111 then Spend(2);
    IFF = n[2 .. 0];
    Done()
}

function execute_RETI () -> unit = {
    Spend(18);
    SR_write(Pop(2));
    let t = Pop(4);
    INTNEST = INTNEST - 0x0001;
    Jump(t, BranchType_RET);
    Spend(2);
    Done()
}

function execute_LD_n_n (sz : int) -> unit = {
    let a = Imm8();
    let v = ImmSz(sz);
    Spend(if sz == 1 then 8 else 10);
    Wr(ZeroExtend(a, 32), v, sz);
    Done()
}

function execute_PUSH_n (sz : int) -> unit = {
    let v = ImmSz(sz);
    Spend(if sz == 1 then 6 else 8);
    Push(v, sz);
    Done()
}

function execute_INCF (d : bits(1)) -> unit = {
    Spend(4);
    SetRFP(if d == 0b0 then RFP + 0b01 else RFP - 0b01);
    Done()
}

function execute_RET () -> unit = {
    Spend(14);
    let t = Pop(4);
    Jump(t, BranchType_RET);
    Spend(2);
    Done()
}

function execute_RETD () -> unit = {
    let d = Imm16();
    Spend(18);
    let t = Pop(4);
    XSP = XSP + SignExtend(d, 32);
    Jump(t, BranchType_RET);
    Spend(2);
    Done()
}

function execute_SCF (op : bits(2)) -> unit = {
    Spend(4);
    match op {
        0b00 => {
            CF = 0b0;
            HF = 0b0
        },
        0b01 => {
            CF = 0b1;
            HF = 0b0
        },
        0b10 => CF = not_vec(CF),
        0b11 => CF = not_vec(ZF)
    };
    NF = 0b0;
    Done()
}

function execute_PUSH_A () -> unit = {
    Spend(4);
    Push(A_read(), 1);
    Done()
}

function execute_POP_A () -> unit = {
    Spend(6);
    A_write(Pop(1)[7 .. 0]);
    Done()
}

function execute_EX_FF () -> unit = {
    Spend(4);
    let f = F_read();
    F_write(FA_read());
    FA_write(f);
    Done()
}

function execute_LDF () -> unit = {
    let n = Imm8();
    Spend(4);
    SetRFP(n[1 .. 0]);
    Done()
}

function execute_PUSH_F () -> unit = {
    Spend(4);
    Push(ZeroExtend(F_read(), 32), 1);
    Done()
}

function execute_POP_F () -> unit = {
    Spend(6);
    F_write(Pop(1)[7 .. 0]);
    Done()
}

function execute_JP (long : bits(1)) -> unit = {
    let t : bits(24) = if long == 0b0 then ZeroExtend(Imm16(), 24) else Imm24();
    Spend(8);
    BranchTo(t, BranchType_JMP);
    Spend(2);
    Done()
}

function execute_CALL (long : bits(1)) -> unit = {
    let t : bits(24) = if long == 0b0 then ZeroExtend(Imm16(), 24) else Imm24();
    Spend(if long == 0b0 then 14 else 16);
    Push(ZeroExtend(NextPC(), 32), 4);
    BranchTo(t, BranchType_CALL);
    Spend(2);
    Done()
}

function execute_CALR () -> unit = {
    let d = Imm16();
    Spend(16);
    Push(ZeroExtend(NextPC(), 32), 4);
    BranchTo(NextPC() + SignExtend(d, 24), BranchType_CALL);
    Spend(2);
    Done()
}

function execute_LD_R_n (r : bits(3)) -> unit = {
    let v = Imm8();
    Spend(4);
    R3_write(r, 1, ZeroExtend(v, 32));
    Done()
}

function execute_PUSH_RR (r : bits(3), sz : int) -> unit = {
    Spend(if sz == 2 then 4 else 6);
    XSP = XSP - sz;
    StackWrite(XSP[23 .. 0], Trunc(R3(r, sz), sz), sz, unsigned(Clk));
    Done()
}

function execute_LD_RR_nn (r : bits(3), sz : int) -> unit = {
    let v = ImmSz(sz);
    Spend(if sz == 2 then 6 else 10);
    R3_write(r, sz, v);
    Done()
}

function execute_POP_RR (r : bits(3), sz : int) -> unit = {
    Spend(if sz == 2 then 6 else 8);
    R3_write(r, sz, StackRead(XSP[23 .. 0], sz, unsigned(Clk)));
    XSP = XSP + sz;
    Done()
}

function execute_JR (cc : bits(4), long : bits(1)) -> unit = {
    let d : bits(24) = if long == 0b0 then SignExtend(Imm8(), 24) else SignExtend(Imm16(), 24);
    Spend(4);
    if Cond(cc) then {
        Spend(4);
        BranchTo(NextPC() + d, BranchType_JMP);
        Spend(2);
        Done()
    } else Done()
}

function execute_LDX () -> unit = {
    let z0 = Imm8();
    let a = Imm8();
    let z1 = Imm8();
    let v = Imm8();
    let z2 = Imm8();
    Spend(14);
    Wr(ZeroExtend(a, 32), ZeroExtend(v, 32), 1);
    Done()
}

function execute_SWI (n : bits(3)) -> unit = Interrupt(0b000 @ n @ 0b00, NextPC())

/** The source-memory pages: the operand is the sz bytes at EA. */

function execute_S_PUSH () -> unit = {
    let sz = SizeOf();
    if sz == 4 then Undefined();
    Spend(8);
    Push(Rd(EA, sz), sz);
    Done()
}

function execute_S_RLD (right : bits(1)) -> unit = {
    if SizeOf() != 1 then Undefined();
    Spend(24);
    let a = XWA[7 .. 0];
    let m = Rd(EA, 1)[7 .. 0];
    let (na, nm) : (bits(8), bits(8)) = if right == 0b0 then
        (a[7 .. 4] @ m[7 .. 4], m[3 .. 0] @ a[3 .. 0])
    else
        (a[7 .. 4] @ m[3 .. 0], a[3 .. 0] @ m[7 .. 4]);
    A_write(na);
    Wr(EA, ZeroExtend(nm, 32), 1);
    NF = 0b0;
    VF = Parity8(na);
    HF = 0b0;
    ZF = Bit(na == 0x00);
    SF = [na[7]];
    Done()
}

/** LDI LDIR LDD LDDR: (XDE) from (XHL) with the prefix (XDE), or (XIX)
   from (XIY) with the prefix (XIX), of byte or word size; the repeat goes
   back to the instruction while BC is not zero. */

function execute_S_LDI (dn : bits(1), rep : bits(1)) -> unit = {
    let sz = SizeOf();
    if sz == 4 then Undefined();
    if Pre[7 .. 5] != 0b100 | [Pre[3]] != 0b0 | (Pre[2 .. 0] != 0b011 & Pre[2 .. 0] != 0b101) then Undefined();
    let ix : bool = Pre[2 .. 0] == 0b101;
    let dst : bits(3) = if ix then 0b100 else 0b010;
    let src : bits(3) = if ix then 0b101 else 0b011;
    if rep == 0b1 then {
        Resume(REP == 0b1);
        SpendIf(REP == 0b0, 2, unsigned(Clk));
        Spend(14)
    } else Spend(12);
    let s = R32(src);
    let d = R32(dst);
    Wr(d, Rd(s, sz), sz);
    R32_write(src, if dn == 0b1 then s - sz else s + sz);
    R32_write(dst, if dn == 0b1 then d - sz else d + sz);
    let bc = BC_read() - 0x0001;
    BC_write(bc);
    NF = 0b0;
    HF = 0b0;
    VF = Bit(bc != 0x0000);
    if rep == 0b1 then REP = Bit(bc != 0x0000);
    if rep == 0b1 & bc != 0x0000 then {
        BranchTo(PC, BranchType_JMP);
        Done()
    } else Done()
}

/** CPI CPIR CPD CPDR: A (WA) against the bytes (words) at the register
   the prefix (r32) names; the repeat goes on while BC is not zero and the
   last compare was unequal. */

function execute_S_CPI (dn : bits(1), rep : bits(1)) -> unit = {
    let sz = SizeOf();
    if sz == 4 then Undefined();
    if Pre[7 .. 5] != 0b100 | [Pre[3]] != 0b0 then Undefined();

    let r = Pre[2 .. 0];
    if rep == 0b1 then {
        Resume(REP == 0b1);
        SpendIf(REP == 0b0, if dn == 0b1 then 4 else 2, unsigned(Clk));
        Spend(14)
    } else Spend(10);
    let a = R32(r);
    let v = Rd(a, sz);
    let c = CF;
    let x = Sub(Trunc(XWA, sz), v, 0b0, sz);
    R32_write(r, if dn == 0b1 then a - sz else a + sz);
    let bc = BC_read() - 0x0001;
    BC_write(bc);
    CF = c;
    VF = Bit(bc != 0x0000);
    if rep == 0b1 then REP = Bit(bc != 0x0000 & ZF == 0b0);
    if rep == 0b1 & bc != 0x0000 & ZF == 0b0 then {
        BranchTo(PC, BranchType_JMP);
        Done()
    } else Done()

}

function execute_S_LD_nn_m () -> unit = {
    let sz = SizeOf();
    if sz == 4 then Undefined();
    let t = Imm16();
    Spend(12);
    let v = Rd(EA, sz);
    Wr(ZeroExtend(t, 32), v, sz);
    Done()
}

function execute_S_LD_R_m (r : bits(3)) -> unit = {
    let sz = SizeOf();
    Spend(if sz == 4 then 8 else 6);
    R3_write(r, sz, Rd(EA, sz));
    Done()
}

function execute_S_EX (r : bits(3)) -> unit = {
    let sz = SizeOf();
    if sz == 4 then Undefined();
    Spend(8);
    let m = Rd(EA, sz);
    let x = R3(r, sz);
    Wr(EA, x, sz);
    R3_write(r, sz, m);
    Done()
}

function execute_S_ALU_m_n (op : bits(3)) -> unit = {
    let sz = SizeOf();
    if sz == 4 then Undefined();
    let i = ImmSz(sz);
    if op == 0b111 then Spend(if sz == 1 then 8 else 10) else Spend(if sz == 1 then 10 else 12);
    let m = Rd(EA, sz);
    let r = Alu(op, m, i, sz);
    if op != 0b111 then Wr(EA, r, sz);
    Done()
}

function execute_S_MUL (op : bits(2), r : bits(3)) -> unit = {
    let sz = SizeOf();
    if sz == 4 then Undefined();
    let n : int = match op {
        0b00 => if sz == 1 then 24 else 30,
        0b01 => if sz == 1 then 20 else 26,
        0b10 => if sz == 1 then 30 else 46,
        0b11 => if sz == 1 then 36 else 52
    };
    Spend(n);
    let m = Rd(EA, sz);
    let c = Wide(R3Code(r, sz), sz);
    match op {
        0b00 => CodeWrite(c, 2 * sz, Mul(R3(r, sz), m, sz, false)),
        0b01 => CodeWrite(c, 2 * sz, Mul(R3(r, sz), m, sz, true)),
        0b10 => CodeWrite(c, 2 * sz, Div(CodeRead(c, 2 * sz), m, sz, false)),
        0b11 => CodeWrite(c, 2 * sz, Div(CodeRead(c, 2 * sz), m, sz, true))
    };
    Done()
}

function execute_S_INC (down : bits(1), n : bits(3)) -> unit = {
    let sz = SizeOf();
    if sz == 4 then Undefined();
    Spend(8);
    let k : bits(32) = if n == 0b000 then 0x00000008 else ZeroExtend(n, 32);
    let m = Rd(EA, sz);
    Wr(EA, if down == 0b1 then Dec(m, k, sz) else Inc(m, k, sz), sz);
    Done()
}

function execute_S_SHIFT (op : bits(3)) -> unit = {
    let sz = SizeOf();
    if sz == 4 then Undefined();
    Spend(8);
    let m = Rd(EA, sz);
    Wr(EA, ShiftBy(op, m, 0b00001, sz), sz);
    Done()
}

function execute_S_ALU_R_m (op : bits(3), r : bits(3)) -> unit = {
    let sz = SizeOf();
    Spend(if sz == 4 then 8 else 6);
    let m = Rd(EA, sz);
    let v = Alu(op, R3(r, sz), m, sz);
    if op != 0b111 then R3_write(r, sz, v);
    Done()
}

function execute_S_ALU_m_R (op : bits(3), r : bits(3)) -> unit = {
    let sz = SizeOf();
    if op == 0b111 then Spend(if sz == 4 then 8 else 6) else Spend(if sz == 4 then 12 else 8);
    let m = Rd(EA, sz);
    let v = Alu(op, m, R3(r, sz), sz);
    if op != 0b111 then Wr(EA, v, sz);
    Done()
}

/** The register pages: the operand is the register RCode names. */

val Rr : unit -> bits(32)

function Rr () = CodeRead(RCode, SizeOf())

val Rr_write : bits(32) -> unit

function Rr_write (v) = CodeWrite(RCode, SizeOf(), v)

function execute_R_LD_n () -> unit = {
    let sz = SizeOf();
    let v = ImmSz(sz);
    Spend(if sz == 1 then 6 else if sz == 2 then 8 else 12);
    Rr_write(v);
    Done()
}

function execute_R_PUSH () -> unit = {
    let sz = SizeOf();
    Spend(if sz == 4 then 8 else 6);
    XSP = XSP - sz;
    StackWrite(XSP[23 .. 0], Trunc(Rr(), sz), sz, unsigned(Clk));
    Done()
}

function execute_R_POP () -> unit = {
    let sz = SizeOf();
    Spend(if sz == 4 then 12 else 8);
    Rr_write(StackRead(XSP[23 .. 0], sz, unsigned(Clk)));
    XSP = XSP + sz;
    Done()
}

function execute_R_CPL () -> unit = {
    let sz = SizeOf();
    if sz == 4 then Undefined();
    Spend(4);
    Rr_write(not_vec(Rr()));
    NF = 0b1;
    HF = 0b1;
    Done()
}

function execute_R_NEG () -> unit = {
    let sz = SizeOf();
    if sz == 4 then Undefined();
    Spend(4);
    Rr_write(Sub(0x00000000, Rr(), 0b0, sz));
    Done()
}

function execute_R_MUL_n (op : bits(2)) -> unit = {
    let sz = SizeOf();
    if sz == 4 then Undefined();
    let i = ImmSz(sz);
    let n : int = match op {
        0b00 => if sz == 1 then 24 else 30,
        0b01 => if sz == 1 then 20 else 26,
        0b10 => if sz == 1 then 30 else 46,
        0b11 => if sz == 1 then 36 else 52
    };
    Spend(n);
    let c = Wide(RCode, sz);
    match op {
        0b00 => CodeWrite(c, 2 * sz, Mul(Rr(), i, sz, false)),
        0b01 => CodeWrite(c, 2 * sz, Mul(Rr(), i, sz, true)),
        0b10 => CodeWrite(c, 2 * sz, Div(CodeRead(c, 2 * sz), i, sz, false)),
        0b11 => CodeWrite(c, 2 * sz, Div(CodeRead(c, 2 * sz), i, sz, true))
    };
    Done()
}

function execute_R_LINK () -> unit = {
    if SizeOf() != 4 then Undefined();
    let d = Imm16();
    Spend(12);
    XSP = XSP - 0x00000004;
    StackWrite(XSP[23 .. 0], Rr(), 4, unsigned(Clk));
    Rr_write(XSP);
    XSP = XSP + SignExtend(d, 32);
    Done()
}

function execute_R_UNLK () -> unit = {
    if SizeOf() != 4 then Undefined();
    Spend(10);
    XSP = Rr();
    Rr_write(StackRead(XSP[23 .. 0], 4, unsigned(Clk)));
    XSP = XSP + 0x00000004;
    Done()
}

/** BS1F and BS1B: the number of the lowest (highest) set bit of a word
   into A; V when there is none. */

function execute_R_BS1 (back : bits(1)) -> unit = {
    if SizeOf() != 2 then Undefined();
    Spend(6);
    let v = Rr()[15 .. 0];
    var n : bits(8) = 0x00;
    if back == 0b0 then {
        foreach (i from 15 downto 0) {
            if [v[i]] == 0b1 then n = get_slice_int(8, i, 0)
        }
    } else {
        foreach (i from 0 to 15) {
            if [v[i]] == 0b1 then n = get_slice_int(8, i, 0)
        }
    };
    let none : bool = v == 0x0000;
    VF = Bit(none);
    if not_bool(none) then A_write(n);
    Done()
}

function execute_R_DAA () -> unit = {
    if SizeOf() != 1 then Undefined();
    Spend(8);
    Rr_write(Daa(Rr()));
    Done()
}

function execute_R_EXT (s : bits(1)) -> unit = {
    let sz = SizeOf();
    if sz == 1 then Undefined();
    Spend(6);
    let h : int = if sz == 2 then 1 else 2;
    let v = Rr();
    Rr_write(if s == 0b1 then SExt(v, h) else Trunc(v, h));
    Done()
}

function execute_R_PAA () -> unit = {
    let sz = SizeOf();
    if sz == 1 then Undefined();
    Spend(8);
    let v = Rr();
    Rr_write(v + ZeroExtend([v[0]], 32));
    Done()
}

function execute_R_MIRR () -> unit = {
    if SizeOf() != 2 then Undefined();
    Spend(6);
    let v = Rr();
    let m : bits(16) = [v[0]] @ [v[1]] @ [v[2]] @ [v[3]] @ [v[4]] @ [v[5]] @ [v[6]] @ [v[7]]
        @ [v[8]] @ [v[9]] @ [v[10]] @ [v[11]] @ [v[12]] @ [v[13]] @ [v[14]] @ [v[15]];
    Rr_write(ZeroExtend(m, 32));
    Done()
}

/** MULA: the long register gets the signed product of the words at XDE
   and XHL added; XHL moves down by 2. */

function execute_R_MULA () -> unit = {
    if SizeOf() != 2 then Undefined();
    Spend(38);
    let c = Wide(RCode, 2);
    let x = Rd(XDE, 2);
    let y = Rd(XHL, 2);
    let t = Mul(x, y, 2, true);
    let s = CodeRead(c, 4);
    let r = s + t;
    CodeWrite(c, 4, r);
    XHL = XHL - 0x00000002;
    VF = [(xor_vec(t, r) & xor_vec(s, r))[31]];
    ZF = Bit(r == 0x00000000);
    SF = [r[31]];
    Done()
}

function execute_R_DJNZ () -> unit = {
    let sz = SizeOf();
    if sz == 4 then Undefined();
    let d = Imm8();
    Spend(8);
    let v = Trunc(Rr() - 0x00000001, sz);
    Rr_write(v);
    if v != 0x00000000 then {
        Spend(2);
        BranchTo(NextPC() + SignExtend(d, 24), BranchType_JMP);
        Spend(2);
        Done()
    } else Done()
}

/** ANDCF ORCF XORCF LDCF STCF with the bit number b. */

val CarryOp : (bits(3), bits(32), bits(5)) -> bits(32)

function CarryOp (op, v, b) = {
    let x = BitOf(v, b);
    match op {
        0b000 => {
            CF = CF & x;
            v
        },
        0b001 => {
            CF = CF | x;
            v
        },
        0b010 => {
            CF = xor_vec(CF, x);
            v
        },
        0b011 => {
            CF = x;
            v
        },
        _ => WithBit(v, b, CF)
    }
}

function execute_R_CF_n (op : bits(3)) -> unit = {
    let sz = SizeOf();
    if sz == 4 then Undefined();
    let i = Imm8();
    Spend(6);
    let v = Rr();
    let skip : bool = op == 0b100 & sz == 1 & [i[3]] == 0b1;
    let r = if skip then v else CarryOp(op, v, BitNum(i, sz));
    if op == 0b100 then Rr_write(r);
    Done()
}

function execute_R_CF_A (op : bits(3)) -> unit = {
    let sz = SizeOf();
    if sz == 4 then Undefined();
    Spend(6);
    let v = Rr();
    let a = XWA[7 .. 0];
    let skip : bool = sz == 1 & [a[3]] == 0b1;
    let r = if skip then v else CarryOp(op, v, BitNum(a, sz));
    if op == 0b100 then Rr_write(r);
    Done()
}

function execute_R_LDC (to_cr : bits(1)) -> unit = {
    let sz = SizeOf();
    let c = Imm8();
    if (sz == 2 & [c[0]] == 0b1) | (sz == 4 & c[1 .. 0] != 0b00) then Undefined();

    Spend(6);
    if to_cr == 0b1 then {
        CR32_write(c, Merge(CR32(c), c[1 .. 0], sz, Rr()))
    } else {
        Rr_write(Part(CR32(c), c[1 .. 0], sz))
    };
    Done()
}

/** RES SET CHG BIT TSET #,r. */

function execute_R_BITOP (op : bits(3)) -> unit = {
    let sz = SizeOf();
    if sz == 4 then Undefined();
    let i = Imm8();
    Spend(if op == 0b100 then 8 else 6);
    let b = BitNum(i, sz);
    let v = Rr();
    match op {
        0b000 => Rr_write(WithBit(v, b, 0b0)),
        0b001 => Rr_write(WithBit(v, b, 0b1)),
        0b010 => Rr_write(xor_vec(v, sail_shiftleft(0x00000001, unsigned(b)))),
        0b011 => {
            NF = 0b0;
            HF = 0b1;
            ZF = not_vec(BitOf(v, b))
        },
        _ => {
            NF = 0b0;
            HF = 0b1;
            ZF = not_vec(BitOf(v, b));
            Rr_write(WithBit(v, b, 0b1))
        }
    };
    Done()
}

/** MINC1 MINC2 MINC4 MDEC1 MDEC2 MDEC4 on a word. */

function execute_R_MINC (down : bits(1), step : bits(2)) -> unit = {
    if SizeOf() != 2 then Undefined();
    let n = ZeroExtend(Imm16(), 32);
    Spend(if down == 0b1 then 8 else 10);
    let s : bits(32) = match step {
        0b00 => 0x00000001,
        0b01 => 0x00000002,
        _ => 0x00000004
    };
    let v = Rr();
    let r = if down == 0b0 then {
        if (v & n) == n then v - n else v + s
    } else {
        if (v & n) == 0x00000000 then v + n else v - s
    };
    Rr_write(r);
    Done()
}

function execute_R_MUL_R (op : bits(2), r : bits(3)) -> unit = {
    let sz = SizeOf();
    if sz == 4 then Undefined();
    let n : int = match op {
        0b00 => if sz == 1 then 22 else 28,
        0b01 => if sz == 1 then 18 else 24,
        0b10 => if sz == 1 then 30 else 46,
        0b11 => if sz == 1 then 36 else 52
    };
    Spend(n);
    let c = Wide(R3Code(r, sz), sz);
    let y = Rr();
    match op {
        0b00 => CodeWrite(c, 2 * sz, Mul(R3(r, sz), y, sz, false)),
        0b01 => CodeWrite(c, 2 * sz, Mul(R3(r, sz), y, sz, true)),
        0b10 => CodeWrite(c, 2 * sz, Div(CodeRead(c, 2 * sz), y, sz, false)),
        0b11 => CodeWrite(c, 2 * sz, Div(CodeRead(c, 2 * sz), y, sz, true))
    };
    Done()
}

/** INC and DEC #3,r: bytes set the flags, words and longs do not. */

function execute_R_INC (down : bits(1), n : bits(3)) -> unit = {
    let sz = SizeOf();
    Spend(4);
    let k : bits(32) = if n == 0b000 then 0x00000008 else ZeroExtend(n, 32);
    let v = Rr();
    if sz == 1 then Rr_write(if down == 0b1 then Dec(v, k, sz) else Inc(v, k, sz))
    else Rr_write(Trunc(if down == 0b1 then v - k else v + k, sz));
    Done()
}

function execute_R_SCC (cc : bits(4)) -> unit = {
    if SizeOf() == 4 then Undefined();
    Spend(4);
    Rr_write(if Cond(cc) then 0x00000001 else 0x00000000);
    Done()
}

function execute_R_ALU_R_r (op : bits(3), r : bits(3)) -> unit = {
    let sz = SizeOf();
    Spend(4);
    let v = Alu(op, R3(r, sz), Rr(), sz);
    if op != 0b111 then R3_write(r, sz, v);
    Done()
}

function execute_R_LD_R_r (r : bits(3)) -> unit = {
    let sz = SizeOf();
    Spend(4);
    R3_write(r, sz, Rr());
    Done()
}

function execute_R_LD_r_R (r : bits(3)) -> unit = {
    let sz = SizeOf();
    Spend(4);
    Rr_write(R3(r, sz));
    Done()
}

function execute_R_LD_r_3 (n : bits(3)) -> unit = {
    Spend(4);
    Rr_write(ZeroExtend(n, 32));
    Done()
}

function execute_R_EX (r : bits(3)) -> unit = {
    let sz = SizeOf();
    if sz == 4 then Undefined();
    Spend(6);
    let x = R3(r, sz);
    let y = Rr();
    R3_write(r, sz, y);
    Rr_write(x);
    Done()
}

function execute_R_ALU_n (op : bits(3)) -> unit = {
    let sz = SizeOf();
    let i = ImmSz(sz);
    Spend(if sz == 1 then 6 else if sz == 2 then 8 else 12);
    let v = Alu(op, Rr(), i, sz);
    if op != 0b111 then Rr_write(v);
    Done()
}

function execute_R_CP_3 (n : bits(3)) -> unit = {
    let sz = SizeOf();
    if sz == 4 then Undefined();
    Spend(4);
    let x = Sub(Rr(), ZeroExtend(n, 32), 0b0, sz);
    Done()
}

function execute_R_SHIFT_n (op : bits(3)) -> unit = {
    let sz = SizeOf();
    let i = Imm8();
    let n = Count(i);
    Rr_write(ShiftBy(op, Rr(), n, sz));
    ShiftDone(n, 6)
}

function execute_R_SHIFT_A (op : bits(3)) -> unit = {
    let sz = SizeOf();
    let n = Count(XWA[7 .. 0]);
    Rr_write(ShiftBy(op, Rr(), n, sz));
    ShiftDone(n, 6)
}

/** The destination-memory page: the operand is at EA. */

val NotLdar : unit -> unit

function NotLdar () = if Ldar == 0b1 then Undefined()

function execute_D_LD_n (sz : int) -> unit = {
    NotLdar();
    let v = ImmSz(sz);
    Spend(if sz == 1 then 8 else 10);
    Wr(EA, v, sz);
    Done()
}

function execute_D_POP (sz : int) -> unit = {
    NotLdar();
    Spend(10);
    let v = Pop(sz);
    Wr(EA, v, sz);
    Done()
}

function execute_D_LD_nn (sz : int) -> unit = {
    NotLdar();
    let a = Imm16();
    Spend(12);
    let v = Rd(ZeroExtend(a, 32), sz);
    Wr(EA, v, sz);
    Done()
}

function execute_D_LDA (r : bits(3), sz : int) -> unit = {
    Spend(if Ldar == 0b1 then 14 else 8);
    R3_write(r, sz, Trunc(EA, sz));
    Done()
}

function execute_D_CF_A (op : bits(3)) -> unit = {
    NotLdar();
    Spend(if op == 0b100 then 12 else 10);
    let v = Rd(EA, 1);
    let a = XWA[7 .. 0];
    let skip : bool = [a[3]] == 0b1;
    let r = if skip then v else CarryOp(op, v, 0b00 @ a[2 .. 0]);
    if op == 0b100 then Wr(EA, r, 1);
    Done()


}

function execute_D_LD_m_R (r : bits(3), sz : int) -> unit = {
    NotLdar();
    Spend(if sz == 4 then 8 else 6);
    Wr(EA, R3(r, sz), sz);
    Done()
}

function execute_D_CF_n (op : bits(3), b : bits(3)) -> unit = {
    NotLdar();
    Spend(10);
    let v = Rd(EA, 1);
    let r = CarryOp(op, v, 0b00 @ b);
    if op == 0b100 then Wr(EA, r, 1);
    Done()
}

function execute_D_BITOP (op : bits(3), b : bits(3)) -> unit = {
    NotLdar();
    Spend(10);
    let n = 0b00 @ b;
    let v = Rd(EA, 1);
    match op {
        0b101 => {
            NF = 0b0;
            HF = 0b1;
            ZF = not_vec(BitOf(v, n));
            Wr(EA, WithBit(v, n, 0b1), 1)
        },
        0b110 => Wr(EA, WithBit(v, n, 0b0), 1),
        0b111 => Wr(EA, WithBit(v, n, 0b1), 1),
        _ => ()
    };
    Done()
}

function execute_D_CHG (b : bits(3)) -> unit = {
    NotLdar();
    Spend(10);
    let v = Rd(EA, 1);
    Wr(EA, xor_vec(v, sail_shiftleft(0x00000001, unsigned(b))), 1);
    Done()
}

function execute_D_BIT (b : bits(3)) -> unit = {
    NotLdar();
    Spend(10);
    let v = Rd(EA, 1);
    NF = 0b0;
    HF = 0b1;
    ZF = not_vec(BitOf(v, 0b00 @ b));
    Done()
}

function execute_D_JP (cc : bits(4)) -> unit = {
    NotLdar();
    Spend(8);
    if Cond(cc) then {
        Spend(4);
        Jump(EA, BranchType_JMP);
        Spend(2);
        Done()
    } else Done()
}

/** CALL cc and RET cc: the taken path pushes or pops, so a condition that
   is not always true lifts as two blocks (Decide). */

val CallTaken : unit -> unit

function CallTaken () = {
    Spend(20);
    Push(ZeroExtend(NextPC(), 32), 4);
    Jump(EA, BranchType_CALL);
    Spend(2);
    Done()
}

function execute_D_CALL (cc : bits(4)) -> unit = {
    NotLdar();
    if cc == 0b1000 then CallTaken()
    else if cc == 0b0000 then {
        Spend(8);
        Done()
    } else if Decide(Cond(cc)) then CallTaken()
    else {
        Spend(8);
        Done()
    }
}

val RetTaken : unit -> unit

function RetTaken () = {
    Spend(20);
    let t = Pop(4);
    Jump(t, BranchType_RET);
    Spend(2);
    Done()
}

function execute_D_RET (cc : bits(4)) -> unit = {
    NotLdar();
    if cc == 0b1000 then RetTaken()
    else if cc == 0b0000 then {
        Spend(8);
        Done()
    } else if Decide(Cond(cc)) then RetTaken()
    else {
        Spend(8);
        Done()
    }
}

/** The decode functions. */

val __DecodeBase : bits(8) -> unit

scattered function __DecodeBase

val __DecodeSrc : bits(8) -> unit

scattered function __DecodeSrc

val __DecodeReg : bits(8) -> unit

scattered function __DecodeReg

val __DecodeDst : bits(8) -> unit

scattered function __DecodeDst

function clause __DecodeBase (0x00) = execute_NOP()

function clause __DecodeBase (0x02) = execute_PUSH_SR()

function clause __DecodeBase (0x03) = execute_POP_SR()

function clause __DecodeBase (0x05) = execute_HALT()

function clause __DecodeBase (0x06) = execute_EI()

function clause __DecodeBase (0x07) = execute_RETI()

function clause __DecodeBase (0x08) = execute_LD_n_n(1)

function clause __DecodeBase (0x09) = execute_PUSH_n(1)

function clause __DecodeBase (0x0A) = execute_LD_n_n(2)

function clause __DecodeBase (0x0B) = execute_PUSH_n(2)

function clause __DecodeBase (0b0000110 @ d : bits(1)) = execute_INCF(d)

function clause __DecodeBase (0x0E) = execute_RET()

function clause __DecodeBase (0x0F) = execute_RETD()

function clause __DecodeBase (0b000100 @ op : bits(2)) = execute_SCF(op)

function clause __DecodeBase (0x14) = execute_PUSH_A()

function clause __DecodeBase (0x15) = execute_POP_A()

function clause __DecodeBase (0x16) = execute_EX_FF()

function clause __DecodeBase (0x17) = execute_LDF()

function clause __DecodeBase (0x18) = execute_PUSH_F()

function clause __DecodeBase (0x19) = execute_POP_F()

function clause __DecodeBase (0b0001101 @ l : bits(1)) = execute_JP(l)

function clause __DecodeBase (0b0001110 @ l : bits(1)) = execute_CALL(l)

function clause __DecodeBase (0x1E) = execute_CALR()

function clause __DecodeBase (0b00100 @ r : bits(3)) = execute_LD_R_n(r)

function clause __DecodeBase (0b00101 @ r : bits(3)) = execute_PUSH_RR(r, 2)

function clause __DecodeBase (0b00110 @ r : bits(3)) = execute_LD_RR_nn(r, 2)

function clause __DecodeBase (0b00111 @ r : bits(3)) = execute_PUSH_RR(r, 4)

function clause __DecodeBase (0b01000 @ r : bits(3)) = execute_LD_RR_nn(r, 4)

function clause __DecodeBase (0b01001 @ r : bits(3)) = execute_POP_RR(r, 2)

function clause __DecodeBase (0b01011 @ r : bits(3)) = execute_POP_RR(r, 4)

function clause __DecodeBase (0b0110 @ cc : bits(4)) = execute_JR(cc, 0b0)

function clause __DecodeBase (0b0111 @ cc : bits(4)) = execute_JR(cc, 0b1)

function clause __DecodeBase (0xF7) = execute_LDX()

function clause __DecodeBase (0b11111 @ n : bits(3)) = execute_SWI(n)

function clause __DecodeSrc (0x04) = execute_S_PUSH()

function clause __DecodeSrc (0b0000011 @ r : bits(1)) = execute_S_RLD(r)

function clause __DecodeSrc (0b000100 @ dn : bits(1) @ rep : bits(1)) = execute_S_LDI(dn, rep)

function clause __DecodeSrc (0b000101 @ dn : bits(1) @ rep : bits(1)) = execute_S_CPI(dn, rep)

function clause __DecodeSrc (0x19) = execute_S_LD_nn_m()

function clause __DecodeSrc (0b00100 @ r : bits(3)) = execute_S_LD_R_m(r)

function clause __DecodeSrc (0b00110 @ r : bits(3)) = execute_S_EX(r)

function clause __DecodeSrc (0b00111 @ op : bits(3)) = execute_S_ALU_m_n(op)

function clause __DecodeSrc (0b010 @ op : bits(2) @ r : bits(3)) = execute_S_MUL(op, r)

function clause __DecodeSrc (0b01100 @ n : bits(3)) = execute_S_INC(0b0, n)

function clause __DecodeSrc (0b01101 @ n : bits(3)) = execute_S_INC(0b1, n)

function clause __DecodeSrc (0b01111 @ op : bits(3)) = execute_S_SHIFT(op)

function clause __DecodeSrc (0b1 @ op : bits(3) @ 0b0 @ r : bits(3)) = execute_S_ALU_R_m(op, r)

function clause __DecodeSrc (0b1 @ op : bits(3) @ 0b1 @ r : bits(3)) = execute_S_ALU_m_R(op, r)

function clause __DecodeReg (0x03) = execute_R_LD_n()

function clause __DecodeReg (0x04) = execute_R_PUSH()

function clause __DecodeReg (0x05) = execute_R_POP()

function clause __DecodeReg (0x06) = execute_R_CPL()

function clause __DecodeReg (0x07) = execute_R_NEG()

function clause __DecodeReg (0b000010 @ op : bits(2)) = execute_R_MUL_n(op)

function clause __DecodeReg (0x0C) = execute_R_LINK()

function clause __DecodeReg (0x0D) = execute_R_UNLK()

function clause __DecodeReg (0b0000111 @ b : bits(1)) = execute_R_BS1(b)

function clause __DecodeReg (0x10) = execute_R_DAA()

function clause __DecodeReg (0b0001001 @ s : bits(1)) = execute_R_EXT(s)

function clause __DecodeReg (0x14) = execute_R_PAA()

function clause __DecodeReg (0x16) = execute_R_MIRR()

function clause __DecodeReg (0x19) = execute_R_MULA()

function clause __DecodeReg (0x1C) = execute_R_DJNZ()

function clause __DecodeReg (0x20) = execute_R_CF_n(0b000)

function clause __DecodeReg (0x21) = execute_R_CF_n(0b001)

function clause __DecodeReg (0x22) = execute_R_CF_n(0b010)

function clause __DecodeReg (0x23) = execute_R_CF_n(0b011)

function clause __DecodeReg (0x24) = execute_R_CF_n(0b100)

function clause __DecodeReg (0x28) = execute_R_CF_A(0b000)

function clause __DecodeReg (0x29) = execute_R_CF_A(0b001)

function clause __DecodeReg (0x2A) = execute_R_CF_A(0b010)

function clause __DecodeReg (0x2B) = execute_R_CF_A(0b011)

function clause __DecodeReg (0x2C) = execute_R_CF_A(0b100)

function clause __DecodeReg (0x2E) = execute_R_LDC(0b1)

function clause __DecodeReg (0x2F) = execute_R_LDC(0b0)

function clause __DecodeReg (0x30) = execute_R_BITOP(0b000)

function clause __DecodeReg (0x31) = execute_R_BITOP(0b001)

function clause __DecodeReg (0x32) = execute_R_BITOP(0b010)

function clause __DecodeReg (0x33) = execute_R_BITOP(0b011)

function clause __DecodeReg (0x34) = execute_R_BITOP(0b100)

function clause __DecodeReg (0b001110 @ s : bits(2)) = if s == 0b11 then Undefined() else execute_R_MINC(0b0, s)

function clause __DecodeReg (0b001111 @ s : bits(2)) = if s == 0b11 then Undefined() else execute_R_MINC(0b1, s)

function clause __DecodeReg (0b010 @ op : bits(2) @ r : bits(3)) = execute_R_MUL_R(op, r)

function clause __DecodeReg (0b01100 @ n : bits(3)) = execute_R_INC(0b0, n)

function clause __DecodeReg (0b01101 @ n : bits(3)) = execute_R_INC(0b1, n)

function clause __DecodeReg (0b0111 @ cc : bits(4)) = execute_R_SCC(cc)

function clause __DecodeReg (0b10001 @ r : bits(3)) = execute_R_LD_R_r(r)

function clause __DecodeReg (0b10011 @ r : bits(3)) = execute_R_LD_r_R(r)

function clause __DecodeReg (0b10101 @ n : bits(3)) = execute_R_LD_r_3(n)

function clause __DecodeReg (0b10111 @ r : bits(3)) = execute_R_EX(r)

function clause __DecodeReg (0b11001 @ op : bits(3)) = execute_R_ALU_n(op)

function clause __DecodeReg (0b11011 @ n : bits(3)) = execute_R_CP_3(n)

function clause __DecodeReg (0b11101 @ op : bits(3)) = execute_R_SHIFT_n(op)

function clause __DecodeReg (0b11111 @ op : bits(3)) = execute_R_SHIFT_A(op)

function clause __DecodeReg (0b1 @ op : bits(3) @ 0b0 @ r : bits(3)) = execute_R_ALU_R_r(op, r)

function clause __DecodeDst (0x00) = execute_D_LD_n(1)

function clause __DecodeDst (0x02) = execute_D_LD_n(2)

function clause __DecodeDst (0x04) = execute_D_POP(1)

function clause __DecodeDst (0x06) = execute_D_POP(2)

function clause __DecodeDst (0x14) = execute_D_LD_nn(1)

function clause __DecodeDst (0x16) = execute_D_LD_nn(2)

function clause __DecodeDst (0b00100 @ r : bits(3)) = execute_D_LDA(r, 2)

function clause __DecodeDst (0x28) = execute_D_CF_A(0b000)

function clause __DecodeDst (0x29) = execute_D_CF_A(0b001)

function clause __DecodeDst (0x2A) = execute_D_CF_A(0b010)

function clause __DecodeDst (0x2B) = execute_D_CF_A(0b011)

function clause __DecodeDst (0x2C) = execute_D_CF_A(0b100)

function clause __DecodeDst (0b00110 @ r : bits(3)) = execute_D_LDA(r, 4)

function clause __DecodeDst (0b01000 @ r : bits(3)) = execute_D_LD_m_R(r, 1)

function clause __DecodeDst (0b01010 @ r : bits(3)) = execute_D_LD_m_R(r, 2)

function clause __DecodeDst (0b01100 @ r : bits(3)) = execute_D_LD_m_R(r, 4)

function clause __DecodeDst (0b10000 @ b : bits(3)) = execute_D_CF_n(0b000, b)

function clause __DecodeDst (0b10001 @ b : bits(3)) = execute_D_CF_n(0b001, b)

function clause __DecodeDst (0b10010 @ b : bits(3)) = execute_D_CF_n(0b010, b)

function clause __DecodeDst (0b10011 @ b : bits(3)) = execute_D_CF_n(0b011, b)

function clause __DecodeDst (0b10100 @ b : bits(3)) = execute_D_CF_n(0b100, b)

function clause __DecodeDst (0b10101 @ b : bits(3)) = execute_D_BITOP(0b101, b)

function clause __DecodeDst (0b10110 @ b : bits(3)) = execute_D_BITOP(0b110, b)

function clause __DecodeDst (0b10111 @ b : bits(3)) = execute_D_BITOP(0b111, b)

function clause __DecodeDst (0b11000 @ b : bits(3)) = execute_D_CHG(b)

function clause __DecodeDst (0b11001 @ b : bits(3)) = execute_D_BIT(b)

function clause __DecodeDst (0b1101 @ cc : bits(4)) = execute_D_JP(cc)

function clause __DecodeDst (0b1110 @ cc : bits(4)) = execute_D_CALL(cc)

function clause __DecodeDst (0b1111 @ cc : bits(4)) = execute_D_RET(cc)

end __DecodeBase

end __DecodeSrc

end __DecodeReg

end __DecodeDst

/** Interrupt entry n: the vector 4n, returning to the address in PC (the
   runtime stores it first). The runtime sets IFF to the level it
   accepts. */

val __Accept : bits(6) -> unit

scattered function __Accept

function clause __Accept (0b0 @ n : bits(5)) = Interrupt(0b0 @ n @ 0b00, PC)

function clause __Accept (0b1 @ n : bits(5)) = Interrupt(0b1 @ n @ 0b00, PC)

end __Accept

/** One instruction: the page is chosen by the first byte. */

val PageOf : bits(8) -> bits(4)

function PageOf (b) = {
    if unsigned(b) < 0x80 | unsigned(b) >= 0xF7 then 0b0000
    else if b[7 .. 4] == 0xB | b[7 .. 4] == 0xF then 0b0111
    else if b[7 .. 4] == 0xC | b[7 .. 4] == 0xD | b[7 .. 4] == 0xE then {
        let s : bits(2) = if b[7 .. 4] == 0xC then 0b00 else if b[7 .. 4] == 0xD then 0b01 else 0b10;
        if [b[3]] == 0b1 | b[2 .. 0] == 0b111 then 0b01 @ s else 0b00 @ (s + 0b01)
    } else 0b00 @ (b[5 .. 4] + 0b01)
}

val Step : unit -> unit

function Step () = {
    Page = PageOf(MemFetch(PC, 0));
    Begin();
    match Page {
        0b0000 => __DecodeBase(MemFetch(PC, 0)),
        0b0111 => __DecodeDst(MemFetch(FetchAddr - 0x000001, 0)),
        0b0100 => __DecodeReg(MemFetch(FetchAddr - 0x000001, 0)),
        0b0101 => __DecodeReg(MemFetch(FetchAddr - 0x000001, 0)),
        0b0110 => __DecodeReg(MemFetch(FetchAddr - 0x000001, 0)),
        _ => __DecodeSrc(MemFetch(FetchAddr - 0x000001, 0))
    }
}

/*!
Notice for the parts ported from ares (component/processor/tlcs900h):

Copyright (c) 2004-2025 ares team, Near et al

Permission to use, copy, modify, and/or distribute this software for any
purpose with or without fee is hereby granted, provided that the above
copyright notice and this permission notice appear in all copies.

THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR
IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
*/
