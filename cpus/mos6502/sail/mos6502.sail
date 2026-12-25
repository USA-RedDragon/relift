/*!
The MOS Technology 6502 (NMOS) instruction set: all 256 opcodes, the
undocumented ones included (LAX SAX DCP ISC SLO RLA SRE RRA ANC ALR ARR
SBX LAS ANE LXA SHA SHX SHY TAS and the NOPs; JAM stops the CPU), and the
interrupt entries (IRQ, NMI, RESET; BRK shares their sequence). Part of
relift, MIT licensed; our own work from the MOS MCS6500 hardware and
programming manuals, the 6502.org documents on decimal mode and the
undocumented opcodes ("64doc", "NMOS 6510 Unintended Opcodes"), and
visual6502 facts.

State: A, X, Y, S, the flags N V D I Z C one bit each (bits 7, 6, 3, 2, 1
and 0 of P; bit 5 reads as 1 and B exists only on the stack), PC (the
address of the instruction, and in an interrupt entry the address it
returns to) and EA, the address latch: an address a template computes from
bus reads before a Decide, kept as state so the blocks after the decision
read it.

Every bus cycle is a cut call with its cycle number (from 0, the opcode
fetch): MemFetch for the instruction's own bytes, MemRead and MemWrite for
every other cycle, the dummy reads and the first write of a
read-modify-write included. MemOperand is an instruction byte read when
the instruction runs, for JSR in page 1, whose pushes may overwrite its
own high address byte before it is fetched. Cycles gives the total.
BranchTo is a control transfer; an instruction without one goes on to the
next. Decide marks a
condition on which the bus cycles depend (a page crossing, a branch
taken): the lifter ends the block there and lifts the taken path as a
block of its own, so the taken path uses only registers (EA included),
the instruction's bytes and PC, and the path not taken makes no bus
access after it. JAM, Stop and Wait are the per-CPU layer's stops (JAM, WDC STP and
WAI). Variant is the CPU, a lift-time value: `__Decode6502` is the NMOS
6502 (and 6507), `__Decode65C02` the 65C02 family, whose clauses test it
where the members differ.

The unstable opcodes follow SingleStepTests 65x02: ANE and LXA with the
constant 0xEE, SHA SHX SHY TAS storing the value AND the high address byte
plus one, which becomes the high address byte on a page crossing.
*/

default Order dec

$include <prelude.sail>

register A : bits(8)
register X : bits(8)
register Y : bits(8)
register S : bits(8)
register FN : bits(1)
register FV : bits(1)
register FD : bits(1)
register FI : bits(1)
register FZ : bits(1)
register FC : bits(1)
register EA : bits(16)
register PC : bits(16)
register DL : bits(8)

/** Lift-time value of the model: the CPU, fixed per template set. 0 NMOS
   6502, 1 65SC02 and Synertek 65C02, 2 Rockwell 65C02, 3 WDC 65C02, 4
   HuC6280. */
register Variant : bits(8)

/** Lift-time value of the model: the address of the next instruction byte. */
register FetchAddr : bits(16)

enum BranchType = {BranchType_JMP, BranchType_CALL, BranchType_RET}

val MemFetch : (bits(16), int) -> bits(8)

val MemOperand : (bits(16), int) -> bits(8)

val MemRead : (bits(16), int) -> bits(8)

val MemWrite : (bits(16), bits(8), int) -> unit

val Cycles : int -> unit

val BranchTo : (bits(16), BranchType) -> unit

val Decide : bool -> bool

val Jam : unit -> unit

val Stop : unit -> unit

val Wait : unit -> unit

