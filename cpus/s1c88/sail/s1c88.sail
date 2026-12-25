/*!
The Epson S1C88 instruction set (MODEL3, maximum mode, the core of the
Pokemon Mini): the base page, the 0xCE page and the 0xCF page, and the
exception entries. Part of relift, MIT licensed.

The semantics, the flag rules and the bus cycle counts follow the Epson
"S1C88 Core CPU Manual"; where it leaves a value open they follow the
minx core of MAME (src/devices/cpu/minx, BSD-3-Clause, Copyright Wilbert
Pol; see the notice at the end of this file), from which the opcode map
and the operand order are ported. The places where the two disagree are
listed in cpus/s1c88/README.md; this model follows the manual there.

State: BA (B high, A low), HL (H high, L low), IX, IY, SP, the page
registers BR (the high byte of an 8-bit absolute address), EP (HL and
absolute addresses), XP (IX), YP (IY), the code bank registers NB (the
bank a branch selects) and CB (the bank 0x8000-0xFFFF shows), the flags of
SC (Z C V N, D decimal, U unpack, I0 and I1 the interrupt level), CC (the
customize condition flags F0 to F3 from the peripheral circuit) and, for
the exception entries only, LVL (the interrupt level the entry sets, 0 for
none). The stack is page 0. PC is the logical address of
the instruction (in an exception entry, the address it returns to, which
the runtime stores first); logical 0x0000-0x7FFF is bank 0, 0x8000-0xFFFF the bank
CB selects.

An instruction is Begin() and then one clause of its page's decode
function; the generator runs both, as Step does. Page says which page the
template is for (0 base, 1 the 0xCE page, 2 the 0xCF page, 3 an exception
entry); it, FetchAddr (the logical address of the next instruction byte)
and Clk (the clocks so far) are lift-time values of the model, not guest
state.

Clocks are oscillator clocks, four to a bus cycle of the manual (MAME's
unit). Every bus access is a cut call at the clock its cycle starts:
MemFetch for instruction bytes, MemRead and MemWrite for data, one byte
each. The bytes of an instruction are fetched first, one cycle each, then
its data reads, then its writes; the rest of the manual's count comes
after the last access. Cycles gives the instruction's total. BranchTo is a
control transfer to a logical address (the lifter maps it to the bank CB
holds then); an instruction without one goes on to the next. Decide marks
the condition of a conditional call or of DIV's zero divide, whose taken
path has bus accesses. S1C88_Halt and S1C88_Sleep are HALT and SLP, for
the per-CPU layer.
*/

default Order dec

$include <prelude.sail>

union exception = {
    Error_Undefined : unit
}

register BA : bits(16)
register HL : bits(16)
register IX : bits(16)
register IY : bits(16)
register SP : bits(16)
register BR : bits(8)
register EP : bits(8)
register XP : bits(8)
register YP : bits(8)
register NB : bits(8)
register CB : bits(8)
register FZ : bits(1)
register FC : bits(1)
register FV : bits(1)
register FN : bits(1)
register FD : bits(1)
register FU : bits(1)
register FI0 : bits(1)
register FI1 : bits(1)
register CC : bits(4)
register LVL : bits(2)
register PC : bits(16)

/** Lift-time values of the model. */
register Page : bits(2)
register FetchAddr : bits(16)
register Clk : bits(16)

enum BranchType = {BranchType_JMP, BranchType_CALL, BranchType_RET}

val MemFetch : (bits(16), int) -> bits(8)

val MemRead : (bits(24), int) -> bits(8)

val MemWrite : (bits(24), bits(8), int) -> unit

val Cycles : int -> unit

val BranchTo : (bits(16), BranchType) -> unit

val Decide : bool -> bool

val S1C88_Halt : unit -> unit

val S1C88_Sleep : unit -> unit

val mult_bits = pure "mult_bits" : forall 'n. (bits('n), bits('n)) -> bits('n)

