/*!
The NEC V30 (uPD70116, the PC-9801 CPU), variant V30, as an overlay of the
16-bit x86 base x86-16.sail: the NEC instructions of the 0F page, the REPC
and REPNC prefixes, and the places where the V30 departs from the base, as
MAME's NEC core does them with its V30 quirks on (src/devices/cpu/nec,
BSD-3-Clause, copyright-holders Bryan McPhail; see the notice at the end of
this file), from which they are ported. Part of relift, MIT licensed.

The V30 has no invalid-opcode trap: 63 and F1 take ten clocks and do nothing, FE's fields 2 to 6 do nothing, field 7 of
FF pushes like field 6 and field 1 of F6 and F7 tests. D6 is XLAT. AAM with
a zero base sets AH to FF and does not trap; AAD always multiplies by ten.
DAA, DAS, AAA and AAS keep the flags of their additions. Signed MUL and
IMUL take S, Z, P and AC from the low half added to itself; MULU keeps
them. A DIVU that fits keeps the flags of remainder minus divisor, a DIV
the S, Z and P of the quotient's magnitude with CY and AC clear, both with
V set; a signed quotient of -80h (-8000h) traps. An interrupt sets MD, the
PSW's bit 15; bits 12 to 14 read as 1. BRKEM's 8080 mode is not modelled:
MD stays 1 when the PSW is written. BRKEM, the V33 XA-mode instructions,
and the NEC floating-point extensions are not lifted.

ADD4S, SUB4S and CMP4S go round once per byte pair like a repeated string
instruction (Again), keeping the pair index, the running carry and
whether a nonzero byte was seen in BCDI, BCDCY and BCDNZ.

The clocks are the V30 column of MAME's tables for the register forms;
the base has one cost per form, so the extra clocks of memory forms are
not counted yet.
*/

register MD : bits(1)

register PreRep : bits(3)

register BCDI : bits(8)

register BCDNZ : bits(1)

register BCDCY : bits(1)

register BITFIELD : bits(64)

/** The cycle table. */

let Cost_AAA : int = 7
let Cost_AAD : int = 7
let Cost_AAM : int = 15
let Cost_ALU_AI : int = 4
let Cost_ALU_RM : int = 2
let Cost_BOUND : int = 18
let Cost_CALL : int = 24
let Cost_CALLF : int = 29
let Cost_CBW : int = 2
let Cost_CMC : int = 2
let Cost_CMPS : int = 14
let Cost_CWD : int = 4
let Cost_DAA : int = 3
let Cost_DAS : int = 3
let Cost_DEC_R : int = 2
let Cost_DIVI16 : int = 43
let Cost_DIVI8 : int = 43
let Cost_DIVU16 : int = 25
let Cost_DIVU8 : int = 25
let Cost_EA_PAIR : int = 0
let Cost_EA_REG : int = 0
let Cost_ENTER : int = 23
let Cost_ENTER_1 : int = 0
let Cost_ENTER_NEST : int = 16
let Cost_ENTER_ONE : int = 0
let Cost_ESC : int = 2
let Cost_FLAG : int = 2
let Cost_GRP1 : int = 4
let Cost_GRP3 : int = 4
let Cost_GRP3_1 : int = 4
let Cost_GRP3_2 : int = 2
let Cost_GRP3_3 : int = 2
let Cost_GRP3_4 : int = 30
let Cost_GRP3_5 : int = 47
let Cost_GRP4 : int = 2
let Cost_GRP4_1 : int = 2
let Cost_GRP4_2 : int = 16
let Cost_GRP4_3 : int = 16
let Cost_GRP4_4 : int = 13
let Cost_GRP4_5 : int = 15
let Cost_GRP4_6 : int = 4
let Cost_HLT : int = 2
let Cost_IMUL_I : int = 34
let Cost_IN : int = 9
let Cost_INC_R : int = 2
let Cost_INT : int = 50
let Cost_INT3 : int = 50
let Cost_INTO : int = 3
let Cost_INTO_1 : int = 50
let Cost_IN_DX : int = 8
let Cost_IRET : int = 39
let Cost_IRQ : int = 50
let Cost_JCC : int = 4
let Cost_JCC_1 : int = 10
let Cost_JCXZ : int = 5
let Cost_JCXZ_1 : int = 8
let Cost_JMP : int = 12
let Cost_JMPF : int = 27
let Cost_LAHF : int = 3
let Cost_LEA : int = 4
let Cost_LEAVE : int = 8
let Cost_LOOP : int = 5
let Cost_LOOPCC : int = 8
let Cost_LSEG : int = 26
let Cost_MOV_MS : int = 2
let Cost_MOV_RI16 : int = 4
let Cost_MOV_RI8 : int = 4
let Cost_MOV_RM : int = 2
let Cost_MOV_SM : int = 2
let Cost_NOP1 : int = 10
let Cost_OUT : int = 8
let Cost_OUT_DX : int = 8
let Cost_POPA : int = 43
let Cost_POPF : int = 8
let Cost_POP_M : int = 21
let Cost_POP_SEG : int = 8
let Cost_PUSHA : int = 35
let Cost_PUSHF : int = 8
let Cost_PUSH_SEG : int = 8
let Cost_REP_PREFIX : int = 2
let Cost_RET : int = 19
let Cost_RETF : int = 29
let Cost_RETF_IMM : int = 32
let Cost_SAHF : int = 3
let Cost_SALC : int = 9
let Cost_SHIFT : int = 7
let Cost_SHIFT1 : int = 6
let Cost_STOS : int = 4
let Cost_STRING : int = 8
let Cost_TEST_AI : int = 4
let Cost_TEST_RM : int = 2
let Cost_TRAP : int = 50
let Cost_WAIT : int = 5
let Cost_XCHG_A : int = 3
let Cost_XCHG_A_1 : int = 3
let Cost_XCHG_RM : int = 3
let Cost_XLAT : int = 9