val ZeroExtend : forall 'n 'm, 'm >= 'n. (bits('n), int('m)) -> bits('m)

function ZeroExtend (x, m) = sail_zero_extend(x, m)

val SignExtend : forall 'n 'm, 'm >= 'n. (bits('n), int('m)) -> bits('m)

function SignExtend (x, m) = sail_sign_extend(x, m)

val Bit : bool -> bits(1)

function Bit (b) = if b then 0b1 else 0b0

val Begin : unit -> unit

function Begin () = {
    let op = MemFetch(PC, 0);
    FetchAddr = PC + 0x0001
}

val Fetch : int -> bits(8)

function Fetch (k) = {
    let v = MemFetch(FetchAddr, k);
    FetchAddr = FetchAddr + 0x0001;
    v
}

val Rd : (bits(16), int) -> bits(8)

function Rd (a, k) = MemRead(a, k)

val Wr : (bits(16), bits(8), int) -> unit

function Wr (a, v, k) = MemWrite(a, v, k)

val Stack : unit -> bits(16)

function Stack () = 0x01 @ S

val SetNZ : bits(8) -> unit

function SetNZ (v) = {
    FN = [v[7]];
    FZ = Bit(v == 0x00)
}

val P_read : bits(1) -> bits(8)

function P_read (b) = FN @ FV @ 0b1 @ b @ FD @ FI @ FZ @ FC

val P_write : bits(8) -> unit

function P_write (v) = {
    FN = [v[7]];
    FV = [v[6]];
    FD = [v[3]];
    FI = [v[2]];
    FZ = [v[1]];
    FC = [v[0]]
}

/** ADC and SBC, binary or NMOS decimal. In decimal mode ADC takes Z from
   the binary sum and N and V from the high digit before its adjustment;
   SBC takes every flag from the binary difference. */

val Adc : bits(8) -> unit

function Adc (m) = {
    let c : bits(9) = ZeroExtend(FC, 9);
    let bin : bits(9) = ZeroExtend(A, 9) + ZeroExtend(m, 9) + c;
    if FD == 0b1 then {
        let lo0 : bits(8) = ZeroExtend(A[3 .. 0], 8) + ZeroExtend(m[3 .. 0], 8) + ZeroExtend(FC, 8);
        let lo : bits(8) = if unsigned(lo0) > 9 then lo0 + 0x06 else lo0;
        let hc : bits(8) = if unsigned(lo) > 15 then 0x01 else 0x00;
        let hi0 : bits(8) = ZeroExtend(A[7 .. 4], 8) + ZeroExtend(m[7 .. 4], 8) + hc;
        FZ = Bit(bin[7 .. 0] == 0x00);
        FN = [hi0[3]];
        FV = [(not_vec(xor_vec(A, m)) & xor_vec(A, hi0[3 .. 0] @ 0x0))[7]];
        let hi : bits(8) = if unsigned(hi0) > 9 then hi0 + 0x06 else hi0;
        FC = Bit(unsigned(hi) > 15);
        A = hi[3 .. 0] @ lo[3 .. 0]
    } else {
        let r = bin[7 .. 0];
        FC = [bin[8]];
        FV = [(not_vec(xor_vec(A, m)) & xor_vec(A, r))[7]];
        SetNZ(r);
        A = r
    }
}

val Sbc : bits(8) -> unit

function Sbc (m) = {
    let b : bits(9) = ZeroExtend(not_vec(FC), 9);
    let bin : bits(9) = ZeroExtend(A, 9) - ZeroExtend(m, 9) - b;
    let r = bin[7 .. 0];
    let a = A;
    FC = not_vec([bin[8]]);
    FV = [(xor_vec(a, m) & xor_vec(a, r))[7]];
    SetNZ(r);
    if FD == 0b1 then {
        let lo0 : bits(8) = ZeroExtend(a[3 .. 0], 8) - ZeroExtend(m[3 .. 0], 8) - b[7 .. 0];
        let neg = lo0[7] == bitone;
        let lo : bits(8) = if neg then lo0 - 0x06 else lo0;
        let hb : bits(8) = if neg then 0x01 else 0x00;
        let hi0 : bits(8) = ZeroExtend(a[7 .. 4], 8) - ZeroExtend(m[7 .. 4], 8) - hb;
        let hi : bits(8) = if hi0[7] == bitone then hi0 - 0x06 else hi0;
        A = hi[3 .. 0] @ lo[3 .. 0]
    } else {
        A = r
    }
}

val Compare : (bits(8), bits(8)) -> unit

function Compare (r, m) = {
    let d : bits(9) = ZeroExtend(r, 9) - ZeroExtend(m, 9);
    FC = not_vec([d[8]]);
    SetNZ(d[7 .. 0])
}

/** The read operations: 0 LDA 1 LDX 2 LDY 3 EOR 4 AND 5 ORA 6 ADC 7 SBC
   8 CMP 9 CPX 10 CPY 11 BIT 12 LAX 13 NOP 14 LAS 15 ANC 16 ALR 17 ARR
   18 ANE 19 SBX 20 LXA. */

val ReadOp : (bits(8), bits(8)) -> unit

function ReadOp (op, v) = match op {
    0x00 => { A = v; SetNZ(v) },
    0x01 => { X = v; SetNZ(v) },
    0x02 => { Y = v; SetNZ(v) },
    0x03 => { A = xor_vec(A, v); SetNZ(A) },
    0x04 => { A = A & v; SetNZ(A) },
    0x05 => { A = A | v; SetNZ(A) },
    0x06 => Adc(v),
    0x07 => Sbc(v),
    0x08 => Compare(A, v),
    0x09 => Compare(X, v),
    0x0A => Compare(Y, v),
    0x0B => {
        FN = [v[7]];
        FV = [v[6]];
        FZ = Bit((A & v) == 0x00)
    },
    0x0C => { A = v; X = v; SetNZ(v) },
    0x0D => (),
    0x0E => {
        let r = v & S;
        A = r;
        X = r;
        S = r;
        SetNZ(r)
    },
    0x0F => {
        A = A & v;
        SetNZ(A);
        FC = [A[7]]
    },
    0x10 => {
        let t = A & v;
        FC = [t[0]];
        A = 0b0 @ t[7 .. 1];
        SetNZ(A)
    },
    0x11 => Arr(v),
    0x12 => {
        A = (A | 0xEE) & X & v;
        SetNZ(A)
    },
    0x13 => {
        let d : bits(9) = ZeroExtend(A & X, 9) - ZeroExtend(v, 9);
        FC = not_vec([d[8]]);
        X = d[7 .. 0];
        SetNZ(X)
    },
    _ => {
        let r = (A | 0xEE) & v;
        A = r;
        X = r;
        SetNZ(r)
    }
}

/** ARR: AND, then ROR through C; in decimal mode the NMOS adjustment. */

val Arr : bits(8) -> unit

function Arr (v) = {
    let t = A & v;
    let r = FC @ t[7 .. 1];
    if FD == 0b1 then {
        FN = FC;
        FZ = Bit(r == 0x00);
        FV = [xor_vec(t, r)[6]];
        let lo : bits(8) = if unsigned(t[3 .. 0]) + unsigned([t[0]]) > 5 then r[7 .. 4] @ (r[3 .. 0] + 0x6) else r;
        let up : bool = unsigned(t[7 .. 4]) + unsigned([t[4]]) > 5;
        FC = Bit(up);
        A = if up then lo + 0x60 else lo
    } else {
        SetNZ(r);
        FC = [r[6]];
        FV = xor_vec([r[6]], [r[5]]);
        A = r
    }
}

/** The read-modify-write operations: 0 ASL 1 LSR 2 ROL 3 ROR 4 INC 5 DEC
   6 SLO 7 RLA 8 SRE 9 RRA 10 DCP 11 ISC. */

val RmwOp : (bits(8), bits(8)) -> bits(8)

function RmwOp (op, v) = match op {
    0x00 => { FC = [v[7]]; let r = v[6 .. 0] @ 0b0; SetNZ(r); r },
    0x01 => { FC = [v[0]]; let r = 0b0 @ v[7 .. 1]; SetNZ(r); r },
    0x02 => { let r = v[6 .. 0] @ FC; FC = [v[7]]; SetNZ(r); r },
    0x03 => { let r = FC @ v[7 .. 1]; FC = [v[0]]; SetNZ(r); r },
    0x04 => { let r = v + 0x01; SetNZ(r); r },
    0x05 => { let r = v - 0x01; SetNZ(r); r },
    0x06 => { FC = [v[7]]; let r = v[6 .. 0] @ 0b0; A = A | r; SetNZ(A); r },
    0x07 => { let r = v[6 .. 0] @ FC; FC = [v[7]]; A = A & r; SetNZ(A); r },
    0x08 => { FC = [v[0]]; let r = 0b0 @ v[7 .. 1]; A = xor_vec(A, r); SetNZ(A); r },
    0x09 => { let r = FC @ v[7 .. 1]; FC = [v[0]]; Adc(r); r },
    0x0A => { let r = v - 0x01; Compare(A, r); r },
    _ => { let r = v + 0x01; Sbc(r); r }
}

/** Addressing: 0 immediate 1 zp 2 zp,X 3 zp,Y 4 abs 5 abs,X 6 abs,Y
   7 (zp,X) 8 (zp),Y. EAW gives the address and the cycle of the access
   for a write or read-modify-write, after the dummy reads of indexing
   (abs,X, abs,Y and (zp),Y always read the address before the high byte
   is fixed). */

val EAW : bits(8) -> (bits(16), int)

function EAW (mode) = match mode {
    0x01 => {
        let z = Fetch(1);
        (0x00 @ z, 2)
    },
    0x02 => {
        let z = Fetch(1);
        let _ = Rd(0x00 @ z, 2);
        (0x00 @ (z + X), 3)
    },
    0x03 => {
        let z = Fetch(1);
        let _ = Rd(0x00 @ z, 2);
        (0x00 @ (z + Y), 3)
    },
    0x04 => {
        let lo = Fetch(1);
        let hi = Fetch(2);
        (hi @ lo, 3)
    },
    0x05 => {
        let lo = Fetch(1);
        let hi = Fetch(2);
        let _ = Rd(hi @ (lo + X), 3);
        ((hi @ lo) + ZeroExtend(X, 16), 4)
    },
    0x06 => {
        let lo = Fetch(1);
        let hi = Fetch(2);
        let _ = Rd(hi @ (lo + Y), 3);
        ((hi @ lo) + ZeroExtend(Y, 16), 4)
    },
    0x07 => {
        let z = Fetch(1);
        let _ = Rd(0x00 @ z, 2);
        let p = z + X;
        let lo = Rd(0x00 @ p, 3);
        let hi = Rd(0x00 @ (p + 0x01), 4);
        (hi @ lo, 5)
    },
    _ => {
        let z = Fetch(1);
        let lo = Rd(0x00 @ z, 2);
        let hi = Rd(0x00 @ (z + 0x01), 3);
        let _ = Rd(hi @ (lo + Y), 4);
        ((hi @ lo) + ZeroExtend(Y, 16), 5)
    }
}

val execute_READ : (bits(8), bits(8)) -> unit

function execute_READ (mode, op) = match mode {
    0x00 => {
        ReadOp(op, Fetch(1));
        Cycles(2)
    },
    0x05 => ReadIndexed(op, X),
    0x06 => ReadIndexed(op, Y),
    0x08 => {
        let z = Fetch(1);
        let lo = Rd(0x00 @ z, 2);
        let hi = Rd(0x00 @ (z + 0x01), 3);
        EA = (hi @ lo) + ZeroExtend(Y, 16);
        let s : bits(9) = ZeroExtend(lo, 9) + ZeroExtend(Y, 9);
        let v = Rd(hi @ s[7 .. 0], 4);
        if Decide(s[8] == bitone) then {
            ReadOp(op, Rd(EA, 5));
            Cycles(6)
        } else {
            ReadOp(op, v);
            Cycles(5)
        }
    },
    _ => {
        let (a, k) = EAW(mode);
        ReadOp(op, Rd(a, k));
        Cycles(k + 1)
    }
}

val ReadIndexed : (bits(8), bits(8)) -> unit

function ReadIndexed (op, i) = {
    let lo = Fetch(1);
    let hi = Fetch(2);
    let s : bits(9) = ZeroExtend(lo, 9) + ZeroExtend(i, 9);
    EA = (hi @ lo) + ZeroExtend(i, 16);
    let v = Rd(hi @ s[7 .. 0], 3);
    if Decide(s[8] == bitone) then {
        ReadOp(op, Rd(EA, 4));
        Cycles(5)
    } else {
        ReadOp(op, v);
        Cycles(4)
    }
}

/** The stores: 0 STA 1 STX 2 STY 3 SAX. */

val execute_WRITE : (bits(8), bits(8)) -> unit

function execute_WRITE (mode, op) = {
    let v : bits(8) = match op {
        0x00 => A,
        0x01 => X,
        0x02 => Y,
        _ => A & X
    };
    let (a, k) = EAW(mode);
    Wr(a, v, k);
    Cycles(k + 1)
}

/** SHA SHX SHY TAS: 0 SHA (A AND X) 1 SHX (X) 2 SHY (Y) 3 TAS (S = A AND
   X, then S). */

val execute_SH : (bits(8), bits(8)) -> unit

function execute_SH (mode, op) = {
    let (lo, hi, i, k) : (bits(8), bits(8), bits(8), int) = if mode == 0x08 then {
        let z = Fetch(1);
        let l = Rd(0x00 @ z, 2);
        let h = Rd(0x00 @ (z + 0x01), 3);
        (l, h, Y, 4)
    } else {
        let l = Fetch(1);
        let h = Fetch(2);
        (l, h, if mode == 0x05 then X else Y, 3)
    };
    let _ = Rd(hi @ (lo + i), k);
    let r : bits(8) = match op {
        0x00 => A & X,
        0x01 => X,
        0x02 => Y,
        _ => { S = A & X; A & X }
    };
    let v = r & (hi + 0x01);
    let s : bits(9) = ZeroExtend(lo, 9) + ZeroExtend(i, 9);
    let a : bits(16) = if s[8] == bitone then v @ s[7 .. 0] else hi @ s[7 .. 0];
    Wr(a, v, k + 1);
    Cycles(k + 2)
}

val execute_RMW : (bits(8), bits(8)) -> unit

function execute_RMW (mode, op) = {
    let (a, k) = EAW(mode);
    let v = Rd(a, k);
    Wr(a, v, k + 1);
    let r = RmwOp(op, v);
    Wr(a, r, k + 2);
    Cycles(k + 3)
}

val execute_ACC : bits(8) -> unit

function execute_ACC (op) = {
    let _ = Rd(FetchAddr, 1);
    A = RmwOp(op, A);
    Cycles(2)
}

/** Implied: 0 NOP 1 INX 2 INY 3 DEX 4 DEY 5 TAX 6 TXA 7 TAY 8 TYA 9 TSX
   10 TXS 11 CLC 12 SEC 13 CLI 14 SEI 15 CLV 16 CLD 17 SED. */

val execute_IMPLIED : bits(8) -> unit

function execute_IMPLIED (op) = {
    let _ = Rd(FetchAddr, 1);
    match op {
        0x00 => (),
        0x01 => { X = X + 0x01; SetNZ(X) },
        0x02 => { Y = Y + 0x01; SetNZ(Y) },
        0x03 => { X = X - 0x01; SetNZ(X) },
        0x04 => { Y = Y - 0x01; SetNZ(Y) },
        0x05 => { X = A; SetNZ(A) },
        0x06 => { A = X; SetNZ(X) },
        0x07 => { Y = A; SetNZ(A) },
        0x08 => { A = Y; SetNZ(Y) },
        0x09 => { X = S; SetNZ(S) },
        0x0A => S = X,
        0x0B => FC = 0b0,
        0x0C => FC = 0b1,
        0x0D => FI = 0b0,
        0x0E => FI = 0b1,
        0x0F => FV = 0b0,
        0x10 => FD = 0b0,
        _ => FD = 0b1
    };
    Cycles(2)
}

val execute_PUSH : bits(1) -> unit

function execute_PUSH (p) = {
    let _ = Rd(FetchAddr, 1);
    let v = if p == 0b1 then P_read(0b1) else A;
    Wr(Stack(), v, 2);
    S = S - 0x01;
    Cycles(3)
}

val execute_PULL : bits(1) -> unit

function execute_PULL (p) = {
    let _ = Rd(FetchAddr, 1);
    let _ = Rd(Stack(), 2);
    S = S + 0x01;
    let v = Rd(Stack(), 3);
    if p == 0b1 then P_write(v) else {
        A = v;
        SetNZ(v)
    };
    Cycles(4)
}

val execute_JMP : unit -> unit

function execute_JMP () = {
    let lo = Fetch(1);
    let hi = Fetch(2);
    BranchTo(hi @ lo, BranchType_JMP);
    Cycles(3)
}

/** JMP (ind) takes the high byte of the target from the same page as the
   low byte. */

val execute_JMP_IND : unit -> unit

function execute_JMP_IND () = {
    let lo = Fetch(1);
    let hi = Fetch(2);
    let tl = Rd(hi @ lo, 3);
    let th = Rd(hi @ (lo + 0x01), 4);
    BranchTo(th @ tl, BranchType_JMP);
    Cycles(5)
}

val execute_JSR : unit -> unit

function execute_JSR () = {
    let lo = Fetch(1);
    let _ = Rd(Stack(), 2);
    let ret = PC + 0x0002;
    Wr(Stack(), ret[15 .. 8], 3);
    S = S - 0x01;
    Wr(Stack(), ret[7 .. 0], 4);
    S = S - 0x01;
    let hi = if PC[15 .. 8] == 0x01 | FetchAddr[15 .. 8] == 0x01 then {
        let v = MemOperand(FetchAddr, 5);
        FetchAddr = FetchAddr + 0x0001;
        v
    } else Fetch(5);
    BranchTo(hi @ lo, BranchType_CALL);
    Cycles(6)
}

val execute_RTS : unit -> unit

function execute_RTS () = {
    let _ = Rd(FetchAddr, 1);
    let _ = Rd(Stack(), 2);
    S = S + 0x01;
    let lo = Rd(Stack(), 3);
    S = S + 0x01;
    let hi = Rd(Stack(), 4);
    let _ = Rd(hi @ lo, 5);
    BranchTo((hi @ lo) + 0x0001, BranchType_RET);
    Cycles(6)
}

val execute_RTI : unit -> unit

function execute_RTI () = {
    let _ = Rd(FetchAddr, 1);
    let _ = Rd(Stack(), 2);
    S = S + 0x01;
    P_write(Rd(Stack(), 3));
    S = S + 0x01;
    let lo = Rd(Stack(), 4);
    S = S + 0x01;
    let hi = Rd(Stack(), 5);
    BranchTo(hi @ lo, BranchType_RET);
    Cycles(6)
}

/** The interrupt sequence from cycle 2: push the return address and P (B
   as given), set I, read the vector. RESET reads the stack instead of
   writing it. */

val Interrupt : (bits(16), bits(1), bits(16), bool) -> unit

function Interrupt (ret, b, vec, reset) = {
    if reset then {
        let _ = Rd(Stack(), 2);
        S = S - 0x01;
        let _ = Rd(Stack(), 3);
        S = S - 0x01;
        let _ = Rd(Stack(), 4);
        S = S - 0x01
    } else {
        Wr(Stack(), ret[15 .. 8], 2);
        S = S - 0x01;
        Wr(Stack(), ret[7 .. 0], 3);
        S = S - 0x01;
        Wr(Stack(), P_read(b), 4);
        S = S - 0x01
    };
    FI = 0b1;
    if Variant != 0x00 then FD = 0b0;
    let lo = Rd(vec, 5);
    let hi = Rd(vec + 0x0001, 6);
    BranchTo(hi @ lo, BranchType_CALL);
    Cycles(7)
}

val execute_BRK : unit -> unit

function execute_BRK () = {
    let _ = Fetch(1);
    Interrupt(PC + 0x0002, 0b1, 0xFFFE, false)
}

/** cc: 0 BPL 1 BMI 2 BVC 3 BVS 4 BCC 5 BCS 6 BNE 7 BEQ. A taken branch
   reads the next opcode; one that crosses a page then reads the target
   offset in the old page. */

val CondValue : bits(3) -> bool

function CondValue (cc) = match cc {
    0b000 => FN == 0b0,
    0b001 => FN == 0b1,
    0b010 => FV == 0b0,
    0b011 => FV == 0b1,
    0b100 => FC == 0b0,
    0b101 => FC == 0b1,
    0b110 => FZ == 0b0,
    _ => FZ == 0b1
}

val execute_BRANCH : bits(3) -> unit

function execute_BRANCH (cc) = {
    let off = Fetch(1);
    let next = PC + 0x0002;
    let t = next + SignExtend(off, 16);
    if Decide(CondValue(cc)) then {
        let _ = Rd(next, 2);
        if t[15 .. 8] == next[15 .. 8] then {
            BranchTo(t, BranchType_JMP);
            Cycles(3)
        } else {
            let _ = Rd(next[15 .. 8] @ t[7 .. 0], 3);
            BranchTo(t, BranchType_JMP);
            Cycles(4)
        }
    } else {
        Cycles(2)
    }
}

val execute_JAM : unit -> unit

function execute_JAM () = {
    Jam();
    Cycles(1)
}

/** The 65C02 family (variants 1 to 4). The variant decides what the
   opcodes that differ do: the bit instructions RMB SMB BBR BBS (Rockwell,
   WDC, HuC6280; NOPs on the 65SC02 and Synertek), WAI and STP (WDC; NOPs
   on the others). */

val BitOps : unit -> bool

function BitOps () = Variant == 0x02 | Variant == 0x03 | Variant == 0x04

/** CMOS decimal ADC: the NMOS sum and carry, N and Z from the result. */

val AdcC : bits(8) -> unit

function AdcC (m) = {
    Adc(m);
    if FD == 0b1 then SetNZ(A)
}

/** CMOS decimal SBC: the binary difference less 0x60 when it borrows, less
   6 more when the low digit borrows; C and V from the binary difference,
   N and Z from the result. */

val SbcC : bits(8) -> unit

function SbcC (m) = {
    if FD == 0b1 then {
        let b : bits(9) = ZeroExtend(not_vec(FC), 9);
        let bin : bits(9) = ZeroExtend(A, 9) - ZeroExtend(m, 9) - b;
        let lo : bits(8) = ZeroExtend(A[3 .. 0], 8) - ZeroExtend(m[3 .. 0], 8) - b[7 .. 0];
        let r0 = bin[7 .. 0];
        FC = not_vec([bin[8]]);
        FV = [(xor_vec(A, m) & xor_vec(A, r0))[7]];
        let r1 : bits(8) = if bin[8] == bitone then r0 - 0x60 else r0;
        let r = if lo[7] == bitone then r1 - 0x06 else r1;
        A = r;
        SetNZ(r)
    } else Sbc(m)
}

/** The CMOS read operations: those of `ReadOp`, with CMOS decimal ADC and
   SBC and 21 BIT immediate (Z only). */

val ReadOpC : (bits(8), bits(8)) -> unit

function ReadOpC (op, v) = match op {
    0x06 => AdcC(v),
    0x07 => SbcC(v),
    0x15 => FZ = Bit((A & v) == 0x00),
    _ => ReadOp(op, v)
}

/** The bus address of the extra cycle of decimal ADC and SBC immediate, as
   SingleStepTests 65x02 records it for each CPU. */

val ImmDummy : bits(8) -> bits(16)

function ImmDummy (op) =
    if op == 0x07 then 0x0000
    else if Variant == 0x03 then 0x007F
    else if Variant == 0x02 then 0x0059
    else 0x0056

/** The end of a CMOS read: `v` is the operand, read in the cycle before
   `k`. ADC and SBC in decimal mode take one more cycle, which repeats the
   read of `a`. */

val CDone : (bits(8), bits(8), bits(16), int) -> unit

function CDone (op, v, a, k) = {
    if op == 0x06 | op == 0x07 then {
        DL = v;
        EA = a;
        if Decide(FD == 0b1) then {
            let _ = Rd(EA, k);
            ReadOpC(op, DL);
            Cycles(k + 1)
        } else {
            ReadOpC(op, DL);
            Cycles(k)
        }
    } else {
        ReadOpC(op, v);
        Cycles(k)
    }
}

/** The end of a CMOS read of `v` in the cycle before `k` after the
   decisions: `dm`, the extra decimal cycle, repeats the read of EA. */

val CFin : (bits(8), bits(8), int, bool) -> unit

function CFin (op, v, k, dm) = {
    if dm then {
        let _ = Rd(EA, k);
        ReadOpC(op, v);
        Cycles(k + 1)
    } else {
        ReadOpC(op, v);
        Cycles(k)
    }
}

/** An indexed CMOS read of EA in cycle `k`, or, when `c` (the index
   crosses a page), the dummy read of `d` in cycle `k` and EA in the next.
   ADC and SBC decide the page crossing and decimal mode first, in that
   order, so that each decision is made once on every path. */

val CCross : (bits(8), bool, bits(16), int) -> unit

function CCross (op, c, d, k) = {
    if op == 0x06 | op == 0x07 then {
        let cross = Decide(c);
        let dm = Decide(FD == 0b1);
        if cross then {
            let _ = Rd(d, k);
            CFin(op, Rd(EA, k + 1), k + 2, dm)
        } else CFin(op, Rd(EA, k), k + 1, dm)
    } else if Decide(c) then {
        let _ = Rd(d, k);
        ReadOpC(op, Rd(EA, k + 1));
        Cycles(k + 2)
    } else {
        ReadOpC(op, Rd(EA, k));
        Cycles(k + 1)
    }
}

/** CMOS addressing, as `EAW` with 9 (zp). An indexed access that crosses
   a page reads the last instruction byte again (abs,X abs,Y) or the zero
   page operand (`(zp),Y`) before the high byte is fixed. */

val execute_CREAD : (bits(8), bits(8)) -> unit

function execute_CREAD (mode, op) = match mode {
    0x00 => CDone(op, Fetch(1), ImmDummy(op), 2),
    0x01 => {
        let a = 0x00 @ Fetch(1);
        CDone(op, Rd(a, 2), a, 3)
    },
    0x02 => {
        let z = Fetch(1);
        let _ = Rd(0x00 @ z, 2);
        let a = 0x00 @ (z + X);
        CDone(op, Rd(a, 3), a, 4)
    },
    0x03 => {
        let z = Fetch(1);
        let _ = Rd(0x00 @ z, 2);
        let a = 0x00 @ (z + Y);
        CDone(op, Rd(a, 3), a, 4)
    },
    0x04 => {
        let lo = Fetch(1);
        let hi = Fetch(2);
        let a = hi @ lo;
        CDone(op, Rd(a, 3), a, 4)
    },
    0x05 => CReadIndexed(op, X),
    0x06 => CReadIndexed(op, Y),
    0x07 => {
        let z = Fetch(1);
        let _ = Rd(0x00 @ z, 2);
        let p = z + X;
        let lo = Rd(0x00 @ p, 3);
        let hi = Rd(0x00 @ (p + 0x01), 4);
        let a = hi @ lo;
        CDone(op, Rd(a, 5), a, 6)
    },
    0x08 => {
        let z = Fetch(1);
        let lo = Rd(0x00 @ z, 2);
        let hi = Rd(0x00 @ (z + 0x01), 3);
        EA = (hi @ lo) + ZeroExtend(Y, 16);
        let s : bits(9) = ZeroExtend(lo, 9) + ZeroExtend(Y, 9);
        CCross(op, s[8] == bitone, PC + 0x0001, 4)
    },
    _ => {
        let z = Fetch(1);
        let lo = Rd(0x00 @ z, 2);
        let hi = Rd(0x00 @ (z + 0x01), 3);
        let a = hi @ lo;
        CDone(op, Rd(a, 4), a, 5)
    }
}

val CReadIndexed : (bits(8), bits(8)) -> unit

function CReadIndexed (op, i) = {
    let lo = Fetch(1);
    let hi = Fetch(2);
    let s : bits(9) = ZeroExtend(lo, 9) + ZeroExtend(i, 9);
    EA = (hi @ lo) + ZeroExtend(i, 16);
    CCross(op, s[8] == bitone, PC + 0x0002, 3)
}

/** The CMOS stores: 0 STA 1 STX 2 STY 4 STZ. Indexed absolute and `(zp),Y`
   stores always make the dummy read of the indexed reads that cross. */

val execute_CWRITE : (bits(8), bits(8)) -> unit

function execute_CWRITE (mode, op) = {
    let v : bits(8) = match op {
        0x00 => A,
        0x01 => X,
        0x02 => Y,
        _ => 0x00
    };
    match mode {
        0x05 => {
            let lo = Fetch(1);
            let hi = Fetch(2);
            let _ = Rd(PC + 0x0002, 3);
            Wr((hi @ lo) + ZeroExtend(X, 16), v, 4);
            Cycles(5)
        },
        0x06 => {
            let lo = Fetch(1);
            let hi = Fetch(2);
            let _ = Rd(PC + 0x0002, 3);
            Wr((hi @ lo) + ZeroExtend(Y, 16), v, 4);
            Cycles(5)
        },
        0x08 => {
            let z = Fetch(1);
            let lo = Rd(0x00 @ z, 2);
            let hi = Rd(0x00 @ (z + 0x01), 3);
            let _ = Rd(PC + 0x0001, 4);
            Wr((hi @ lo) + ZeroExtend(Y, 16), v, 5);
            Cycles(6)
        },
        0x09 => {
            let z = Fetch(1);
            let lo = Rd(0x00 @ z, 2);
            let hi = Rd(0x00 @ (z + 0x01), 3);
            Wr(hi @ lo, v, 4);
            Cycles(5)
        },
        _ => {
            let (a, k) = EAW(mode);
            Wr(a, v, k);
            Cycles(k + 1)
        }
    }
}

/** The CMOS read-modify-write operations: those of `RmwOp` and 12 TSB 13
   TRB (Z from A AND the operand). */

val RmwOpC : (bits(8), bits(8)) -> bits(8)

function RmwOpC (op, v) = match op {
    0x0C => { FZ = Bit((A & v) == 0x00); v | A },
    0x0D => { FZ = Bit((A & v) == 0x00); v & not_vec(A) },
    _ => RmwOp(op, v)
}

/** CMOS read-modify-write: the operand is read twice and written once.
   ASL LSR ROL ROR abs,X take the dummy read and one more cycle only on a
   page crossing; INC and DEC abs,X always. */

val execute_CRMW : (bits(8), bits(8)) -> unit

function execute_CRMW (mode, op) = {
    if mode == 0x05 then {
        let lo = Fetch(1);
        let hi = Fetch(2);
        let s : bits(9) = ZeroExtend(lo, 9) + ZeroExtend(X, 9);
        EA = (hi @ lo) + ZeroExtend(X, 16);
        if op == 0x04 | op == 0x05 then {
            let _ = Rd(PC + 0x0002, 3);
            CRmwAt(op, EA, 4)
        } else if Decide(s[8] == bitone) then {
            let _ = Rd(PC + 0x0002, 3);
            CRmwAt(op, EA, 4)
        } else {
            CRmwAt(op, EA, 3)
        }
    } else {
        let (a, k) = EAW(mode);
        CRmwAt(op, a, k)
    }
}

val CRmwAt : (bits(8), bits(16), int) -> unit

function CRmwAt (op, a, k) = {
    let v = Rd(a, k);
    let _ = Rd(a, k + 1);
    Wr(a, RmwOpC(op, v), k + 2);
    Cycles(k + 3)
}

/** PHA PHP PHX PHY and PLA PLP PLX PLY: 0 A 1 P 2 X 3 Y. */

val execute_CPUSH : bits(2) -> unit

function execute_CPUSH (r) = {
    let _ = Rd(FetchAddr, 1);
    let v : bits(8) = match r {
        0b00 => A,
        0b01 => P_read(0b1),
        0b10 => X,
        _ => Y
    };
    Wr(Stack(), v, 2);
    S = S - 0x01;
    Cycles(3)
}

val execute_CPULL : bits(2) -> unit

function execute_CPULL (r) = {
    let _ = Rd(FetchAddr, 1);
    let _ = Rd(Stack(), 2);
    S = S + 0x01;
    let v = Rd(Stack(), 3);
    match r {
        0b00 => { A = v; SetNZ(v) },
        0b01 => P_write(v),
        0b10 => { X = v; SetNZ(v) },
        _ => { Y = v; SetNZ(v) }
    };
    Cycles(4)
}

/** JMP (abs), which reads the unfixed high byte address and then the
   fixed one (no page wrap), and JMP (abs,X), which reads the last operand
   byte again. */

val execute_CJMP_IND : bits(1) -> unit

function execute_CJMP_IND (b) = {
    let lo = Fetch(1);
    let hi = Fetch(2);
    if b == 0b1 then {
        let _ = Rd(PC + 0x0001, 3);
        let a = (hi @ lo) + ZeroExtend(X, 16);
        let tl = Rd(a, 4);
        let th = Rd(a + 0x0001, 5);
        BranchTo(th @ tl, BranchType_JMP)
    } else {
        let tl = Rd(hi @ lo, 3);
        let _ = Rd(hi @ (lo + 0x01), 4);
        let th = Rd((hi @ lo) + 0x0001, 5);
        BranchTo(th @ tl, BranchType_JMP)
    };
    Cycles(6)
}

/** cc: 0 to 7 as `execute_BRANCH`, 8 BRA. */

val execute_CBRANCH : bits(4) -> unit

function execute_CBRANCH (cc) = {
    if cc[3] == bitone then {
        let off = Fetch(1);
        let next = PC + 0x0002;
        let t = next + SignExtend(off, 16);
        let _ = Rd(next, 2);
        if t[15 .. 8] == next[15 .. 8] then {
            BranchTo(t, BranchType_JMP);
            Cycles(3)
        } else {
            let _ = Rd(next[15 .. 8] @ t[7 .. 0], 3);
            BranchTo(t, BranchType_JMP);
            Cycles(4)
        }
    } else execute_BRANCH(cc[2 .. 0])
}

/** A one-byte, one-cycle NOP (the CMOS x3 and xB columns). */

val execute_NOP1 : unit -> unit

function execute_NOP1 () = Cycles(1)

/** The three-byte, four-cycle NOPs 5C DC FC, which read the last operand
   byte again. */

val execute_NOP8 : unit -> unit

function execute_NOP8 () = {
    let _ = Fetch(1);
    let _ = Fetch(2);
    let _ = Rd(PC + 0x0002, 3);
    Cycles(4)
}

/** RMB (s 0) and SMB (s 1) of bit n. Without the bit instructions: a zp
   NOP (even rows) or zp,X NOP (odd rows). */

val execute_RSMB : (bits(1), bits(3)) -> unit

function execute_RSMB (s, n) = {
    if BitOps() then {
        let a = 0x00 @ Fetch(1);
        let v = Rd(a, 2);
        let _ = Rd(a, 3);
        let m = sail_shiftleft(0x01, unsigned(n));
        let r = if s == 0b1 then v | m else v & not_vec(m);
        Wr(a, r, 4);
        Cycles(5)
    } else if n[0] == bitone then execute_CREAD(0x02, 0x0D)
    else execute_CREAD(0x01, 0x0D)
}

/** BBR (s 0) and BBS (s 1) of bit n: the zero page operand is read twice;
   a taken branch reads the next opcode, and again when it crosses a page.
   Without the bit instructions: a three-byte NOP of three cycles (even
   rows) or four (odd rows, which read the last byte again). */

val execute_BBRS : (bits(1), bits(3)) -> unit

function execute_BBRS (s, n) = {
    if BitOps() then {
        let a = 0x00 @ Fetch(1);
        let v = Rd(a, 2);
        let _ = Rd(a, 3);
        let off = Fetch(4);
        let next = PC + 0x0003;
        let t = next + SignExtend(off, 16);
        if Decide([v[unsigned(n)]] == s) then {
            let _ = Rd(next, 5);
            if t[15 .. 8] == next[15 .. 8] then {
                BranchTo(t, BranchType_JMP);
                Cycles(6)
            } else {
                let _ = Rd(next, 6);
                BranchTo(t, BranchType_JMP);
                Cycles(7)
            }
        } else Cycles(5)
    } else if n[0] == bitone then execute_NOP8()
    else {
        let _ = Fetch(1);
        let _ = Fetch(2);
        Cycles(3)
    }
}

/** WDC WAI: waits for an interrupt. Elsewhere a one-byte NOP. */

val execute_WAI : unit -> unit

function execute_WAI () = {
    if Variant == 0x03 then {
        let _ = Rd(FetchAddr, 1);
        let _ = Rd(FetchAddr, 2);
        Wait();
        Cycles(3)
    } else execute_IMPLIED(0x00)
}

/** WDC STP: stops the clock until RESET. Elsewhere a zp,X NOP. */

val execute_STP : unit -> unit

function execute_STP () = {
    if Variant == 0x03 then {
        let _ = Rd(FetchAddr, 1);
        let _ = Rd(FetchAddr, 2);
        Stop();
        Cycles(3)
    } else execute_CREAD(0x02, 0x0D)
}

val __Decode6502 : bits(8) -> unit

scattered function __Decode6502

function clause __Decode6502 (0x00) = execute_BRK()

function clause __Decode6502 (0x01) = execute_READ(0x07, 0x05)

function clause __Decode6502 (0x02) = execute_JAM()

function clause __Decode6502 (0x03) = execute_RMW(0x07, 0x06)

function clause __Decode6502 (0x04) = execute_READ(0x01, 0x0D)

function clause __Decode6502 (0x05) = execute_READ(0x01, 0x05)

function clause __Decode6502 (0x06) = execute_RMW(0x01, 0x00)

function clause __Decode6502 (0x07) = execute_RMW(0x01, 0x06)

function clause __Decode6502 (0x08) = execute_PUSH(0b1)

function clause __Decode6502 (0x09) = execute_READ(0x00, 0x05)

function clause __Decode6502 (0x0A) = execute_ACC(0x00)

function clause __Decode6502 (0x0B) = execute_READ(0x00, 0x0F)

function clause __Decode6502 (0x0C) = execute_READ(0x04, 0x0D)

function clause __Decode6502 (0x0D) = execute_READ(0x04, 0x05)

function clause __Decode6502 (0x0E) = execute_RMW(0x04, 0x00)

function clause __Decode6502 (0x0F) = execute_RMW(0x04, 0x06)

function clause __Decode6502 (0x10) = execute_BRANCH(0b000)

function clause __Decode6502 (0x11) = execute_READ(0x08, 0x05)

function clause __Decode6502 (0x12) = execute_JAM()

function clause __Decode6502 (0x13) = execute_RMW(0x08, 0x06)

function clause __Decode6502 (0x14) = execute_READ(0x02, 0x0D)

function clause __Decode6502 (0x15) = execute_READ(0x02, 0x05)

function clause __Decode6502 (0x16) = execute_RMW(0x02, 0x00)

function clause __Decode6502 (0x17) = execute_RMW(0x02, 0x06)

function clause __Decode6502 (0x18) = execute_IMPLIED(0x0B)

function clause __Decode6502 (0x19) = execute_READ(0x06, 0x05)

function clause __Decode6502 (0x1A) = execute_IMPLIED(0x00)

function clause __Decode6502 (0x1B) = execute_RMW(0x06, 0x06)

function clause __Decode6502 (0x1C) = execute_READ(0x05, 0x0D)

function clause __Decode6502 (0x1D) = execute_READ(0x05, 0x05)

function clause __Decode6502 (0x1E) = execute_RMW(0x05, 0x00)

function clause __Decode6502 (0x1F) = execute_RMW(0x05, 0x06)

function clause __Decode6502 (0x20) = execute_JSR()

function clause __Decode6502 (0x21) = execute_READ(0x07, 0x04)

function clause __Decode6502 (0x22) = execute_JAM()

function clause __Decode6502 (0x23) = execute_RMW(0x07, 0x07)

function clause __Decode6502 (0x24) = execute_READ(0x01, 0x0B)

function clause __Decode6502 (0x25) = execute_READ(0x01, 0x04)

function clause __Decode6502 (0x26) = execute_RMW(0x01, 0x02)

function clause __Decode6502 (0x27) = execute_RMW(0x01, 0x07)

function clause __Decode6502 (0x28) = execute_PULL(0b1)

function clause __Decode6502 (0x29) = execute_READ(0x00, 0x04)

function clause __Decode6502 (0x2A) = execute_ACC(0x02)

function clause __Decode6502 (0x2B) = execute_READ(0x00, 0x0F)

function clause __Decode6502 (0x2C) = execute_READ(0x04, 0x0B)

function clause __Decode6502 (0x2D) = execute_READ(0x04, 0x04)

function clause __Decode6502 (0x2E) = execute_RMW(0x04, 0x02)

function clause __Decode6502 (0x2F) = execute_RMW(0x04, 0x07)

function clause __Decode6502 (0x30) = execute_BRANCH(0b001)

function clause __Decode6502 (0x31) = execute_READ(0x08, 0x04)

function clause __Decode6502 (0x32) = execute_JAM()

function clause __Decode6502 (0x33) = execute_RMW(0x08, 0x07)

function clause __Decode6502 (0x34) = execute_READ(0x02, 0x0D)

function clause __Decode6502 (0x35) = execute_READ(0x02, 0x04)

function clause __Decode6502 (0x36) = execute_RMW(0x02, 0x02)

function clause __Decode6502 (0x37) = execute_RMW(0x02, 0x07)

function clause __Decode6502 (0x38) = execute_IMPLIED(0x0C)

function clause __Decode6502 (0x39) = execute_READ(0x06, 0x04)

function clause __Decode6502 (0x3A) = execute_IMPLIED(0x00)

function clause __Decode6502 (0x3B) = execute_RMW(0x06, 0x07)

function clause __Decode6502 (0x3C) = execute_READ(0x05, 0x0D)

function clause __Decode6502 (0x3D) = execute_READ(0x05, 0x04)

function clause __Decode6502 (0x3E) = execute_RMW(0x05, 0x02)

function clause __Decode6502 (0x3F) = execute_RMW(0x05, 0x07)

function clause __Decode6502 (0x40) = execute_RTI()

function clause __Decode6502 (0x41) = execute_READ(0x07, 0x03)

function clause __Decode6502 (0x42) = execute_JAM()

function clause __Decode6502 (0x43) = execute_RMW(0x07, 0x08)

function clause __Decode6502 (0x44) = execute_READ(0x01, 0x0D)

function clause __Decode6502 (0x45) = execute_READ(0x01, 0x03)

function clause __Decode6502 (0x46) = execute_RMW(0x01, 0x01)

function clause __Decode6502 (0x47) = execute_RMW(0x01, 0x08)

function clause __Decode6502 (0x48) = execute_PUSH(0b0)

function clause __Decode6502 (0x49) = execute_READ(0x00, 0x03)

function clause __Decode6502 (0x4A) = execute_ACC(0x01)

function clause __Decode6502 (0x4B) = execute_READ(0x00, 0x10)

function clause __Decode6502 (0x4C) = execute_JMP()

function clause __Decode6502 (0x4D) = execute_READ(0x04, 0x03)

function clause __Decode6502 (0x4E) = execute_RMW(0x04, 0x01)

function clause __Decode6502 (0x4F) = execute_RMW(0x04, 0x08)

function clause __Decode6502 (0x50) = execute_BRANCH(0b010)

function clause __Decode6502 (0x51) = execute_READ(0x08, 0x03)

function clause __Decode6502 (0x52) = execute_JAM()

function clause __Decode6502 (0x53) = execute_RMW(0x08, 0x08)

function clause __Decode6502 (0x54) = execute_READ(0x02, 0x0D)

function clause __Decode6502 (0x55) = execute_READ(0x02, 0x03)

function clause __Decode6502 (0x56) = execute_RMW(0x02, 0x01)

function clause __Decode6502 (0x57) = execute_RMW(0x02, 0x08)

function clause __Decode6502 (0x58) = execute_IMPLIED(0x0D)

function clause __Decode6502 (0x59) = execute_READ(0x06, 0x03)

function clause __Decode6502 (0x5A) = execute_IMPLIED(0x00)

function clause __Decode6502 (0x5B) = execute_RMW(0x06, 0x08)

function clause __Decode6502 (0x5C) = execute_READ(0x05, 0x0D)

function clause __Decode6502 (0x5D) = execute_READ(0x05, 0x03)

function clause __Decode6502 (0x5E) = execute_RMW(0x05, 0x01)

function clause __Decode6502 (0x5F) = execute_RMW(0x05, 0x08)

function clause __Decode6502 (0x60) = execute_RTS()

function clause __Decode6502 (0x61) = execute_READ(0x07, 0x06)

function clause __Decode6502 (0x62) = execute_JAM()

function clause __Decode6502 (0x63) = execute_RMW(0x07, 0x09)

function clause __Decode6502 (0x64) = execute_READ(0x01, 0x0D)

function clause __Decode6502 (0x65) = execute_READ(0x01, 0x06)

function clause __Decode6502 (0x66) = execute_RMW(0x01, 0x03)

function clause __Decode6502 (0x67) = execute_RMW(0x01, 0x09)

function clause __Decode6502 (0x68) = execute_PULL(0b0)

function clause __Decode6502 (0x69) = execute_READ(0x00, 0x06)

function clause __Decode6502 (0x6A) = execute_ACC(0x03)

function clause __Decode6502 (0x6B) = execute_READ(0x00, 0x11)

function clause __Decode6502 (0x6C) = execute_JMP_IND()

function clause __Decode6502 (0x6D) = execute_READ(0x04, 0x06)

function clause __Decode6502 (0x6E) = execute_RMW(0x04, 0x03)

function clause __Decode6502 (0x6F) = execute_RMW(0x04, 0x09)

function clause __Decode6502 (0x70) = execute_BRANCH(0b011)

function clause __Decode6502 (0x71) = execute_READ(0x08, 0x06)

function clause __Decode6502 (0x72) = execute_JAM()

function clause __Decode6502 (0x73) = execute_RMW(0x08, 0x09)

function clause __Decode6502 (0x74) = execute_READ(0x02, 0x0D)

function clause __Decode6502 (0x75) = execute_READ(0x02, 0x06)

function clause __Decode6502 (0x76) = execute_RMW(0x02, 0x03)

function clause __Decode6502 (0x77) = execute_RMW(0x02, 0x09)

function clause __Decode6502 (0x78) = execute_IMPLIED(0x0E)

function clause __Decode6502 (0x79) = execute_READ(0x06, 0x06)

function clause __Decode6502 (0x7A) = execute_IMPLIED(0x00)

function clause __Decode6502 (0x7B) = execute_RMW(0x06, 0x09)

function clause __Decode6502 (0x7C) = execute_READ(0x05, 0x0D)

function clause __Decode6502 (0x7D) = execute_READ(0x05, 0x06)

function clause __Decode6502 (0x7E) = execute_RMW(0x05, 0x03)

function clause __Decode6502 (0x7F) = execute_RMW(0x05, 0x09)

function clause __Decode6502 (0x80) = execute_READ(0x00, 0x0D)

function clause __Decode6502 (0x81) = execute_WRITE(0x07, 0x00)

function clause __Decode6502 (0x82) = execute_READ(0x00, 0x0D)

function clause __Decode6502 (0x83) = execute_WRITE(0x07, 0x03)

function clause __Decode6502 (0x84) = execute_WRITE(0x01, 0x02)

function clause __Decode6502 (0x85) = execute_WRITE(0x01, 0x00)

function clause __Decode6502 (0x86) = execute_WRITE(0x01, 0x01)

function clause __Decode6502 (0x87) = execute_WRITE(0x01, 0x03)

function clause __Decode6502 (0x88) = execute_IMPLIED(0x04)

function clause __Decode6502 (0x89) = execute_READ(0x00, 0x0D)

function clause __Decode6502 (0x8A) = execute_IMPLIED(0x06)

function clause __Decode6502 (0x8B) = execute_READ(0x00, 0x12)

function clause __Decode6502 (0x8C) = execute_WRITE(0x04, 0x02)

function clause __Decode6502 (0x8D) = execute_WRITE(0x04, 0x00)

function clause __Decode6502 (0x8E) = execute_WRITE(0x04, 0x01)

function clause __Decode6502 (0x8F) = execute_WRITE(0x04, 0x03)

function clause __Decode6502 (0x90) = execute_BRANCH(0b100)

function clause __Decode6502 (0x91) = execute_WRITE(0x08, 0x00)

function clause __Decode6502 (0x92) = execute_JAM()

function clause __Decode6502 (0x93) = execute_SH(0x08, 0x00)

function clause __Decode6502 (0x94) = execute_WRITE(0x02, 0x02)

function clause __Decode6502 (0x95) = execute_WRITE(0x02, 0x00)

function clause __Decode6502 (0x96) = execute_WRITE(0x03, 0x01)

function clause __Decode6502 (0x97) = execute_WRITE(0x03, 0x03)

function clause __Decode6502 (0x98) = execute_IMPLIED(0x08)

function clause __Decode6502 (0x99) = execute_WRITE(0x06, 0x00)

function clause __Decode6502 (0x9A) = execute_IMPLIED(0x0A)

function clause __Decode6502 (0x9B) = execute_SH(0x06, 0x03)

function clause __Decode6502 (0x9C) = execute_SH(0x05, 0x02)

function clause __Decode6502 (0x9D) = execute_WRITE(0x05, 0x00)

function clause __Decode6502 (0x9E) = execute_SH(0x06, 0x01)

function clause __Decode6502 (0x9F) = execute_SH(0x06, 0x00)

function clause __Decode6502 (0xA0) = execute_READ(0x00, 0x02)

function clause __Decode6502 (0xA1) = execute_READ(0x07, 0x00)

function clause __Decode6502 (0xA2) = execute_READ(0x00, 0x01)

function clause __Decode6502 (0xA3) = execute_READ(0x07, 0x0C)

function clause __Decode6502 (0xA4) = execute_READ(0x01, 0x02)

function clause __Decode6502 (0xA5) = execute_READ(0x01, 0x00)

function clause __Decode6502 (0xA6) = execute_READ(0x01, 0x01)

function clause __Decode6502 (0xA7) = execute_READ(0x01, 0x0C)

function clause __Decode6502 (0xA8) = execute_IMPLIED(0x07)

function clause __Decode6502 (0xA9) = execute_READ(0x00, 0x00)

function clause __Decode6502 (0xAA) = execute_IMPLIED(0x05)

function clause __Decode6502 (0xAB) = execute_READ(0x00, 0x14)

function clause __Decode6502 (0xAC) = execute_READ(0x04, 0x02)

function clause __Decode6502 (0xAD) = execute_READ(0x04, 0x00)

function clause __Decode6502 (0xAE) = execute_READ(0x04, 0x01)

function clause __Decode6502 (0xAF) = execute_READ(0x04, 0x0C)

function clause __Decode6502 (0xB0) = execute_BRANCH(0b101)

function clause __Decode6502 (0xB1) = execute_READ(0x08, 0x00)

function clause __Decode6502 (0xB2) = execute_JAM()

function clause __Decode6502 (0xB3) = execute_READ(0x08, 0x0C)

function clause __Decode6502 (0xB4) = execute_READ(0x02, 0x02)

function clause __Decode6502 (0xB5) = execute_READ(0x02, 0x00)

function clause __Decode6502 (0xB6) = execute_READ(0x03, 0x01)

function clause __Decode6502 (0xB7) = execute_READ(0x03, 0x0C)

function clause __Decode6502 (0xB8) = execute_IMPLIED(0x0F)

function clause __Decode6502 (0xB9) = execute_READ(0x06, 0x00)

function clause __Decode6502 (0xBA) = execute_IMPLIED(0x09)

function clause __Decode6502 (0xBB) = execute_READ(0x06, 0x0E)

function clause __Decode6502 (0xBC) = execute_READ(0x05, 0x02)

function clause __Decode6502 (0xBD) = execute_READ(0x05, 0x00)

function clause __Decode6502 (0xBE) = execute_READ(0x06, 0x01)

function clause __Decode6502 (0xBF) = execute_READ(0x06, 0x0C)

function clause __Decode6502 (0xC0) = execute_READ(0x00, 0x0A)

function clause __Decode6502 (0xC1) = execute_READ(0x07, 0x08)

function clause __Decode6502 (0xC2) = execute_READ(0x00, 0x0D)

function clause __Decode6502 (0xC3) = execute_RMW(0x07, 0x0A)

function clause __Decode6502 (0xC4) = execute_READ(0x01, 0x0A)

function clause __Decode6502 (0xC5) = execute_READ(0x01, 0x08)

function clause __Decode6502 (0xC6) = execute_RMW(0x01, 0x05)

function clause __Decode6502 (0xC7) = execute_RMW(0x01, 0x0A)

function clause __Decode6502 (0xC8) = execute_IMPLIED(0x02)

function clause __Decode6502 (0xC9) = execute_READ(0x00, 0x08)

function clause __Decode6502 (0xCA) = execute_IMPLIED(0x03)

function clause __Decode6502 (0xCB) = execute_READ(0x00, 0x13)

function clause __Decode6502 (0xCC) = execute_READ(0x04, 0x0A)

function clause __Decode6502 (0xCD) = execute_READ(0x04, 0x08)

function clause __Decode6502 (0xCE) = execute_RMW(0x04, 0x05)

function clause __Decode6502 (0xCF) = execute_RMW(0x04, 0x0A)

function clause __Decode6502 (0xD0) = execute_BRANCH(0b110)

function clause __Decode6502 (0xD1) = execute_READ(0x08, 0x08)

function clause __Decode6502 (0xD2) = execute_JAM()

function clause __Decode6502 (0xD3) = execute_RMW(0x08, 0x0A)

function clause __Decode6502 (0xD4) = execute_READ(0x02, 0x0D)

function clause __Decode6502 (0xD5) = execute_READ(0x02, 0x08)

function clause __Decode6502 (0xD6) = execute_RMW(0x02, 0x05)

function clause __Decode6502 (0xD7) = execute_RMW(0x02, 0x0A)

function clause __Decode6502 (0xD8) = execute_IMPLIED(0x10)

function clause __Decode6502 (0xD9) = execute_READ(0x06, 0x08)

function clause __Decode6502 (0xDA) = execute_IMPLIED(0x00)

function clause __Decode6502 (0xDB) = execute_RMW(0x06, 0x0A)

function clause __Decode6502 (0xDC) = execute_READ(0x05, 0x0D)

function clause __Decode6502 (0xDD) = execute_READ(0x05, 0x08)

function clause __Decode6502 (0xDE) = execute_RMW(0x05, 0x05)

function clause __Decode6502 (0xDF) = execute_RMW(0x05, 0x0A)

function clause __Decode6502 (0xE0) = execute_READ(0x00, 0x09)

function clause __Decode6502 (0xE1) = execute_READ(0x07, 0x07)

function clause __Decode6502 (0xE2) = execute_READ(0x00, 0x0D)

function clause __Decode6502 (0xE3) = execute_RMW(0x07, 0x0B)

function clause __Decode6502 (0xE4) = execute_READ(0x01, 0x09)

function clause __Decode6502 (0xE5) = execute_READ(0x01, 0x07)

function clause __Decode6502 (0xE6) = execute_RMW(0x01, 0x04)

function clause __Decode6502 (0xE7) = execute_RMW(0x01, 0x0B)

function clause __Decode6502 (0xE8) = execute_IMPLIED(0x01)

function clause __Decode6502 (0xE9) = execute_READ(0x00, 0x07)

function clause __Decode6502 (0xEA) = execute_IMPLIED(0x00)

function clause __Decode6502 (0xEB) = execute_READ(0x00, 0x07)

function clause __Decode6502 (0xEC) = execute_READ(0x04, 0x09)

function clause __Decode6502 (0xED) = execute_READ(0x04, 0x07)

function clause __Decode6502 (0xEE) = execute_RMW(0x04, 0x04)

function clause __Decode6502 (0xEF) = execute_RMW(0x04, 0x0B)

function clause __Decode6502 (0xF0) = execute_BRANCH(0b111)

function clause __Decode6502 (0xF1) = execute_READ(0x08, 0x07)

function clause __Decode6502 (0xF2) = execute_JAM()

function clause __Decode6502 (0xF3) = execute_RMW(0x08, 0x0B)

function clause __Decode6502 (0xF4) = execute_READ(0x02, 0x0D)

function clause __Decode6502 (0xF5) = execute_READ(0x02, 0x07)

function clause __Decode6502 (0xF6) = execute_RMW(0x02, 0x04)

function clause __Decode6502 (0xF7) = execute_RMW(0x02, 0x0B)

function clause __Decode6502 (0xF8) = execute_IMPLIED(0x11)

function clause __Decode6502 (0xF9) = execute_READ(0x06, 0x07)

function clause __Decode6502 (0xFA) = execute_IMPLIED(0x00)

function clause __Decode6502 (0xFB) = execute_RMW(0x06, 0x0B)

function clause __Decode6502 (0xFC) = execute_READ(0x05, 0x0D)

function clause __Decode6502 (0xFD) = execute_READ(0x05, 0x07)

function clause __Decode6502 (0xFE) = execute_RMW(0x05, 0x04)

function clause __Decode6502 (0xFF) = execute_RMW(0x05, 0x0B)

end __Decode6502

val __Decode65C02 : bits(8) -> unit

scattered function __Decode65C02

function clause __Decode65C02 (0x00) = execute_BRK()

function clause __Decode65C02 (0x01) = execute_CREAD(0x07, 0x05)

function clause __Decode65C02 (0x02) = execute_CREAD(0x00, 0x0D)

function clause __Decode65C02 (0x03) = execute_NOP1()

function clause __Decode65C02 (0x04) = execute_CRMW(0x01, 0x0C)

function clause __Decode65C02 (0x05) = execute_CREAD(0x01, 0x05)

function clause __Decode65C02 (0x06) = execute_CRMW(0x01, 0x00)

function clause __Decode65C02 (0x07) = execute_RSMB(0b0, 0b000)

function clause __Decode65C02 (0x08) = execute_CPUSH(0b01)

function clause __Decode65C02 (0x09) = execute_CREAD(0x00, 0x05)

function clause __Decode65C02 (0x0A) = execute_ACC(0x00)

function clause __Decode65C02 (0x0B) = execute_NOP1()

function clause __Decode65C02 (0x0C) = execute_CRMW(0x04, 0x0C)

function clause __Decode65C02 (0x0D) = execute_CREAD(0x04, 0x05)

function clause __Decode65C02 (0x0E) = execute_CRMW(0x04, 0x00)

function clause __Decode65C02 (0x0F) = execute_BBRS(0b0, 0b000)

function clause __Decode65C02 (0x10) = execute_CBRANCH(0b0000)

function clause __Decode65C02 (0x11) = execute_CREAD(0x08, 0x05)

function clause __Decode65C02 (0x12) = execute_CREAD(0x09, 0x05)

function clause __Decode65C02 (0x13) = execute_NOP1()

function clause __Decode65C02 (0x14) = execute_CRMW(0x01, 0x0D)

function clause __Decode65C02 (0x15) = execute_CREAD(0x02, 0x05)

function clause __Decode65C02 (0x16) = execute_CRMW(0x02, 0x00)

function clause __Decode65C02 (0x17) = execute_RSMB(0b0, 0b001)

function clause __Decode65C02 (0x18) = execute_IMPLIED(0x0B)

function clause __Decode65C02 (0x19) = execute_CREAD(0x06, 0x05)

function clause __Decode65C02 (0x1A) = execute_ACC(0x04)

function clause __Decode65C02 (0x1B) = execute_NOP1()

function clause __Decode65C02 (0x1C) = execute_CRMW(0x04, 0x0D)

function clause __Decode65C02 (0x1D) = execute_CREAD(0x05, 0x05)

function clause __Decode65C02 (0x1E) = execute_CRMW(0x05, 0x00)

function clause __Decode65C02 (0x1F) = execute_BBRS(0b0, 0b001)

function clause __Decode65C02 (0x20) = execute_JSR()

function clause __Decode65C02 (0x21) = execute_CREAD(0x07, 0x04)

function clause __Decode65C02 (0x22) = execute_CREAD(0x00, 0x0D)

function clause __Decode65C02 (0x23) = execute_NOP1()

function clause __Decode65C02 (0x24) = execute_CREAD(0x01, 0x0B)

function clause __Decode65C02 (0x25) = execute_CREAD(0x01, 0x04)

function clause __Decode65C02 (0x26) = execute_CRMW(0x01, 0x02)

function clause __Decode65C02 (0x27) = execute_RSMB(0b0, 0b010)

function clause __Decode65C02 (0x28) = execute_CPULL(0b01)

function clause __Decode65C02 (0x29) = execute_CREAD(0x00, 0x04)

function clause __Decode65C02 (0x2A) = execute_ACC(0x02)

function clause __Decode65C02 (0x2B) = execute_NOP1()

function clause __Decode65C02 (0x2C) = execute_CREAD(0x04, 0x0B)

function clause __Decode65C02 (0x2D) = execute_CREAD(0x04, 0x04)

function clause __Decode65C02 (0x2E) = execute_CRMW(0x04, 0x02)

function clause __Decode65C02 (0x2F) = execute_BBRS(0b0, 0b010)

function clause __Decode65C02 (0x30) = execute_CBRANCH(0b0001)

function clause __Decode65C02 (0x31) = execute_CREAD(0x08, 0x04)

function clause __Decode65C02 (0x32) = execute_CREAD(0x09, 0x04)

function clause __Decode65C02 (0x33) = execute_NOP1()

function clause __Decode65C02 (0x34) = execute_CREAD(0x02, 0x0B)

function clause __Decode65C02 (0x35) = execute_CREAD(0x02, 0x04)

function clause __Decode65C02 (0x36) = execute_CRMW(0x02, 0x02)

function clause __Decode65C02 (0x37) = execute_RSMB(0b0, 0b011)

function clause __Decode65C02 (0x38) = execute_IMPLIED(0x0C)

function clause __Decode65C02 (0x39) = execute_CREAD(0x06, 0x04)

function clause __Decode65C02 (0x3A) = execute_ACC(0x05)

function clause __Decode65C02 (0x3B) = execute_NOP1()

function clause __Decode65C02 (0x3C) = execute_CREAD(0x05, 0x0B)

function clause __Decode65C02 (0x3D) = execute_CREAD(0x05, 0x04)

function clause __Decode65C02 (0x3E) = execute_CRMW(0x05, 0x02)

function clause __Decode65C02 (0x3F) = execute_BBRS(0b0, 0b011)

function clause __Decode65C02 (0x40) = execute_RTI()

function clause __Decode65C02 (0x41) = execute_CREAD(0x07, 0x03)

function clause __Decode65C02 (0x42) = execute_CREAD(0x00, 0x0D)

function clause __Decode65C02 (0x43) = execute_NOP1()

function clause __Decode65C02 (0x44) = execute_CREAD(0x01, 0x0D)

function clause __Decode65C02 (0x45) = execute_CREAD(0x01, 0x03)

function clause __Decode65C02 (0x46) = execute_CRMW(0x01, 0x01)

function clause __Decode65C02 (0x47) = execute_RSMB(0b0, 0b100)

function clause __Decode65C02 (0x48) = execute_CPUSH(0b00)

function clause __Decode65C02 (0x49) = execute_CREAD(0x00, 0x03)

function clause __Decode65C02 (0x4A) = execute_ACC(0x01)

function clause __Decode65C02 (0x4B) = execute_NOP1()

function clause __Decode65C02 (0x4C) = execute_JMP()

function clause __Decode65C02 (0x4D) = execute_CREAD(0x04, 0x03)

function clause __Decode65C02 (0x4E) = execute_CRMW(0x04, 0x01)

function clause __Decode65C02 (0x4F) = execute_BBRS(0b0, 0b100)

function clause __Decode65C02 (0x50) = execute_CBRANCH(0b0010)

function clause __Decode65C02 (0x51) = execute_CREAD(0x08, 0x03)

function clause __Decode65C02 (0x52) = execute_CREAD(0x09, 0x03)

function clause __Decode65C02 (0x53) = execute_NOP1()

function clause __Decode65C02 (0x54) = execute_CREAD(0x02, 0x0D)

function clause __Decode65C02 (0x55) = execute_CREAD(0x02, 0x03)

function clause __Decode65C02 (0x56) = execute_CRMW(0x02, 0x01)

function clause __Decode65C02 (0x57) = execute_RSMB(0b0, 0b101)

function clause __Decode65C02 (0x58) = execute_IMPLIED(0x0D)

function clause __Decode65C02 (0x59) = execute_CREAD(0x06, 0x03)

function clause __Decode65C02 (0x5A) = execute_CPUSH(0b11)

function clause __Decode65C02 (0x5B) = execute_NOP1()

function clause __Decode65C02 (0x5C) = execute_NOP8()

function clause __Decode65C02 (0x5D) = execute_CREAD(0x05, 0x03)

function clause __Decode65C02 (0x5E) = execute_CRMW(0x05, 0x01)

function clause __Decode65C02 (0x5F) = execute_BBRS(0b0, 0b101)

function clause __Decode65C02 (0x60) = execute_RTS()

function clause __Decode65C02 (0x61) = execute_CREAD(0x07, 0x06)

function clause __Decode65C02 (0x62) = execute_CREAD(0x00, 0x0D)

function clause __Decode65C02 (0x63) = execute_NOP1()

function clause __Decode65C02 (0x64) = execute_CWRITE(0x01, 0x04)

function clause __Decode65C02 (0x65) = execute_CREAD(0x01, 0x06)

function clause __Decode65C02 (0x66) = execute_CRMW(0x01, 0x03)

function clause __Decode65C02 (0x67) = execute_RSMB(0b0, 0b110)

function clause __Decode65C02 (0x68) = execute_CPULL(0b00)

function clause __Decode65C02 (0x69) = execute_CREAD(0x00, 0x06)

function clause __Decode65C02 (0x6A) = execute_ACC(0x03)

function clause __Decode65C02 (0x6B) = execute_NOP1()

function clause __Decode65C02 (0x6C) = execute_CJMP_IND(0b0)

function clause __Decode65C02 (0x6D) = execute_CREAD(0x04, 0x06)

function clause __Decode65C02 (0x6E) = execute_CRMW(0x04, 0x03)

function clause __Decode65C02 (0x6F) = execute_BBRS(0b0, 0b110)

function clause __Decode65C02 (0x70) = execute_CBRANCH(0b0011)

function clause __Decode65C02 (0x71) = execute_CREAD(0x08, 0x06)

function clause __Decode65C02 (0x72) = execute_CREAD(0x09, 0x06)

function clause __Decode65C02 (0x73) = execute_NOP1()

function clause __Decode65C02 (0x74) = execute_CWRITE(0x02, 0x04)

function clause __Decode65C02 (0x75) = execute_CREAD(0x02, 0x06)

function clause __Decode65C02 (0x76) = execute_CRMW(0x02, 0x03)

function clause __Decode65C02 (0x77) = execute_RSMB(0b0, 0b111)

function clause __Decode65C02 (0x78) = execute_IMPLIED(0x0E)

function clause __Decode65C02 (0x79) = execute_CREAD(0x06, 0x06)

function clause __Decode65C02 (0x7A) = execute_CPULL(0b11)

function clause __Decode65C02 (0x7B) = execute_NOP1()

function clause __Decode65C02 (0x7C) = execute_CJMP_IND(0b1)

function clause __Decode65C02 (0x7D) = execute_CREAD(0x05, 0x06)

function clause __Decode65C02 (0x7E) = execute_CRMW(0x05, 0x03)

function clause __Decode65C02 (0x7F) = execute_BBRS(0b0, 0b111)

function clause __Decode65C02 (0x80) = execute_CBRANCH(0b1000)

function clause __Decode65C02 (0x81) = execute_CWRITE(0x07, 0x00)

function clause __Decode65C02 (0x82) = execute_CREAD(0x00, 0x0D)

function clause __Decode65C02 (0x83) = execute_NOP1()

function clause __Decode65C02 (0x84) = execute_CWRITE(0x01, 0x02)

function clause __Decode65C02 (0x85) = execute_CWRITE(0x01, 0x00)

function clause __Decode65C02 (0x86) = execute_CWRITE(0x01, 0x01)

function clause __Decode65C02 (0x87) = execute_RSMB(0b1, 0b000)

function clause __Decode65C02 (0x88) = execute_IMPLIED(0x04)

function clause __Decode65C02 (0x89) = execute_CREAD(0x00, 0x15)

function clause __Decode65C02 (0x8A) = execute_IMPLIED(0x06)

function clause __Decode65C02 (0x8B) = execute_NOP1()

function clause __Decode65C02 (0x8C) = execute_CWRITE(0x04, 0x02)

function clause __Decode65C02 (0x8D) = execute_CWRITE(0x04, 0x00)

function clause __Decode65C02 (0x8E) = execute_CWRITE(0x04, 0x01)

function clause __Decode65C02 (0x8F) = execute_BBRS(0b1, 0b000)

function clause __Decode65C02 (0x90) = execute_CBRANCH(0b0100)

function clause __Decode65C02 (0x91) = execute_CWRITE(0x08, 0x00)

function clause __Decode65C02 (0x92) = execute_CWRITE(0x09, 0x00)

function clause __Decode65C02 (0x93) = execute_NOP1()

function clause __Decode65C02 (0x94) = execute_CWRITE(0x02, 0x02)

function clause __Decode65C02 (0x95) = execute_CWRITE(0x02, 0x00)

function clause __Decode65C02 (0x96) = execute_CWRITE(0x03, 0x01)

function clause __Decode65C02 (0x97) = execute_RSMB(0b1, 0b001)

function clause __Decode65C02 (0x98) = execute_IMPLIED(0x08)

function clause __Decode65C02 (0x99) = execute_CWRITE(0x06, 0x00)

function clause __Decode65C02 (0x9A) = execute_IMPLIED(0x0A)

function clause __Decode65C02 (0x9B) = execute_NOP1()

function clause __Decode65C02 (0x9C) = execute_CWRITE(0x04, 0x04)

function clause __Decode65C02 (0x9D) = execute_CWRITE(0x05, 0x00)

function clause __Decode65C02 (0x9E) = execute_CWRITE(0x05, 0x04)

function clause __Decode65C02 (0x9F) = execute_BBRS(0b1, 0b001)

function clause __Decode65C02 (0xA0) = execute_CREAD(0x00, 0x02)

function clause __Decode65C02 (0xA1) = execute_CREAD(0x07, 0x00)

function clause __Decode65C02 (0xA2) = execute_CREAD(0x00, 0x01)

function clause __Decode65C02 (0xA3) = execute_NOP1()

function clause __Decode65C02 (0xA4) = execute_CREAD(0x01, 0x02)

function clause __Decode65C02 (0xA5) = execute_CREAD(0x01, 0x00)

function clause __Decode65C02 (0xA6) = execute_CREAD(0x01, 0x01)

function clause __Decode65C02 (0xA7) = execute_RSMB(0b1, 0b010)

function clause __Decode65C02 (0xA8) = execute_IMPLIED(0x07)

function clause __Decode65C02 (0xA9) = execute_CREAD(0x00, 0x00)

function clause __Decode65C02 (0xAA) = execute_IMPLIED(0x05)

function clause __Decode65C02 (0xAB) = execute_NOP1()

function clause __Decode65C02 (0xAC) = execute_CREAD(0x04, 0x02)

function clause __Decode65C02 (0xAD) = execute_CREAD(0x04, 0x00)

function clause __Decode65C02 (0xAE) = execute_CREAD(0x04, 0x01)

function clause __Decode65C02 (0xAF) = execute_BBRS(0b1, 0b010)

function clause __Decode65C02 (0xB0) = execute_CBRANCH(0b0101)

function clause __Decode65C02 (0xB1) = execute_CREAD(0x08, 0x00)

function clause __Decode65C02 (0xB2) = execute_CREAD(0x09, 0x00)

function clause __Decode65C02 (0xB3) = execute_NOP1()

function clause __Decode65C02 (0xB4) = execute_CREAD(0x02, 0x02)

function clause __Decode65C02 (0xB5) = execute_CREAD(0x02, 0x00)

function clause __Decode65C02 (0xB6) = execute_CREAD(0x03, 0x01)

function clause __Decode65C02 (0xB7) = execute_RSMB(0b1, 0b011)

function clause __Decode65C02 (0xB8) = execute_IMPLIED(0x0F)

function clause __Decode65C02 (0xB9) = execute_CREAD(0x06, 0x00)

function clause __Decode65C02 (0xBA) = execute_IMPLIED(0x09)

function clause __Decode65C02 (0xBB) = execute_NOP1()

function clause __Decode65C02 (0xBC) = execute_CREAD(0x05, 0x02)

function clause __Decode65C02 (0xBD) = execute_CREAD(0x05, 0x00)

function clause __Decode65C02 (0xBE) = execute_CREAD(0x06, 0x01)

function clause __Decode65C02 (0xBF) = execute_BBRS(0b1, 0b011)

function clause __Decode65C02 (0xC0) = execute_CREAD(0x00, 0x0A)

function clause __Decode65C02 (0xC1) = execute_CREAD(0x07, 0x08)

function clause __Decode65C02 (0xC2) = execute_CREAD(0x00, 0x0D)

function clause __Decode65C02 (0xC3) = execute_NOP1()

function clause __Decode65C02 (0xC4) = execute_CREAD(0x01, 0x0A)

function clause __Decode65C02 (0xC5) = execute_CREAD(0x01, 0x08)

function clause __Decode65C02 (0xC6) = execute_CRMW(0x01, 0x05)

function clause __Decode65C02 (0xC7) = execute_RSMB(0b1, 0b100)

function clause __Decode65C02 (0xC8) = execute_IMPLIED(0x02)

function clause __Decode65C02 (0xC9) = execute_CREAD(0x00, 0x08)

function clause __Decode65C02 (0xCA) = execute_IMPLIED(0x03)

function clause __Decode65C02 (0xCB) = execute_WAI()

function clause __Decode65C02 (0xCC) = execute_CREAD(0x04, 0x0A)

function clause __Decode65C02 (0xCD) = execute_CREAD(0x04, 0x08)

function clause __Decode65C02 (0xCE) = execute_CRMW(0x04, 0x05)

function clause __Decode65C02 (0xCF) = execute_BBRS(0b1, 0b100)

function clause __Decode65C02 (0xD0) = execute_CBRANCH(0b0110)

function clause __Decode65C02 (0xD1) = execute_CREAD(0x08, 0x08)

function clause __Decode65C02 (0xD2) = execute_CREAD(0x09, 0x08)

function clause __Decode65C02 (0xD3) = execute_NOP1()

function clause __Decode65C02 (0xD4) = execute_CREAD(0x02, 0x0D)

function clause __Decode65C02 (0xD5) = execute_CREAD(0x02, 0x08)

function clause __Decode65C02 (0xD6) = execute_CRMW(0x02, 0x05)

function clause __Decode65C02 (0xD7) = execute_RSMB(0b1, 0b101)

function clause __Decode65C02 (0xD8) = execute_IMPLIED(0x10)

function clause __Decode65C02 (0xD9) = execute_CREAD(0x06, 0x08)

function clause __Decode65C02 (0xDA) = execute_CPUSH(0b10)

function clause __Decode65C02 (0xDB) = execute_STP()

function clause __Decode65C02 (0xDC) = execute_NOP8()

function clause __Decode65C02 (0xDD) = execute_CREAD(0x05, 0x08)

function clause __Decode65C02 (0xDE) = execute_CRMW(0x05, 0x05)

function clause __Decode65C02 (0xDF) = execute_BBRS(0b1, 0b101)

function clause __Decode65C02 (0xE0) = execute_CREAD(0x00, 0x09)

function clause __Decode65C02 (0xE1) = execute_CREAD(0x07, 0x07)

function clause __Decode65C02 (0xE2) = execute_CREAD(0x00, 0x0D)

function clause __Decode65C02 (0xE3) = execute_NOP1()

function clause __Decode65C02 (0xE4) = execute_CREAD(0x01, 0x09)

function clause __Decode65C02 (0xE5) = execute_CREAD(0x01, 0x07)

function clause __Decode65C02 (0xE6) = execute_CRMW(0x01, 0x04)

function clause __Decode65C02 (0xE7) = execute_RSMB(0b1, 0b110)

function clause __Decode65C02 (0xE8) = execute_IMPLIED(0x01)

function clause __Decode65C02 (0xE9) = execute_CREAD(0x00, 0x07)

function clause __Decode65C02 (0xEA) = execute_IMPLIED(0x00)

function clause __Decode65C02 (0xEB) = execute_NOP1()

function clause __Decode65C02 (0xEC) = execute_CREAD(0x04, 0x09)

function clause __Decode65C02 (0xED) = execute_CREAD(0x04, 0x07)

function clause __Decode65C02 (0xEE) = execute_CRMW(0x04, 0x04)

function clause __Decode65C02 (0xEF) = execute_BBRS(0b1, 0b110)

function clause __Decode65C02 (0xF0) = execute_CBRANCH(0b0111)

function clause __Decode65C02 (0xF1) = execute_CREAD(0x08, 0x07)

function clause __Decode65C02 (0xF2) = execute_CREAD(0x09, 0x07)

function clause __Decode65C02 (0xF3) = execute_NOP1()

function clause __Decode65C02 (0xF4) = execute_CREAD(0x02, 0x0D)

function clause __Decode65C02 (0xF5) = execute_CREAD(0x02, 0x07)

function clause __Decode65C02 (0xF6) = execute_CRMW(0x02, 0x04)

function clause __Decode65C02 (0xF7) = execute_RSMB(0b1, 0b111)

function clause __Decode65C02 (0xF8) = execute_IMPLIED(0x11)

function clause __Decode65C02 (0xF9) = execute_CREAD(0x06, 0x07)

function clause __Decode65C02 (0xFA) = execute_CPULL(0b10)

function clause __Decode65C02 (0xFB) = execute_NOP1()

function clause __Decode65C02 (0xFC) = execute_NOP8()

function clause __Decode65C02 (0xFD) = execute_CREAD(0x05, 0x07)

function clause __Decode65C02 (0xFE) = execute_CRMW(0x05, 0x04)

function clause __Decode65C02 (0xFF) = execute_BBRS(0b1, 0b111)

end __Decode65C02

/** The interrupt entries the generator makes: 0 IRQ, 1 NMI, 2 RESET. PC is
   the address the interrupt returns to; the CPU reads it twice as it
   would fetch an opcode. */

val Entry : (bits(16), bits(1), bool) -> unit

function Entry (vec, b, reset) = {
    let _ = Rd(PC, 0);
    let _ = Rd(PC, 1);
    Interrupt(PC, b, vec, reset)
}

val __6502_Accept : bits(2) -> unit

scattered function __6502_Accept

function clause __6502_Accept (0b00) = Entry(0xFFFE, 0b0, false)

function clause __6502_Accept (0b01) = Entry(0xFFFA, 0b0, false)

function clause __6502_Accept (0b10) = Entry(0xFFFC, 0b0, true)

end __6502_Accept

/** One instruction, as the generator runs it: Begin, then the opcode's
   clause. */

val Step : unit -> unit

function Step () = {
    Begin();
    let op = MemFetch(PC, 0);
    if Variant == 0x00 then __Decode6502(op) else __Decode65C02(op)
}