val ZeroExtend : forall 'n 'm, 'm >= 'n. (bits('n), int('m)) -> bits('m)

function ZeroExtend (x, m) = sail_zero_extend(x, m)

val SignExtend : forall 'n 'm, 'm >= 'n. (bits('n), int('m)) -> bits('m)

function SignExtend (x, m) = sail_sign_extend(x, m)

val Bit : bool -> bits(1)

function Bit (b) = if b then 0b1 else 0b0

val Undefined : unit -> unit

function Undefined () = throw(Error_Undefined())

/** The clock: Done(n) ends an instruction of n bus cycles. */

val Done : int -> unit

function Done (n) = Cycles(4 * n)

/** Instruction bytes, one bus cycle each. */

val Imm8 : unit -> bits(8)

function Imm8 () = {
    let v = MemFetch(FetchAddr, unsigned(Clk));
    FetchAddr = FetchAddr + 0x0001;
    Clk = Clk + 4;
    v
}

val Imm16 : unit -> bits(16)

function Imm16 () = {
    let lo = Imm8();
    let hi = Imm8();
    hi @ lo
}

/** The logical address of the next instruction. */

val NextPC : unit -> bits(16)

function NextPC () = FetchAddr

/** Data memory, one bus cycle a byte; a word is low byte first. */

val Rd8 : bits(24) -> bits(8)

function Rd8 (a) = {
    let v = MemRead(a, unsigned(Clk));
    Clk = Clk + 4;
    v
}

val Wr8 : (bits(24), bits(8)) -> unit

function Wr8 (a, v) = {
    MemWrite(a, v, unsigned(Clk));
    Clk = Clk + 4
}

val Rd16 : bits(24) -> bits(16)

function Rd16 (a) = {
    let lo = Rd8(a);
    let hi = Rd8(a + 0x000001);
    hi @ lo
}

val Wr16 : (bits(24), bits(16)) -> unit

function Wr16 (a, v) = {
    Wr8(a, v[7 .. 0]);
    Wr8(a + 0x000001, v[15 .. 8])
}

/** The stack, in page 0: a push pre-decrements SP, a pop post-increments
   it; a word's high byte is pushed first. */

val Push8 : bits(8) -> unit

function Push8 (v) = {
    SP = SP - 0x0001;
    Wr8(0x00 @ SP, v)
}

val Pop8 : unit -> bits(8)

function Pop8 () = {
    let v = Rd8(0x00 @ SP);
    SP = SP + 0x0001;
    v
}

val Push16 : bits(16) -> unit

function Push16 (v) = {
    Push8(v[15 .. 8]);
    Push8(v[7 .. 0])
}

val Pop16 : unit -> bits(16)

function Pop16 () = {
    let lo = Pop8();
    let hi = Pop8();
    hi @ lo
}

/** The 8-bit registers A, B, L, H by their 2-bit number. */

val R8 : bits(2) -> bits(8)

function R8 (r) = match r {
    0b00 => BA[7 .. 0],
    0b01 => BA[15 .. 8],
    0b10 => HL[7 .. 0],
    0b11 => HL[15 .. 8]
}

val R8_write : (bits(2), bits(8)) -> unit

function R8_write (r, v) = match r {
    0b00 => BA = BA[15 .. 8] @ v,
    0b01 => BA = v @ BA[7 .. 0],
    0b10 => HL = HL[15 .. 8] @ v,
    0b11 => HL = v @ HL[7 .. 0]
}

/** The 16-bit registers BA, HL, IX, IY by their 2-bit number. */

val R16 : bits(2) -> bits(16)

function R16 (r) = match r {
    0b00 => BA,
    0b01 => HL,
    0b10 => IX,
    0b11 => IY
}

val R16_write : (bits(2), bits(16)) -> unit

function R16_write (r, v) = match r {
    0b00 => BA = v,
    0b01 => HL = v,
    0b10 => IX = v,
    0b11 => IY = v
}

val SC_read : unit -> bits(8)

function SC_read () = FI1 @ FI0 @ FU @ FD @ FN @ FV @ FC @ FZ

val SC_write : bits(8) -> unit

function SC_write (v) = {
    FI1 = [v[7]];
    FI0 = [v[6]];
    FU = [v[5]];
    FD = [v[4]];
    FN = [v[3]];
    FV = [v[2]];
    FC = [v[1]];
    FZ = [v[0]]
}

/** Data addresses: [HL] and [hhll] in page EP, [IX] in XP, [IY] in YP,
   [BR:ll] in EP with BR above ll; the displacement of [IX+dd], [IY+dd],
   [IX+L] and [IY+L] is signed and stays in the page. */

val AtHL : unit -> bits(24)

function AtHL () = EP @ HL

val AtIX : unit -> bits(24)

function AtIX () = XP @ IX

val AtIY : unit -> bits(24)

function AtIY () = YP @ IY

val AtBR : unit -> bits(24)

function AtBR () = {
    let ll = Imm8();
    EP @ BR @ ll
}

val AtAbs : unit -> bits(24)

function AtAbs () = {
    let a = Imm16();
    EP @ a
}

/** [IX+dd] (y 0) or [IY+dd] (y 1). */

val AtIdxD : bits(1) -> bits(24)

function AtIdxD (y) = {
    let d = Imm8();
    if y == 0b0 then XP @ (IX + SignExtend(d, 16)) else YP @ (IY + SignExtend(d, 16))
}

/** [IX+L] (y 0) or [IY+L] (y 1). */

val AtIdxL : bits(1) -> bits(24)

function AtIdxL (y) = {
    let d = HL[7 .. 0];
    if y == 0b0 then XP @ (IX + SignExtend(d, 16)) else YP @ (IY + SignExtend(d, 16))
}

/** [SP+dd], in page 0. */

val AtSP : unit -> bits(24)

function AtSP () = {
    let d = Imm8();
    0x00 @ (SP + SignExtend(d, 16))
}

/** Flags. */

val NZ8 : bits(8) -> unit

function NZ8 (r) = {
    FN = [r[7]];
    FZ = Bit(r == 0x00)
}

/** One BCD digit of a + b + c (or a - b - c): the digit and the carry. */

val DigitAdd : (bits(4), bits(4), bits(1)) -> bits(5)

function DigitAdd (a, b, c) = {
    let z : bits(5) = (0b0 @ a) + (0b0 @ b) + ZeroExtend(c, 5);
    let w : bits(6) = (0b0 @ z) + 0b000110;
    let k = [w[5]] | [w[4]];
    let d : bits(4) = z[3 .. 0] + (0b0 @ k @ k @ 0b0);
    k @ d
}

val DigitSub : (bits(4), bits(4), bits(1)) -> bits(5)

function DigitSub (a, b, c) = {
    let z : bits(5) = (0b0 @ a) - (0b0 @ b) - ZeroExtend(c, 5);
    let k = [z[4]];
    let d : bits(4) = z[3 .. 0] - (0b0 @ k @ k @ 0b0);
    k @ d
}

/** The 8-bit arithmetic of ADD, ADC, SUB, SBC and NEG, x + y + c or
   x - y - c: binary, decimal (D) and unpacked (U, the low digits only, 0
   in the high one), with their flags. */

val Arith8 : (bits(8), bits(8), bits(1), bool) -> bits(8)

function Arith8 (x, y, c, sub) = {
    let bin : bits(9) = if sub then (0b0 @ x) - (0b0 @ y) - ZeroExtend(c, 9) else (0b0 @ x) + (0b0 @ y) + ZeroExtend(c, 9);
    let rb = bin[7 .. 0];
    let vb : bits(8) = if sub then xor_vec(x, y) & xor_vec(x, rb) else not_vec(xor_vec(x, y)) & xor_vec(x, rb);
    let nib : bits(5) = if sub then (0b0 @ x[3 .. 0]) - (0b0 @ y[3 .. 0]) - ZeroExtend(c, 5) else (0b0 @ x[3 .. 0]) + (0b0 @ y[3 .. 0]) + ZeroExtend(c, 5);
    let ru : bits(8) = 0x0 @ nib[3 .. 0];
    let vu : bits(8) = if sub then xor_vec(x, y) & xor_vec(x, ru) else not_vec(xor_vec(x, y)) & xor_vec(x, ru);
    let lo : bits(5) = if sub then DigitSub(x[3 .. 0], y[3 .. 0], c) else DigitAdd(x[3 .. 0], y[3 .. 0], c);
    let hi : bits(5) = if sub then DigitSub(x[7 .. 4], y[7 .. 4], [lo[4]]) else DigitAdd(x[7 .. 4], y[7 .. 4], [lo[4]]);
    var r : bits(8) = rb;
    if FD == 0b1 then {
        if FU == 0b1 then {
            r = 0x0 @ lo[3 .. 0];
            FC = [lo[4]]
        } else {
            r = hi[3 .. 0] @ lo[3 .. 0];
            FC = [hi[4]]
        };
        FN = 0b0;
        FV = 0b0
    } else if FU == 0b1 then {
        r = ru;
        FC = [nib[4]];
        FN = [ru[3]];
        FV = [vu[3]]
    } else {
        FC = [bin[8]];
        FN = [rb[7]];
        FV = [vb[7]]
    };
    FZ = Bit(r == 0x00);
    r
}

/** CP: x - y, binary, flags only. */

val Cmp8 : (bits(8), bits(8)) -> unit

function Cmp8 (x, y) = {
    let z : bits(9) = (0b0 @ x) - (0b0 @ y);
    let r = z[7 .. 0];
    FC = [z[8]];
    FV = [(xor_vec(x, y) & xor_vec(x, r))[7]];
    NZ8(r)
}

/** ADD ADC SUB SBC AND OR CP XOR on 8 bits; the result, which CP does
   not write. */

val Alu8 : (bits(3), bits(8), bits(8)) -> bits(8)

function Alu8 (op, x, y) = match op {
    0b000 => Arith8(x, y, 0b0, false),
    0b001 => Arith8(x, y, FC, false),
    0b010 => Arith8(x, y, 0b0, true),
    0b011 => Arith8(x, y, FC, true),
    0b100 => {
        let r = x & y;
        NZ8(r);
        r
    },
    0b101 => {
        let r = x | y;
        NZ8(r);
        r
    },
    0b110 => {
        Cmp8(x, y);
        x
    },
    0b111 => {
        let r = xor_vec(x, y);
        NZ8(r);
        r
    }
}

/** x + y + c and x - y - c on 16 bits. */

val Add16 : (bits(16), bits(16), bits(1)) -> bits(16)

function Add16 (x, y, c) = {
    let z : bits(17) = (0b0 @ x) + (0b0 @ y) + ZeroExtend(c, 17);
    let r = z[15 .. 0];
    FC = [z[16]];
    FV = [(not_vec(xor_vec(x, y)) & xor_vec(x, r))[15]];
    FN = [r[15]];
    FZ = Bit(r == 0x0000);
    r
}

val Sub16 : (bits(16), bits(16), bits(1)) -> bits(16)

function Sub16 (x, y, c) = {
    let z : bits(17) = (0b0 @ x) - (0b0 @ y) - ZeroExtend(c, 17);
    let r = z[15 .. 0];
    FC = [z[16]];
    FV = [(xor_vec(x, y) & xor_vec(x, r))[15]];
    FN = [r[15]];
    FZ = Bit(r == 0x0000);
    r
}

/** ADD ADC SUB SBC (CP writes nothing) on 16 bits: op 0 to 3, 4 CP. */

val Alu16 : (bits(3), bits(16), bits(16)) -> bits(16)

function Alu16 (op, x, y) = match op {
    0b000 => Add16(x, y, 0b0),
    0b001 => Add16(x, y, FC),
    0b010 => Sub16(x, y, 0b0),
    0b011 => Sub16(x, y, FC),
    _ => {
        let r = Sub16(x, y, 0b0);
        x
    }
}

/** INC and DEC: only Z. */

val Inc8 : bits(8) -> bits(8)

function Inc8 (x) = {
    let r = x + 0x01;
    FZ = Bit(r == 0x00);
    r
}

val Dec8 : bits(8) -> bits(8)

function Dec8 (x) = {
    let r = x - 0x01;
    FZ = Bit(r == 0x00);
    r
}

val Inc16 : bits(16) -> bits(16)

function Inc16 (x) = {
    let r = x + 0x0001;
    FZ = Bit(r == 0x0000);
    r
}

val Dec16 : bits(16) -> bits(16)

function Dec16 (x) = {
    let r = x - 0x0001;
    FZ = Bit(r == 0x0000);
    r
}

/** The shifts and rotates of the 0xCE page by op: SLA SLL SRA SRL RL RLC
   RR RRC. SLA sets V when the sign changes, SRA clears V, the others
   leave it; SRL clears N. */

val Shift8 : (bits(3), bits(8)) -> bits(8)

function Shift8 (op, x) = {
    let c = FC;
    let r : bits(8) = match op {
        0b000 => x[6 .. 0] @ 0b0,
        0b001 => x[6 .. 0] @ 0b0,
        0b010 => [x[7]] @ x[7 .. 1],
        0b011 => 0b0 @ x[7 .. 1],
        0b100 => x[6 .. 0] @ c,
        0b101 => x[6 .. 0] @ [x[7]],
        0b110 => c @ x[7 .. 1],
        0b111 => [x[0]] @ x[7 .. 1]
    };
    FC = if [op[1]] == 0b0 then [x[7]] else [x[0]];
    if op == 0b000 then {
        FV = xor_vec([x[7]], [x[6]])
    };
    if op == 0b010 then {
        FV = 0b0
    };
    NZ8(r);
    r
}

/** The opcode's own work on the base page. */

/** ALU A, src: 0 A, 1 B, 2 #nn, 3 [HL], 4 [BR:ll], 5 [hhll], 6 [IX],
   7 [IY]. */

function execute_ALU_A (op : bits(3), s : bits(3)) -> unit = {
    let y : bits(8) = match s {
        0b000 => BA[7 .. 0],
        0b001 => BA[15 .. 8],
        0b010 => Imm8(),
        0b011 => Rd8(AtHL()),
        0b100 => Rd8(AtBR()),
        0b101 => Rd8(AtAbs()),
        0b110 => Rd8(AtIX()),
        0b111 => Rd8(AtIY())
    };
    let r = Alu8(op, BA[7 .. 0], y);
    if op != 0b110 then {
        R8_write(0b00, r)
    };
    Done(if s == 0b100 then 3 else if s == 0b101 then 4 else 2)
}

/** The source of LD r,src and LD mem,src: 0 A, 1 B, 2 L, 3 H, 4 [BR:ll],
   5 [HL], 6 [IX], 7 [IY]. */

val Src8 : bits(3) -> bits(8)

function Src8 (s) = match s {
    0b100 => Rd8(AtBR()),
    0b101 => Rd8(AtHL()),
    0b110 => Rd8(AtIX()),
    0b111 => Rd8(AtIY()),
    _ => R8(s[1 .. 0])
}

function execute_LD_r (d : bits(2), s : bits(3)) -> unit = {
    let v = Src8(s);
    R8_write(d, v);
    Done(if s == 0b100 then 3 else if [s[2]] == 0b1 then 2 else 1)
}

/** LD mem,src: d 0 [IX], 1 [HL], 2 [IY], 3 [BR:ll]. */

function execute_LD_m (d : bits(2), s : bits(3)) -> unit = {
    if d == 0b11 & s == 0b100 then {
        Undefined()
    };
    let a : bits(24) = match d {
        0b00 => AtIX(),
        0b01 => AtHL(),
        0b10 => AtIY(),
        0b11 => AtBR()
    };
    let v = Src8(s);
    Wr8(a, v);
    let n : int = if [s[2]] == 0b0 then 2 else if s == 0b100 then 4 else 3;
    Done(if d == 0b11 then n + 1 else n)
}

/** INC and DEC of 8 bits: 0 A, 1 B, 2 L, 3 H, 4 BR, 5 [BR:ll], 6 [HL],
   7 SP (16 bits). */

function execute_INCDEC (dn : bits(1), r : bits(3)) -> unit = {
    match r {
        0b100 => {
            BR = if dn == 0b1 then Dec8(BR) else Inc8(BR);
            Done(2)
        },
        0b101 => {
            let a = AtBR();
            let v = Rd8(a);
            Wr8(a, if dn == 0b1 then Dec8(v) else Inc8(v));
            Done(4)
        },
        0b110 => {
            let a = AtHL();
            let v = Rd8(a);
            Wr8(a, if dn == 0b1 then Dec8(v) else Inc8(v));
            Done(3)
        },
        0b111 => {
            SP = if dn == 0b1 then Dec16(SP) else Inc16(SP);
            Done(2)
        },
        _ => {
            let v = R8(r[1 .. 0]);
            R8_write(r[1 .. 0], if dn == 0b1 then Dec8(v) else Inc8(v));
            Done(2)
        }
    }
}

function execute_INCDEC16 (dn : bits(1), r : bits(2)) -> unit = {
    let v = R16(r);
    R16_write(r, if dn == 0b1 then Dec16(v) else Inc16(v));
    Done(2)
}

/** BIT: N and Z of the AND. */

val Test8 : (bits(8), bits(8)) -> unit

function Test8 (x, y) = NZ8(x & y)

function execute_BIT_A_B () -> unit = {
    Test8(BA[7 .. 0], BA[15 .. 8]);
    Done(2)
}

function execute_BIT_HL_n () -> unit = {
    let n = Imm8();
    let v = Rd8(AtHL());
    Test8(v, n);
    Done(3)
}

function execute_BIT_r_n (r : bits(1)) -> unit = {
    let n = Imm8();
    Test8(R8(0b0 @ r), n);
    Done(2)
}

/** AND OR XOR LD on SC with #nn. */

function execute_SC_n (op : bits(2)) -> unit = {
    let n = Imm8();
    let v = SC_read();
    SC_write(match op {
        0b00 => v & n,
        0b01 => v | n,
        0b10 => xor_vec(v, n),
        0b11 => n
    });
    Done(3)
}

/** PUSH and POP: 0 BA, 1 HL, 2 IX, 3 IY, 4 BR, 5 EP, 6 IP (XP then
   YP), 7 SC. */

function execute_PUSH (r : bits(3)) -> unit = {
    match r {
        0b100 => {
            Push8(BR);
            Done(3)
        },
        0b101 => {
            Push8(EP);
            Done(3)
        },
        0b110 => {
            Push8(XP);
            Push8(YP);
            Done(4)
        },
        0b111 => {
            Push8(SC_read());
            Done(3)
        },
        _ => {
            Push16(R16(r[1 .. 0]));
            Done(4)
        }
    }
}

function execute_POP (r : bits(3)) -> unit = {
    match r {
        0b100 => {
            BR = Pop8();
            Done(2)
        },
        0b101 => {
            EP = Pop8();
            Done(2)
        },
        0b110 => {
            YP = Pop8();
            XP = Pop8();
            Done(3)
        },
        0b111 => {
            SC_write(Pop8());
            Done(2)
        },
        _ => {
            R16_write(r[1 .. 0], Pop16());
            Done(3)
        }
    }
}

/** LD r,#nn: 0 A, 1 B, 2 L, 3 H, 4 BR, 5 [HL], 6 [IX], 7 [IY]. */

function execute_LD_n (r : bits(3)) -> unit = {
    let n = Imm8();
    match r {
        0b100 => {
            BR = n;
            Done(2)
        },
        0b101 => {
            Wr8(AtHL(), n);
            Done(3)
        },
        0b110 => {
            Wr8(AtIX(), n);
            Done(3)
        },
        0b111 => {
            Wr8(AtIY(), n);
            Done(3)
        },
        _ => {
            R8_write(r[1 .. 0], n);
            Done(2)
        }
    }
}

function execute_LD_rp_abs (r : bits(2)) -> unit = {
    let a = AtAbs();
    R16_write(r, Rd16(a));
    Done(5)
}

function execute_LD_abs_rp (r : bits(2)) -> unit = {
    let a = AtAbs();
    Wr16(a, R16(r));
    Done(5)
}

/** ADD, SUB and CP of rp with #mmnn: op 0 ADD, 2 SUB, 4 CP. */

function execute_ALU16_n (op : bits(3), r : bits(2)) -> unit = {
    let n = Imm16();
    let v = Alu16(op, R16(r), n);
    if op != 0b100 then {
        R16_write(r, v)
    };
    Done(3)
}

function execute_LD_rp_n (r : bits(2)) -> unit = {
    let n = Imm16();
    R16_write(r, n);
    Done(3)
}

/** EX BA,rp: 0 HL, 1 IX, 2 IY, 3 SP. */

function execute_EX_BA (r : bits(2)) -> unit = {
    let t = BA;
    match r {
        0b00 => {
            BA = HL;
            HL = t
        },
        0b01 => {
            BA = IX;
            IX = t
        },
        0b10 => {
            BA = IY;
            IY = t
        },
        0b11 => {
            BA = SP;
            SP = t
        }
    };
    Done(3)
}

function execute_EX_A_B () -> unit = {
    BA = BA[7 .. 0] @ BA[15 .. 8];
    Done(2)
}

function execute_EX_A_HL () -> unit = {
    let a = AtHL();
    let v = Rd8(a);
    Wr8(a, BA[7 .. 0]);
    R8_write(0b00, v);
    Done(3)
}

/** AND OR XOR CP BIT LD on [BR:ll] with #nn. */

function execute_BR_n (op : bits(3)) -> unit = {
    let a = AtBR();
    let n = Imm8();
    match op {
        0b011 => {
            Cmp8(Rd8(a), n);
            Done(4)
        },
        0b100 => {
            Test8(Rd8(a), n);
            Done(4)
        },
        0b101 => {
            Wr8(a, n);
            Done(4)
        },
        _ => {
            let v = Rd8(a);
            Wr8(a, Alu8(if op == 0b000 then 0b100 else if op == 0b001 then 0b101 else 0b111, v, n));
            Done(5)
        }
    }
}

function execute_PACK () -> unit = {
    R8_write(0b00, BA[11 .. 8] @ BA[3 .. 0]);
    Done(2)
}

function execute_UPCK () -> unit = {
    let a = BA[7 .. 0];
    BA = 0x0 @ a[7 .. 4] @ 0x0 @ a[3 .. 0];
    Done(2)
}

/** The conditions: cc1 (C NC Z NZ), cc2 (LT LE GT GE V NV P M F0 F1 F2 F3
   NF0 NF1 NF2 NF3). */

val Cond1 : bits(2) -> bool

function Cond1 (cc) = match cc {
    0b00 => FC == 0b1,
    0b01 => FC == 0b0,
    0b10 => FZ == 0b1,
    0b11 => FZ == 0b0
}

val Cond2 : bits(4) -> bool

function Cond2 (cc) = {
    let lt = xor_vec(FN, FV) == 0b1;
    match cc {
        0x0 => lt,
        0x1 => FZ == 0b1 | lt,
        0x2 => not_bool(FZ == 0b1 | lt),
        0x3 => not_bool(lt),
        0x4 => FV == 0b1,
        0x5 => FV == 0b0,
        0x6 => FN == 0b0,
        0x7 => FN == 0b1,
        0x8 => [CC[0]] == 0b1,
        0x9 => [CC[1]] == 0b1,
        0xA => [CC[2]] == 0b1,
        0xB => [CC[3]] == 0b1,
        0xC => [CC[0]] == 0b0,
        0xD => [CC[1]] == 0b0,
        0xE => [CC[2]] == 0b0,
        0xF => [CC[3]] == 0b0
    }
}

/** A branch that is taken loads CB from NB; one that is not loads NB from
   CB. */

val Jump : (bits(16), BranchType) -> unit

function Jump (t, k) = {
    CB = NB;
    BranchTo(t, k)
}

val Stay : unit -> unit

function Stay () = NB = CB

/** The call: CB, then PC high and low, pushed. */

val Call : bits(16) -> unit

function Call (t) = {
    Push8(CB);
    Push16(NextPC());
    Jump(t, BranchType_CALL)
}

function execute_JRS_cc (cc : bits(2)) -> unit = {
    let d = Imm8();
    let t = PC + 0x0001 + SignExtend(d, 16);
    if Cond1(cc) then Jump(t, BranchType_JMP) else Stay();
    Done(2)
}

function execute_JRL_cc (cc : bits(2)) -> unit = {
    let d = Imm16();
    let t = PC + 0x0002 + d;
    if Cond1(cc) then Jump(t, BranchType_JMP) else Stay();
    Done(3)
}

function execute_CARS_cc (cc : bits(2)) -> unit = {
    let d = Imm8();
    let t = PC + 0x0001 + SignExtend(d, 16);
    if Decide(Cond1(cc)) then {
        Call(t);
        Done(5)
    } else {
        Stay();
        Done(2)
    }
}

function execute_CARL_cc (cc : bits(2)) -> unit = {
    let d = Imm16();
    let t = PC + 0x0002 + d;
    if Decide(Cond1(cc)) then {
        Call(t);
        Done(6)
    } else {
        Stay();
        Done(3)
    }
}

function execute_CARS () -> unit = {
    let d = Imm8();
    Call(PC + 0x0001 + SignExtend(d, 16));
    Done(5)
}

function execute_JRS () -> unit = {
    let d = Imm8();
    Jump(PC + 0x0001 + SignExtend(d, 16), BranchType_JMP);
    Done(2)
}

function execute_CARL () -> unit = {
    let d = Imm16();
    Call(PC + 0x0002 + d);
    Done(6)
}

function execute_JRL () -> unit = {
    let d = Imm16();
    Jump(PC + 0x0002 + d, BranchType_JMP);
    Done(3)
}

function execute_JP_HL () -> unit = {
    Jump(HL, BranchType_JMP);
    Done(2)
}

function execute_DJR () -> unit = {
    let d = Imm8();
    let b = Dec8(BA[15 .. 8]);
    BA = b @ BA[7 .. 0];
    if b != 0x00 then Jump(PC + 0x0001 + SignExtend(d, 16), BranchType_JMP) else Stay();
    Done(4)
}

function execute_SWAP_A () -> unit = {
    let a = BA[7 .. 0];
    R8_write(0b00, a[3 .. 0] @ a[7 .. 4]);
    Done(2)
}

function execute_SWAP_HL () -> unit = {
    let a = AtHL();
    let v = Rd8(a);
    Wr8(a, v[3 .. 0] @ v[7 .. 4]);
    Done(3)
}

/** RET, RETE (SC first) and RETS (to the return address plus 2): CB comes
   from the stack and NB from CB. */

val Return : (bits(1), bits(16)) -> unit

function Return (e, plus) = {
    if e == 0b1 then {
        SC_write(Pop8())
    };
    let t = Pop16();
    CB = Pop8();
    NB = CB;
    BranchTo(t + plus, BranchType_RET)
}

function execute_RET () -> unit = {
    Return(0b0, 0x0000);
    Done(4)
}

function execute_RETE () -> unit = {
    Return(0b1, 0x0000);
    Done(5)
}

function execute_RETS () -> unit = {
    Return(0b0, 0x0002);
    Done(6)
}

function execute_CALL_abs () -> unit = {
    let a = AtAbs();
    let t = Rd16(a);
    Call(t);
    Done(8)
}

/** INT [kk]: CB, PC and SC pushed, then the vector at 00kk. */

function execute_INT () -> unit = {
    let k = Imm8();
    Push8(CB);
    Push16(NextPC());
    Push8(SC_read());
    let t = Rd16(0x0000 @ k);
    Jump(t, BranchType_CALL);
    Done(8)
}

function execute_JP_vec () -> unit = {
    let k = Imm8();
    let t = Rd16(0x0000 @ k);
    Jump(t, BranchType_JMP);
    Done(4)
}

function execute_NOP () -> unit = Done(2)

/** The 0xCE page. */

/** ALU on A with [IX+dd] [IY+dd] [IX+L] [IY+L] (s 0 to 3), and on [HL]
   with A, #nn, [IX], [IY] (s 4 to 7). */

function execute_CE_ALU (op : bits(3), s : bits(3)) -> unit = {
    if [s[2]] == 0b0 then {
        let a = if [s[1]] == 0b0 then AtIdxD([s[0]]) else AtIdxL([s[0]]);
        let r = Alu8(op, BA[7 .. 0], Rd8(a));
        if op != 0b110 then {
            R8_write(0b00, r)
        };
        Done(4)
    } else {
        let a = AtHL();
        let y : bits(8) = match s[1 .. 0] {
            0b00 => BA[7 .. 0],
            0b01 => Imm8(),
            0b10 => Rd8(AtIX()),
            0b11 => Rd8(AtIY())
        };
        let x = Rd8(a);
        let r = Alu8(op, x, y);
        let n : int = if s == 0b100 then 4 else 5;
        if op == 0b110 then Done(n - 1) else {
            Wr8(a, r);
            Done(n)
        }
    }
}

/** LD r,[IX+dd] [IY+dd] [IX+L] [IY+L] and the stores back (s bit 2). */

function execute_CE_LD (r : bits(2), st : bits(1), m : bits(2)) -> unit = {
    let a = if [m[1]] == 0b0 then AtIdxD([m[0]]) else AtIdxL([m[0]]);
    if st == 0b0 then R8_write(r, Rd8(a)) else Wr8(a, R8(r));
    Done(4)
}

/** LD [HL] [IX] [IY],[IX+dd] [IY+dd] [IX+L] [IY+L]: d 0 [HL], 1 [IX],
   3 [IY]. */

function execute_CE_LD_m (d : bits(2), m : bits(2)) -> unit = {
    let s = if [m[1]] == 0b0 then AtIdxD([m[0]]) else AtIdxL([m[0]]);
    let v = Rd8(s);
    let a : bits(24) = match d {
        0b00 => AtHL(),
        0b01 => AtIX(),
        _ => AtIY()
    };
    Wr8(a, v);
    Done(5)
}

/** The shifts (op) and CPL and NEG of A, B, [BR:ll] and [HL] (m). */

function execute_CE_SHIFT (op : bits(3), m : bits(2)) -> unit = {
    match m {
        0b00 => {
            R8_write(0b00, Shift8(op, BA[7 .. 0]));
            Done(3)
        },
        0b01 => {
            R8_write(0b01, Shift8(op, BA[15 .. 8]));
            Done(3)
        },
        0b10 => {
            let a = AtBR();
            let v = Rd8(a);
            Wr8(a, Shift8(op, v));
            Done(5)
        },
        0b11 => {
            let a = AtHL();
            let v = Rd8(a);
            Wr8(a, Shift8(op, v));
            Done(4)
        }
    }
}

val Unary : (bits(1), bits(8)) -> bits(8)

function Unary (neg, x) = {
    if neg == 0b1 then Arith8(0x00, x, 0b0, true) else {
        let r = not_vec(x);
        NZ8(r);
        r
    }
}

function execute_CE_UNARY (neg : bits(1), m : bits(2)) -> unit = {
    match m {
        0b00 => {
            R8_write(0b00, Unary(neg, BA[7 .. 0]));
            Done(3)
        },
        0b01 => {
            R8_write(0b01, Unary(neg, BA[15 .. 8]));
            Done(3)
        },
        0b10 => {
            let a = AtBR();
            let v = Rd8(a);
            Wr8(a, Unary(neg, v));
            Done(5)
        },
        0b11 => {
            let a = AtHL();
            let v = Rd8(a);
            Wr8(a, Unary(neg, v));
            Done(4)
        }
    }
}

function execute_SEP () -> unit = {
    let a = BA[7 .. 0];
    BA = (if [a[7]] == 0b1 then 0xFF else 0x00) @ a;
    Done(3)
}

function execute_HALT () -> unit = {
    Done(3);
    S1C88_Halt()
}

function execute_SLP () -> unit = {
    Done(3);
    S1C88_Sleep()
}

/** AND OR XOR CP of B, L, H with #nn (r 0 to 2); CP BR,#hh (op 3, r 3). */

function execute_CE_IMM (op : bits(2), r : bits(2)) -> unit = {
    let n = Imm8();
    if r == 0b11 then {
        if op != 0b11 then {
            Undefined()
        };
        Cmp8(BR, n)
    } else {
        let i : bits(2) = if r == 0b00 then 0b01 else if r == 0b01 then 0b10 else 0b11;
        let x = R8(i);
        match op {
            0b00 => R8_write(i, Alu8(0b100, x, n)),
            0b01 => R8_write(i, Alu8(0b101, x, n)),
            0b10 => R8_write(i, Alu8(0b111, x, n)),
            0b11 => Cmp8(x, n)
        }
    };
    Done(3)
}

/** The register transfers of 0xCE 0xC0 to 0xCF. */

function execute_CE_REG (op : bits(4)) -> unit = {
    let a = BA[7 .. 0];
    match op {
        0x0 => {
            R8_write(0b00, BR);
            Done(2)
        },
        0x1 => {
            R8_write(0b00, SC_read());
            Done(2)
        },
        0x2 => {
            BR = a;
            Done(2)
        },
        0x3 => {
            SC_write(a);
            Done(3)
        },
        0x4 => {
            NB = Imm8();
            Done(4)
        },
        0x5 => {
            EP = Imm8();
            Done(3)
        },
        0x6 => {
            XP = Imm8();
            Done(3)
        },
        0x7 => {
            YP = Imm8();
            Done(3)
        },
        0x8 => {
            R8_write(0b00, NB);
            Done(2)
        },
        0x9 => {
            R8_write(0b00, EP);
            Done(2)
        },
        0xA => {
            R8_write(0b00, XP);
            Done(2)
        },
        0xB => {
            R8_write(0b00, YP);
            Done(2)
        },
        0xC => {
            NB = a;
            Done(3)
        },
        0xD => {
            EP = a;
            Done(2)
        },
        0xE => {
            XP = a;
            Done(2)
        },
        0xF => {
            YP = a;
            Done(2)
        }
    }
}

function execute_CE_ABS (st : bits(1), r : bits(2)) -> unit = {
    let a = AtAbs();
    if st == 0b0 then R8_write(r, Rd8(a)) else Wr8(a, R8(r));
    Done(5)
}

/** MLT: HL = L * A, N and Z of HL, V and C cleared. */

function execute_MLT () -> unit = {
    let p : bits(16) = mult_bits(ZeroExtend(HL[7 .. 0], 16), ZeroExtend(BA[7 .. 0], 16));
    HL = p;
    FN = [p[15]];
    FZ = Bit(p == 0x0000);
    FV = 0b0;
    FC = 0b0;
    Done(12)
}

/** DIV: L = HL / A, H = the remainder. A quotient wider than 8 bits sets
   V and leaves HL; N and Z are of the quotient. A zero divisor sets N and
   V, clears Z, and runs the zero division exception (vector 2) after the
   instruction. */

function execute_DIV () -> unit = {
    let d = BA[7 .. 0];
    let zero : bool = d == 0x00;
    let one : bits(8) = if zero then 0x01 else d;
    let x : int = unsigned(HL);
    let y : int = unsigned(one);
    let qb : bits(16) = get_slice_int(16, tdiv_int(x, y), 0);
    let rb : bits(16) = get_slice_int(16, tmod_int(x, y), 0);
    let fits : bool = qb[15 .. 8] == 0x00;
    FC = 0b0;
    if Decide(zero) then {
        FN = 0b1;
        FV = 0b1;
        FZ = 0b0;
        Push8(CB);
        Push16(NextPC());
        Push8(SC_read());
        let t = Rd16(0x000002);
        BranchTo(t, BranchType_CALL);
        Done(21)
    } else {
        FN = [qb[7]];
        FZ = Bit(qb[7 .. 0] == 0x00);
        FV = Bit(not_bool(fits));
        if fits then {
            HL = rb[7 .. 0] @ qb[7 .. 0]
        };
        Done(13)
    }
}

function execute_JRS_cc2 (cc : bits(4)) -> unit = {
    let d = Imm8();
    let t = PC + 0x0002 + SignExtend(d, 16);
    if Cond2(cc) then Jump(t, BranchType_JMP) else Stay();
    Done(3)
}

function execute_CARS_cc2 (cc : bits(4)) -> unit = {
    let d = Imm8();
    let t = PC + 0x0002 + SignExtend(d, 16);
    if Decide(Cond2(cc)) then {
        Call(t);
        Done(6)
    } else {
        Stay();
        Done(3)
    }
}

/** The 0xCF page. */

/** ADD ADC SUB SBC CP of BA or HL (d) with BA HL IX IY (s). */

function execute_CF_ALU (d : bits(1), op : bits(3), s : bits(2)) -> unit = {
    let r : bits(2) = 0b0 @ d;
    let v = Alu16(op, R16(r), R16(s));
    if op != 0b100 then {
        R16_write(r, v)
    };
    Done(4)
}

/** ADD SUB CP of IX IY SP (d 0 to 2) with BA or HL (s). */

function execute_CF_ALU_X (op : bits(3), d : bits(2), s : bits(1)) -> unit = {
    let y = R16(0b0 @ s);
    let x : bits(16) = match d {
        0b00 => IX,
        0b01 => IY,
        _ => SP
    };
    let v = Alu16(op, x, y);
    if op != 0b100 then {
        match d {
            0b00 => IX = v,
            0b01 => IY = v,
            _ => SP = v
        }
    };
    Done(4)
}

/** ADC and SBC of BA or HL with #mmnn. */

function execute_CF_ADC_n (op : bits(3), r : bits(1)) -> unit = {
    let n = Imm16();
    R16_write(0b0 @ r, Alu16(op, R16(0b0 @ r), n));
    Done(4)
}

/** ADD SUB CP LD of SP with #mmnn. */

function execute_CF_SP_n (op : bits(2)) -> unit = {
    let n = Imm16();
    match op {
        0b00 => SP = Alu16(0b000, SP, n),
        0b01 => SP = Alu16(0b010, SP, n),
        0b10 => {
            let r = Alu16(0b100, SP, n);
            ()
        },
        0b11 => SP = n
    };
    Done(4)
}

function execute_CF_LD_SPd (st : bits(1), r : bits(2)) -> unit = {
    let a = AtSP();
    if st == 0b0 then R16_write(r, Rd16(a)) else Wr16(a, R16(r));
    Done(6)
}

function execute_CF_LD_SP_abs (st : bits(1)) -> unit = {
    let a = AtAbs();
    if st == 0b0 then SP = Rd16(a) else Wr16(a, SP);
    Done(6)
}

function execute_CF_PUSH8 (r : bits(2)) -> unit = {
    Push8(R8(r));
    Done(3)
}

function execute_CF_POP8 (r : bits(2)) -> unit = {
    R8_write(r, Pop8());
    Done(3)
}

/** PUSH ALL (BA HL IX IY BR) and PUSH ALE (also EP, XP, YP); POP ALL and
   POP ALE in the reverse order. */

function execute_PUSH_ALL (e : bits(1)) -> unit = {
    Push16(BA);
    Push16(HL);
    Push16(IX);
    Push16(IY);
    Push8(BR);
    if e == 0b1 then {
        Push8(EP);
        Push8(XP);
        Push8(YP);
        Done(15)
    } else Done(12)
}

function execute_POP_ALL (e : bits(1)) -> unit = {
    if e == 0b1 then {
        YP = Pop8();
        XP = Pop8();
        EP = Pop8()
    };
    BR = Pop8();
    IY = Pop16();
    IX = Pop16();
    HL = Pop16();
    BA = Pop16();
    Done(if e == 0b1 then 14 else 11)
}

/** LD rp,[HL] [IX] [IY] and the stores: m 0 [HL], 1 [IX], 2 [IY]. */

function execute_CF_LD_ind (m : bits(2), st : bits(1), r : bits(2)) -> unit = {
    let a : bits(24) = match m {
        0b00 => AtHL(),
        0b01 => AtIX(),
        _ => AtIY()
    };
    if st == 0b0 then R16_write(r, Rd16(a)) else Wr16(a, R16(r));
    Done(5)
}

function execute_CF_LD_rr (d : bits(2), s : bits(2)) -> unit = {
    R16_write(d, R16(s));
    Done(2)
}

/** LD SP,rp (0xF0-0xF3) and the loads from SP and PC: 0xF4 HL,SP, 0xF5
   HL,PC, 0xF8 BA,SP, 0xF9 BA,PC, 0xFA IX,SP, 0xFE IY,SP. PC is the
   address after the instruction. */

function execute_CF_SP (op : bits(4)) -> unit = {
    match op {
        0x4 => HL = SP,
        0x5 => HL = NextPC(),
        0x8 => BA = SP,
        0x9 => BA = NextPC(),
        0xA => IX = SP,
        0xE => IY = SP,
        _ => SP = R16(op[1 .. 0])
    };
    Done(2)
}

/** The start of every instruction: the prefix and opcode fetches. */

val Begin : unit -> unit

function Begin () = {
    Clk = 0x0000;
    FetchAddr = PC;
    let op0 = Imm8();
    if Page != 0b00 then {
        let op1 = Imm8();
        ()
    }
}

/** The decode functions. */

val __DecodeBase : bits(8) -> unit

scattered function __DecodeBase

val __DecodeCE : bits(8) -> unit

scattered function __DecodeCE

val __DecodeCF : bits(8) -> unit

scattered function __DecodeCF

function clause __DecodeBase (0b00 @ op : bits(3) @ s : bits(3)) = execute_ALU_A(op, s)

function clause __DecodeBase (0b010 @ d : bits(2) @ s : bits(3)) = execute_LD_r(d, s)

function clause __DecodeBase (0b011 @ d : bits(2) @ s : bits(3)) = execute_LD_m(d, s)

function clause __DecodeBase (0b1000 @ dn : bits(1) @ r : bits(3)) = execute_INCDEC(dn, r)

function clause __DecodeBase (0b1001 @ dn : bits(1) @ 0b0 @ r : bits(2)) = execute_INCDEC16(dn, r)

function clause __DecodeBase (0x94) = execute_BIT_A_B()

function clause __DecodeBase (0x95) = execute_BIT_HL_n()

function clause __DecodeBase (0b1001011 @ r : bits(1)) = execute_BIT_r_n(r)

function clause __DecodeBase (0b100111 @ op : bits(2)) = execute_SC_n(op)

function clause __DecodeBase (0b10100 @ r : bits(3)) = execute_PUSH(r)

function clause __DecodeBase (0b10101 @ r : bits(3)) = execute_POP(r)

function clause __DecodeBase (0b10110 @ r : bits(3)) = execute_LD_n(r)

function clause __DecodeBase (0b101110 @ r : bits(2)) = execute_LD_rp_abs(r)

function clause __DecodeBase (0b101111 @ r : bits(2)) = execute_LD_abs_rp(r)

function clause __DecodeBase (0b110000 @ r : bits(2)) = execute_ALU16_n(0b000, r)

function clause __DecodeBase (0b110001 @ r : bits(2)) = execute_LD_rp_n(r)

function clause __DecodeBase (0b110010 @ r : bits(2)) = execute_EX_BA(r)

function clause __DecodeBase (0xCC) = execute_EX_A_B()

function clause __DecodeBase (0xCD) = execute_EX_A_HL()

function clause __DecodeBase (0b110100 @ r : bits(2)) = execute_ALU16_n(0b010, r)

function clause __DecodeBase (0b110101 @ r : bits(2)) = execute_ALU16_n(0b100, r)

function clause __DecodeBase (0b11011 @ op : bits(3)) = if op == 0b110 then execute_PACK() else if op == 0b111 then execute_UPCK() else execute_BR_n(op)

function clause __DecodeBase (0b111000 @ cc : bits(2)) = execute_CARS_cc(cc)

function clause __DecodeBase (0b111001 @ cc : bits(2)) = execute_JRS_cc(cc)

function clause __DecodeBase (0b111010 @ cc : bits(2)) = execute_CARL_cc(cc)

function clause __DecodeBase (0b111011 @ cc : bits(2)) = execute_JRL_cc(cc)

function clause __DecodeBase (0xF0) = execute_CARS()

function clause __DecodeBase (0xF1) = execute_JRS()

function clause __DecodeBase (0xF2) = execute_CARL()

function clause __DecodeBase (0xF3) = execute_JRL()

function clause __DecodeBase (0xF4) = execute_JP_HL()

function clause __DecodeBase (0xF5) = execute_DJR()

function clause __DecodeBase (0xF6) = execute_SWAP_A()

function clause __DecodeBase (0xF7) = execute_SWAP_HL()

function clause __DecodeBase (0xF8) = execute_RET()

function clause __DecodeBase (0xF9) = execute_RETE()

function clause __DecodeBase (0xFA) = execute_RETS()

function clause __DecodeBase (0xFB) = execute_CALL_abs()

function clause __DecodeBase (0xFC) = execute_INT()

function clause __DecodeBase (0xFD) = execute_JP_vec()

function clause __DecodeBase (0xFF) = execute_NOP()

function clause __DecodeCE (0b00 @ op : bits(3) @ s : bits(3)) = execute_CE_ALU(op, s)

function clause __DecodeCE (0b010 @ r : bits(2) @ st : bits(1) @ m : bits(2)) = execute_CE_LD(r, st, m)

function clause __DecodeCE (0b0110 @ d : bits(1) @ 0b0 @ m : bits(2)) = execute_CE_LD_m(0b0 @ d, m)

function clause __DecodeCE (0b011110 @ m : bits(2)) = execute_CE_LD_m(0b10, m)

function clause __DecodeCE (0b100 @ op : bits(3) @ m : bits(2)) = execute_CE_SHIFT(op, m)

function clause __DecodeCE (0b101000 @ m : bits(2)) = execute_CE_UNARY(0b0, m)

function clause __DecodeCE (0b101001 @ m : bits(2)) = execute_CE_UNARY(0b1, m)

function clause __DecodeCE (0xA8) = execute_SEP()

function clause __DecodeCE (0xAE) = execute_HALT()

function clause __DecodeCE (0xAF) = execute_SLP()

function clause __DecodeCE (0b1011 @ op : bits(2) @ r : bits(2)) = if r == 0b11 & op != 0b11 then Undefined() else execute_CE_IMM(op, r)

function clause __DecodeCE (0b1100 @ op : bits(4)) = execute_CE_REG(op)

function clause __DecodeCE (0b11010 @ st : bits(1) @ r : bits(2)) = execute_CE_ABS(st, r)

function clause __DecodeCE (0xD8) = execute_MLT()

function clause __DecodeCE (0xD9) = execute_DIV()

function clause __DecodeCE (0b1110 @ cc : bits(4)) = execute_JRS_cc2(cc)

function clause __DecodeCE (0b1111 @ cc : bits(4)) = execute_CARS_cc2(cc)

function clause __DecodeCF (0b0000 @ op : bits(2) @ s : bits(2)) = execute_CF_ALU(0b0, 0b0 @ op, s)

function clause __DecodeCF (0b000110 @ s : bits(2)) = execute_CF_ALU(0b0, 0b100, s)

function clause __DecodeCF (0b0010 @ op : bits(2) @ s : bits(2)) = execute_CF_ALU(0b1, 0b0 @ op, s)

function clause __DecodeCF (0b001110 @ s : bits(2)) = execute_CF_ALU(0b1, 0b100, s)

function clause __DecodeCF (0b01000 @ d : bits(2) @ s : bits(1)) = if d == 0b11 then Undefined() else execute_CF_ALU_X(0b000, d, s)

function clause __DecodeCF (0b01001 @ d : bits(2) @ s : bits(1)) = if d == 0b11 then Undefined() else execute_CF_ALU_X(0b010, d, s)

function clause __DecodeCF (0b0101110 @ s : bits(1)) = execute_CF_ALU_X(0b100, 0b10, s)

function clause __DecodeCF (0b0110000 @ r : bits(1)) = execute_CF_ADC_n(0b001, r)

function clause __DecodeCF (0b0110001 @ r : bits(1)) = execute_CF_ADC_n(0b011, r)

function clause __DecodeCF (0b01101 @ op : bits(2) @ 0b0) = execute_CF_SP_n(op)

function clause __DecodeCF (0b01110 @ st : bits(1) @ r : bits(2)) = execute_CF_LD_SPd(st, r)

function clause __DecodeCF (0x78) = execute_CF_LD_SP_abs(0b0)

function clause __DecodeCF (0x7C) = execute_CF_LD_SP_abs(0b1)

function clause __DecodeCF (0b101100 @ r : bits(2)) = execute_CF_PUSH8(r)

function clause __DecodeCF (0b101101 @ r : bits(2)) = execute_CF_POP8(r)

function clause __DecodeCF (0b1011100 @ e : bits(1)) = execute_PUSH_ALL(e)

function clause __DecodeCF (0b1011110 @ e : bits(1)) = execute_POP_ALL(e)

function clause __DecodeCF (0b110000 @ r : bits(2)) = execute_CF_LD_ind(0b00, 0b0, r)

function clause __DecodeCF (0b110001 @ r : bits(2)) = execute_CF_LD_ind(0b00, 0b1, r)

function clause __DecodeCF (0b11010 @ st : bits(1) @ r : bits(2)) = execute_CF_LD_ind(0b01, st, r)

function clause __DecodeCF (0b11011 @ st : bits(1) @ r : bits(2)) = execute_CF_LD_ind(0b10, st, r)

function clause __DecodeCF (0b1110 @ d : bits(2) @ s : bits(2)) = execute_CF_LD_rr(d, s)

function clause __DecodeCF (0b1111 @ op : bits(4)) = if op == 0x6 | op == 0x7 | op == 0xB | op == 0xC | op == 0xD | op == 0xF then Undefined() else execute_CF_SP(op)

end __DecodeBase

end __DecodeCE

end __DecodeCF

/** Exception entry n: CB, the return address (in PC, which the runtime
   stores in RET first) and SC pushed, the interrupt level LVL set when
   it is not 0, and PC from the vector word at 2n in bank 0; CB stays.
   Eight bus cycles, as the manual's exception sequences show. */

val Accept : bits(7) -> unit

function Accept (n) = {
    Clk = 0x0008;
    Push8(CB);
    Push16(PC);
    Push8(SC_read());
    if LVL != 0b00 then {
        FI1 = [LVL[1]];
        FI0 = [LVL[0]]
    };
    let t = Rd16(0x0000 @ n @ 0b0);
    BranchTo(t, BranchType_CALL);
    Done(8)
}

val __Accept : bits(7) -> unit

scattered function __Accept

function clause __Accept (0b0 @ n : bits(6)) = Accept(0b0 @ n)

function clause __Accept (0b1 @ n : bits(6)) = Accept(0b1 @ n)

end __Accept

/** One instruction: the page is chosen by the first byte. */

val Step : unit -> unit

function Step () = {
    let b = MemFetch(PC, 0);
    Page = if b == 0xCE then 0b01 else if b == 0xCF then 0b10 else 0b00;
    Begin();
    match Page {
        0b00 => __DecodeBase(b),
        0b01 => __DecodeCE(MemFetch(PC + 0x0001, 4)),
        _ => __DecodeCF(MemFetch(PC + 0x0001, 4))
    }
}

/*!
Notice for the parts ported from MAME (src/devices/cpu/minx):

Copyright (c) Wilbert Pol

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are
met:

1. Redistributions of source code must retain the above copyright notice,
   this list of conditions and the following disclaimer.

2. Redistributions in binary form must reproduce the above copyright
   notice, this list of conditions and the following disclaimer in the
   documentation and/or other materials provided with the distribution.

3. Neither the name of the copyright holder nor the names of its
   contributors may be used to endorse or promote products derived from
   this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS
IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR
CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/