let Cost_BCD : int = 7
let Cost_BCD_ROUND : int = 19
let Cost_ROL4 : int = 13
let Cost_ROR4 : int = 17
let Cost_BRKEM : int = 50
/** The profile. */

function PSW_read () = MD @ 0b111 @ V @ DIR @ IE @ BRK @ S @ Z @ 0b0 @ AC @ 0b0 @ P @ 0b1 @ CY

function PSW_write (v) = {
    CY = [v[0]];
    P = [v[2]];
    AC = [v[4]];
    Z = [v[6]];
    S = [v[7]];
    BRK = [v[8]];
    IE = [v[9]];
    DIR = [v[10]];
    V = [v[11]];
    MD = 0b1
}

function IntFlags () = {
    MD = 0b1;
    IE = 0b0;
    BRK = 0b0
}

function Invalid () = {
    Tick(Cost_NOP1);
    Done()
}

function RegAddr (r) = {
    EASeg = Seg(SR_DS);
    EAOff = R16(RegF)
}

function Grp4Byte () = false

function Grp4Seven () = {
    Tick(Cost_GRP4_6);
    Push(GetMem(2, 0x0000));
    Done()
}

function MulFlags () = ()

function MulI (x, y, sz) = {
    let r = mult_bits(SignExtend(Sx(x, sz), 32), SignExtend(Sx(y, sz), 32));
    let t : bits(32) = if sz == 1 then SignExtend(r[7 .. 0], 32) else SignExtend(r[15 .. 0], 32);
    let low : bits(16) = Tr(r[15 .. 0], sz);
    let f = Add(low, low, 0b0, sz);
    CY = Bit(r != t);
    V = Bit(r != t);
    r
}

/** DAA and DAS: both steps' flags, the high step decided on the original
   AL, AC and CY, V from either step. */

function execute_DAA (neg : bits(1)) -> unit = {
    Prefixes(false);
    Tick(if neg == 0b1 then Cost_DAS else Cost_DAA);
    let al : bits(8) = AX[7 .. 0];
    let low : bool = AC == 0b1 | unsigned(al[3 .. 0]) > 9;
    let high : bool = CY == 0b1 | unsigned(al) > (if AC == 0b1 then 159 else 153);
    let s : bits(16) = if low then 0x0006 else 0x0000;
    var a : bits(16) = if neg == 0b1 then Sub(ZeroExtend(al, 16), s, 0b0, 1) else Add(ZeroExtend(al, 16), s, 0b0, 1);
    if high then {
        let o = V;
        a = if neg == 0b1 then Sub(a, 0x0060, 0b0, 1) else Add(a, 0x0060, 0b0, 1);
        V = V | o
    };
    AC = Bit(low);
    CY = Bit(high);
    AX = AX[15 .. 8] @ a[7 .. 0];
    Done()
}

/** AAA and AAS: S, Z, P and V of the whole byte, before AL is masked. */

function execute_AAA (neg : bits(1)) -> unit = {
    Prefixes(false);
    Tick(Cost_AAA);
    let al : bits(8) = AX[7 .. 0];
    let adj : bool = AC == 0b1 | unsigned(al[3 .. 0]) > 9;
    let ah : bits(8) = if adj then (if neg == 0b1 then AX[15 .. 8] - 0x01 else AX[15 .. 8] + 0x01) else AX[15 .. 8];
    let s : bits(16) = if adj then 0x0006 else 0x0000;
    let r = if neg == 0b1 then Sub(ZeroExtend(al, 16), s, 0b0, 1) else Add(ZeroExtend(al, 16), s, 0b0, 1);
    AC = Bit(adj);
    CY = Bit(adj);
    AX = ah @ 0x0 @ r[3 .. 0];
    Done()
}

/** AAM: a zero base gives AH FF and keeps AL. */

function execute_AAM () -> unit = {
    Prefixes(false);
    Tick(Cost_AAM);
    let i = Imm8();
    if i == 0x00 then {
        AX = 0xFF @ AX[7 .. 0]
    } else {
        let al : int = unsigned(AX[7 .. 0]);
        let q : int = tdiv_int(al, unsigned(i));
        let r : int = tmod_int(al, unsigned(i));
        AX = get_slice_int(8, q, 0) @ get_slice_int(8, r, 0)
    };
    SetSZP(ZeroExtend(AX[7 .. 0], 16), 1);
    CY = 0b0;
    AC = 0b0;
    Done()
}

/** AAD: always base ten, the flags of the addition. */

function execute_AAD () -> unit = {
    Prefixes(false);
    Tick(Cost_AAD);
    let i = Imm8();
    let m = MulU(ZeroExtend(AX[15 .. 8], 16), 0x000A, 1);
    let r = Add(ZeroExtend(AX[7 .. 0], 16), ZeroExtend(m[7 .. 0], 16), 0b0, 1);
    AX = 0x00 @ r[7 .. 0];
    Done()
}

/** F6 and F7 with the V30's multiply and divide flags. */

function execute_GRP3 (sz : int) -> unit = {
    Prefixes(false);
    ModRM(false);
    let m = GetMem(sz, 0x0000);
    match RegF {
        0b000 => {
            Tick(Cost_GRP3);
            let r = Logic(m & ImmSz(sz), sz);
            Done()
        },
        0b001 => {
            Tick(Cost_GRP3_1);
            let r = Logic(m & ImmSz(sz), sz);
            Done()
        },
        0b010 => {
            Tick(Cost_GRP3_2);
            SetMem(Tr(not_vec(m), sz), sz);
            Done()
        },
        0b011 => {
            Tick(Cost_GRP3_3);
            SetMem(Neg(m, sz), sz);
            Done()
        },
        0b100 => {
            Tick(Cost_GRP3_4);
            let r = MulU(Acc(sz), m, sz);
            if sz == 1 then AX = r[15 .. 0] else {
                AX = r[15 .. 0];
                DX = r[31 .. 16]
            };
            Done()
        },
        0b101 => {
            Tick(Cost_GRP3_5);
            let r = MulI(Acc(sz), m, sz);
            if sz == 1 then AX = r[15 .. 0] else {
                AX = r[15 .. 0];
                DX = r[31 .. 16]
            };
            Done()
        },
        0b110 => {
            Tick(if sz == 1 then Cost_DIVU8 else Cost_DIVU16);
            let x : int = if sz == 1 then unsigned(AX) else unsigned(DX @ AX);
            let y : int = unsigned(Tr(m, sz));
            let zero : bool = y == 0;
            let one : int = if zero then 1 else y;
            let q : int = tdiv_int(x, one);
            let r : int = tmod_int(x, one);
            let qb : bits(64) = get_slice_int(64, q, 0);
            let rb : bits(64) = get_slice_int(64, r, 0);
            let big : bool = if sz == 1 then qb[63 .. 8] != sail_zeros(56) else qb[63 .. 16] != sail_zeros(48);
            if Decide(zero | big) then {
                CY = 0b0;
                V = 0b0;
                Trap(0x00)
            } else {
                let f = Sub(Tr(rb[15 .. 0], sz), Tr(m, sz), 0b0, sz);
                V = 0b1;
                if sz == 1 then AX = rb[7 .. 0] @ qb[7 .. 0] else {
                    AX = qb[15 .. 0];
                    DX = rb[15 .. 0]
                };
                Done()
            }
        },
        0b111 => {
            Tick(if sz == 1 then Cost_DIVI8 else Cost_DIVI16);
            let x : int = if sz == 1 then signed(AX) else signed(DX @ AX);
            let y : int = signed(Sx(m, sz));
            let zero : bool = y == 0;
            let one : int = if zero then 1 else y;
            let q : int = tdiv_int(x, one);
            let r : int = tmod_int(x, one);
            let lim : int = if sz == 1 then 127 else 32767;
            let big : bool = q > lim | q < 0 - lim;
            if Decide(zero | big) then {
                CY = 0b0;
                V = 0b0;
                Trap(0x00)
            } else {
                let qb : bits(64) = get_slice_int(64, q, 0);
                let rb : bits(64) = get_slice_int(64, r, 0);
                let mag : int = if q < 0 then 0 - q else q;
                SetSZP(get_slice_int(16, mag, 0), sz);
                CY = 0b0;
                AC = 0b0;
                V = 0b1;
                if sz == 1 then AX = rb[7 .. 0] @ qb[7 .. 0] else {
                    AX = qb[15 .. 0];
                    DX = rb[15 .. 0]
                };
                Done()
            }
        }
    }
}

/** The ESC opcodes read their memory operand. */

function execute_ESC () -> unit = {
    Prefixes(false);
    Tick(Cost_ESC);
    ModRM(false);
    let m = GetMem(1, 0x0000);
    Done()
}

/** Carry-repeat applies the post-round condition to CMPS and SCAS.
    MOVS, STOS and LODS exhaust the count regardless of carry. */

function execute_STRING (kind : int, sz : int) -> unit = {
    Prefixes(true);
    Tick(if kind == 3 then Cost_CMPS else if kind == 4 | kind == 5 then Cost_STOS else Cost_STRING);
    if PreRep == 0b000 then {
        let c = StrRound(kind, sz);
        Done()
    } else if Decide(CX != 0x0000) then {
        let c = StrRound(kind, sz);
        CX = CX - 0x0001;
        let matches : bool = if PreRep == 0b001 then Z == 0b0 else
            if PreRep == 0b010 then Z == 0b1 else
            if PreRep == 0b011 then CY == 0b0 else CY == 0b1;
        let more : bool = CX != 0x0000 & (not_bool(c) | matches);
        REP = Bit(more);
        Again(more);
        Done()
    } else Done()
}

/** TEST1, CLR1, SET1 and NOT1 of bit CL (10 to 17) or of an immediate
   bit (18 to 1F) of a byte or word r/m. */

function NecBit (op : bits(8)) -> unit = {
    let sz : int = if op[0] == bitone then 2 else 1;
    let kind : bits(2) = op[2 .. 1];
    let imm : bool = op[3] == bitone;
    ModRM(false);
    let m = GetMem(sz, 0x0000);
    let src : bits(8) = if imm then Imm8() else CX[7 .. 0];
    let n : int = if sz == 1 then unsigned(src[2 .. 0]) else unsigned(src[3 .. 0]);
    let b : bits(16) = sail_shiftleft(0x0001, n);
    match kind {
        0b00 => {
            Tick(if imm then 4 else 3);
            AC = 0b0;
            SetSZP(m & b, sz);
            CY = 0b0;
            V = 0b0
        },
        0b01 => {
            Tick(if imm then 6 else 5);
            SetMem(m & not_vec(b), sz)
        },
        0b10 => {
            Tick(if imm then 5 else 4);
            SetMem(m | b, sz)
        },
        0b11 => {
            Tick(if imm then 5 else 4);
            SetMem(xor_vec(m, b), sz)
        }
    };
    Done()
}

/** ADD4S (0), SUB4S (1) and CMP4S (2): (CL + 1) / 2 packed BCD byte pairs
   from DS:IX (the source) and ES:IY (the destination, written but by
   CMP4S), one pair per round. */

/** A packed BCD byte as a binary number, each digit times its weight
   whatever its value (A to F count as 10 to 15). */

val Dec2 : bits(16) -> bits(10)

function Dec2 (x) = {
    let h : bits(10) = ZeroExtend(x[7 .. 4], 10);
    let l : bits(10) = ZeroExtend(x[3 .. 0], 10);
    sail_shiftleft(h, 3) + sail_shiftleft(h, 1) + l
}

function BcdFlags () -> unit = {
    let c = BCDCY;
    let zero : bool = BCDNZ == 0b0 & c == 0b0;
    Z = Bit(zero);
    P = Bit(zero);
    S = c;
    CY = c;
    AC = c;
    V = 0b0
}

function NecBcd (kind : int) -> unit = {
    Prefixes(true);
    let first : bool = REP == 0b0;
    BCDI = if first then 0x00 else BCDI;
    BCDNZ = if first then 0b0 else BCDNZ;
    BCDCY = if first then 0b0 else BCDCY;
    let n9 : bits(9) = (0b0 @ CX[7 .. 0]) + 0b000000001;
    let cnt : bits(8) = n9[8 .. 1];
    if Decide(unsigned(BCDI) < unsigned(cnt)) then {
        Tick(Cost_BCD_ROUND);
        let si = SI + ZeroExtend(BCDI, 16);
        let di = DI + ZeroExtend(BCDI, 16);
        let src = RdB(Seg(SR_DS), si);
        let dst = RdB(SR_ES, di);
        let (bcd, carry) = if kind == 2 then {
            let lhs : bits(10) = Dec2(dst);
            let rhs : bits(10) = Dec2(src);
            let cin : bits(10) = ZeroExtend(BCDCY, 10);
            let sum : bits(10) = if kind == 0 then lhs + rhs + cin else lhs - rhs - cin;
            let carry : bool = if kind == 0 then unsigned(sum) > 99 else sum[9] == bitone;
            let m1 : bits(10) = if kind == 0 then sum else (if carry then sum + 0b0001100100 else sum);
            let m2 : bits(10) = if unsigned(m1) > 99 then m1 - 0b0001100100 else m1;
            let m3 : bits(10) = if unsigned(m2) > 99 then m2 - 0b0001100100 else m2;
            let res : bits(10) = if unsigned(m3) > 99 then m3 - 0b0001100100 else m3;
            let q : bits(20) = sail_shiftright(mult_bits(ZeroExtend(res, 20), 0x000CD), 11);
            let r : bits(10) = res - mult_bits(q[9 .. 0], 0b0000001010);
            let bcd : bits(8) = q[3 .. 0] @ r[3 .. 0];
            (bcd, carry)
        } else {
            let d : bits(9) = ZeroExtend(dst[7 .. 0], 9);
            let s : bits(9) = ZeroExtend(src[7 .. 0], 9);
            let ci : bits(9) = ZeroExtend(BCDCY, 9);
            let dl : bits(5) = ZeroExtend(dst[3 .. 0], 5);
            let sl : bits(5) = ZeroExtend(src[3 .. 0], 5);
            let cl : bits(5) = ZeroExtend(BCDCY, 5);
            let raw = if kind == 0 then d + s + ci else d - s - ci;
            let low = if kind == 0 then dl + sl + cl else dl - sl - cl;
            let loborrow : bool = kind != 0 & low[4] == bitone;
            let adjust : bool = if kind == 0 then unsigned(low) > 9 else loborrow | unsigned(raw[3 .. 0]) > 9;
            let limit : int = if loborrow then 159 else 153;
            let carry : bool = unsigned(raw) > limit;
            let delta : bits(8) = (if adjust then 0x06 else 0x00) + (if carry then 0x60 else 0x00);
            let bcd : bits(8) = if kind == 0 then raw[7 .. 0] + delta else raw[7 .. 0] - delta;
            (bcd, carry)
        };
        if kind != 2 then Wr(SR_ES, di, ZeroExtend(bcd, 16), 1);
        BCDNZ = BCDNZ | Bit(unsigned(bcd) > 0);
        BCDCY = Bit(carry);
        BCDI = BCDI + 0x01;
        let more : bool = unsigned(BCDI) < unsigned(cnt);
        let last : bool = unsigned(cnt) < unsigned(BCDI) + 1;
        REP = Bit(more);
        SpendIf(last, Cost_BCD, unsigned(Clk));
        BcdFlags();
        Again(more);
        Done()
    } else {
        Tick(Cost_BCD);
        BcdFlags();
        REP = 0b0;
        Done()
    }
}

/** ROL4 (28) and ROR4 (2A): rotate a BCD digit through AL's low nibble
   and a byte r/m; the V30 leaves AL as noted in MAME. */

function NecRol4 () -> unit = {
    Tick(Cost_ROL4);
    ModRM(false);
    let m = GetMem(1, 0x0000);
    let al : bits(8) = AX[7 .. 0];
    SetMem(ZeroExtend(m[3 .. 0] @ al[3 .. 0], 16), 1);
    AX = AX[15 .. 8] @ al[3 .. 0] @ m[7 .. 4];
    Done()
}

function NecRor4 () -> unit = {
    Tick(Cost_ROR4);
    ModRM(false);
    let m = GetMem(1, 0x0000);
    let al : bits(8) = AX[7 .. 0];
    SetMem(ZeroExtend(al[3 .. 0] @ m[7 .. 4], 16), 1);
    AX = AX[15 .. 8] @ m[7 .. 0];
    Done()
}

/** The flags of INS and EXT, from the end bit position. */

function FieldFlags (pos : int, len : int, ext : bool) -> unit = {
    let e : int = pos + len - (if ext then 1 else 0);
    let b : bits(8) = get_slice_int(8, if e < 16 then e else e - 32, 0);
    SetSZP(ZeroExtend(b, 16), 1);
    Z = Bit(e == 15);
    CY = Bit(e >= 16);
    AC = 0b0;
    V = 0b0
}

/** INS (31 reg, 39 imm4): the low len bits of AW into the bit field at
   ES:IY bit pos (pos the r/m byte's low nibble, len the reg byte's or the
   immediate's low nibble plus 1), going on into the next word; the r/m
   byte gets the end position. Where it aliases AL or AH, that write
   contributes to the AW used as the insertion source. */

function NecIns (imm : bool) -> unit = {
    ModRM(false);
    let posb : bits(8) = R8(Rm);
    let lenb : bits(8) = if imm then Imm8() else R8(RegF);
    let endb : bits(8) = get_slice_int(8, tmod_int(unsigned(posb[3 .. 0]) + unsigned(lenb[3 .. 0]) + 1, 16), 0);
    let acc : bits(16) = if Rm == 0b000 then AX[15 .. 8] @ endb else
        if Rm == 0b100 then endb @ AX[7 .. 0] else AX;
    BITFIELD = 0x0000 @ acc @ DI @ posb @ lenb;
    let start : bits(16) = BITFIELD[31 .. 16];
    let pos : int = unsigned(BITFIELD[11 .. 8]);
    let len : int = unsigned(BITFIELD[3 .. 0]) + 1;
    Tick(if imm then 87 else 113);
    SpendIf(if imm then start[0] == bitone else start[0] == bitzero, if imm then 16 else 4, unsigned(Clk));
    let mask : bits(32) = sail_shiftleft(0x00000001, len) - 0x00000001;
    let ax : bits(32) = ZeroExtend(BITFIELD[47 .. 32], 32);
    let w = RdW(SR_ES, start);
    let keep : bits(32) = not_vec(sail_shiftleft(mask, pos));
    let put : bits(32) = sail_shiftleft(ax & mask, pos);
    let nw : bits(32) = (ZeroExtend(w, 32) & keep) | put;
    Wr(SR_ES, start, nw[15 .. 0], 2);
    let next = start + 0x0002;
    if Decide(pos + len > 16) then {
        let n : int = len - (16 - pos);
        let m2 : bits(32) = sail_shiftleft(0x00000001, n) - 0x00000001;
        let w2 = RdW(SR_ES, next);
        let hi : bits(32) = sail_shiftright(ax, 16 - pos) & m2;
        let nw2 : bits(32) = (ZeroExtend(w2, 32) & not_vec(m2)) | hi;
        Wr(SR_ES, next, nw2[15 .. 0], 2)
    };
    DI = if pos + len >= 16 then next else start;
    let endp : bits(8) = get_slice_int(8, tmod_int(pos + len, 16), 0);
    R8_write(Rm, endp);
    FieldFlags(pos, len, false);
    Done()
}

/** EXT (33 reg, 3B imm4): AW gets the len-bit field at DS:IX bit pos,
   going on into the next word; the r/m byte gets the end position unless
   AW overwrites it. With AL the extraction is the entire word and IX
   advances; with AH it gives zero without advancing IX. */

function NecExt (imm : bool) -> unit = {
    ModRM(false);
    let posb : bits(8) = R8(Rm);
    let lenb : bits(8) = if imm then Imm8() else R8(RegF);
    Tick(if imm then 44 else 55);
    SpendIf(SI[0] == bitone, if imm then 8 else 4, unsigned(Clk));
    let w = RdW(Seg(SR_DS), SI);
    BITFIELD = 0x0000 @ w @ SI @ posb @ lenb;
    let start : bits(16) = BITFIELD[31 .. 16];
    let rawpos : int = unsigned(BITFIELD[11 .. 8]);
    let rawlen : int = unsigned(BITFIELD[3 .. 0]) + 1;
    let al : bool = Rm == 0b000;
    let ah : bool = Rm == 0b100;
    let pos : int = if al | ah then 0 else rawpos;
    let len : int = if al then 16 else if ah then 0 else rawlen;
    let mask : bits(32) = sail_shiftleft(0x00000001, len) - 0x00000001;
    var v : bits(32) = sail_shiftright(ZeroExtend(BITFIELD[47 .. 32], 32), pos);
    let next = start + 0x0002;
    if Decide(pos + len > 16) then {
        let w2 = RdW(Seg(SR_DS), next);
        v = v | sail_shiftleft(ZeroExtend(w2, 32), 16 - pos)
    };
    SI = if pos + len >= 16 then next else start;
    let f : bits(32) = v & mask;
    AX = f[15 .. 0];
    let endp : bits(8) = get_slice_int(8, tmod_int(pos + len, 16), 0);
    if not_bool(al | ah) then R8_write(Rm, endp);
    FieldFlags(rawpos, rawlen, true);
    Done()
}

/** The native NEC `0F` opcode page. */

val __DecodeNec : bits(8) -> unit

scattered function __DecodeNec

function clause __DecodeNec (0x1 @ rest : bits(4)) = {
    Prefixes(false);
    NecBit(0x1 @ rest)
}

function clause __DecodeNec (0x20) = NecBcd(0)

function clause __DecodeNec (0x22) = NecBcd(1)

function clause __DecodeNec (0x26) = NecBcd(2)

function clause __DecodeNec (0x28) = { Prefixes(false); NecRol4() }

function clause __DecodeNec (0x2A) = { Prefixes(false); NecRor4() }

function clause __DecodeNec (0x31) = { Prefixes(false); NecIns(false) }

function clause __DecodeNec (0x33) = { Prefixes(false); NecExt(false) }

function clause __DecodeNec (0x39) = { Prefixes(false); NecIns(true) }

function clause __DecodeNec (0x3B) = { Prefixes(false); NecExt(true) }

end __DecodeNec

function clause __DecodeBase (0xD6) = execute_XLAT()

/*!
Notice for the parts ported from MAME (src/devices/cpu/nec):

Copyright (c) Bryan McPhail and the MAME contributors.
Licensed under the BSD-3-Clause license:

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are
met:

1. Redistributions of source code must retain the above copyright
notice, this list of conditions and the following disclaimer.

2. Redistributions in binary form must reproduce the above copyright
notice, this list of conditions and the following disclaimer in the
documentation and/or other materials provided with the distribution.

3. Neither the name of the copyright holder nor the names of its
contributors may be used to endorse or promote products derived from
this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
"AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/