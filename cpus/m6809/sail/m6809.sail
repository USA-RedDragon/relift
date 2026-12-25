/*!
The Motorola MC6809 instruction set: page 0 (every opcode, the undocumented
ones as the MAME m6809 core records them: NEG and LSR aliases, COM-or-NEG,
DEC with C, CLR keeping C, store-immediate, X18, the one-cycle free-run
opcodes, ANDCC with an idle cycle, the RESET opcode, SYNC and CWAI), page 2
(prefix 0x10) and page 3 (prefix 0x11), and the interrupt entries IRQ, FIRQ,
NMI and RESET with the wake-up entry of CWAI. Part of relift, MIT licensed;
our own work from the Motorola MC6809/MC6809E datasheet and the M6809
programming manual, with the undefined flags and the bus cycles of the
undocumented forms taken from the oracle's test vectors.

A prefixed opcode runs the template of its page; an opcode the page does
not list runs as page 0 with the prefix dropped, as MAME does. Every
template begins with the fetch of the first byte; Skip takes the other
prefix bytes and the opcode byte, one fetch cycle each.

State: A, B, DP, the flags E F H I N Z V C one bit each (bits 7 to 0 of
CC), X, Y, U, S, PC (the address of the instruction), VEC (the vector a
CWAI took, kept between CWAI and its wake-up entry) and FetchAddr, the
address of the next instruction byte (a lift-time value, except in an
interrupt entry, where PC is the address the interrupt returns to). D is A
and B.

Every bus cycle is a cut call, numbered by the order of the calls from 0 (the
opcode fetch): MemFetch for the instruction's own bytes, which are known at
lift time; MemRead and MemWrite for every other access, the dummy reads
included (the 6809's VMA cycles read 0xFFFF, and some dummy reads are at the
next instruction byte); Idle for a cycle without a bus access; Consume for
an instruction byte that is written, not fetched (store-immediate). The cycle
total is the number of cycles made. BranchTo is a control transfer; an
instruction without one goes on to the next. Decide marks a condition on
which the bus cycles depend (RTI): the lifter ends the block there and
lifts what follows as a block of its own for each outcome, which uses only
registers, the instruction's bytes and PC.
*/

default Order dec

$include <prelude.sail>

register A : bits(8)
register B : bits(8)
register DP : bits(8)
register FE : bits(1)
register FF : bits(1)
register FH : bits(1)
register FI : bits(1)
register FN : bits(1)
register FZ : bits(1)
register FV : bits(1)
register FC : bits(1)
register X : bits(16)
register Y : bits(16)
register U : bits(16)
register S : bits(16)
register PC : bits(16)
register VEC : bits(16)

/** Lift-time value of the model: the address of the next instruction byte. */
register FetchAddr : bits(16)

enum BranchType = {BranchType_JMP, BranchType_CALL, BranchType_RET}

val MemFetch : bits(16) -> bits(8)

val MemRead : bits(16) -> bits(8)

val MemWrite : (bits(16), bits(8)) -> unit

val Idle : int -> unit

val Consume : bits(16) -> unit

val BranchTo : (bits(16), BranchType) -> unit

val Decide : bool -> bool

/** The prefix bytes and the opcode byte after the first byte, fetched one
   cycle each: gives their number (a lift-time value). */

val Skip : unit -> bits(16)

/** CWAI stops the CPU until an interrupt line is asserted: gives the vector
   of the line (the runtime's answer) and ends the block, which goes on at
   the wake-up entry. */

val WaitCwai : unit -> bits(16)

/** SYNC stops the CPU until an interrupt line is asserted; the block ends
   and goes on, as a block of its own, after the stop. */

val WaitSync : unit -> unit

val ZeroExtend : forall 'n 'm, 'm >= 'n. (bits('n), int('m)) -> bits('m)

function ZeroExtend (x, m) = sail_zero_extend(x, m)

val SignExtend : forall 'n 'm, 'm >= 'n. (bits('n), int('m)) -> bits('m)

function SignExtend (x, m) = sail_sign_extend(x, m)

val Bit : bool -> bits(1)

function Bit (b) = if b then 0b1 else 0b0

val Begin : unit -> unit

function Begin () = {
    let op = MemFetch(PC);
    FetchAddr = PC + 0x0001;
    let n = Skip();
    FetchAddr = FetchAddr + n
}

val Fetch : unit -> bits(8)

function Fetch () = {
    let v = MemFetch(FetchAddr);
    FetchAddr = FetchAddr + 0x0001;
    v
}

val Fetch16 : unit -> bits(16)

function Fetch16 () = {
    let hi = Fetch();
    let lo = Fetch();
    hi @ lo
}

val Rd : bits(16) -> bits(8)

function Rd (a) = MemRead(a)

val Wr : (bits(16), bits(8)) -> unit

function Wr (a, v) = MemWrite(a, v)

val Rd16 : bits(16) -> bits(16)

function Rd16 (a) = {
    let hi = Rd(a);
    let lo = Rd(a + 0x0001);
    hi @ lo
}

val Wr16 : (bits(16), bits(16)) -> unit

function Wr16 (a, v) = {
    Wr(a, v[15 .. 8]);
    Wr(a + 0x0001, v[7 .. 0])
}

/** A dummy read at the next unread instruction byte. */

val Dummy : unit -> unit

function Dummy () = {
    let _ = Rd(FetchAddr);
    ()
}

/** A dummy read one byte further. */

val Dummy2 : unit -> unit

function Dummy2 () = {
    let _ = Rd(FetchAddr + 0x0001);
    ()
}

/** n cycles of the bus at 0xFFFF with no one listening. */

val Vma : int -> unit

function Vma (n) = {
    foreach (i from 1 to n) {
        let _ = Rd(0xFFFF);
        ()
    }
}

val CC_read : unit -> bits(8)

function CC_read () = FE @ FF @ FH @ FI @ FN @ FZ @ FV @ FC

val CC_write : bits(8) -> unit

function CC_write (v) = {
    FE = [v[7]];
    FF = [v[6]];
    FH = [v[5]];
    FI = [v[4]];
    FN = [v[3]];
    FZ = [v[2]];
    FV = [v[1]];
    FC = [v[0]]
}

val SetNZ8 : bits(8) -> unit

function SetNZ8 (v) = {
    FN = [v[7]];
    FZ = Bit(v == 0x00)
}

val SetNZ16 : bits(16) -> unit

function SetNZ16 (v) = {
    FN = [v[15]];
    FZ = Bit(v == 0x0000)
}

/** a + b + c with H N Z V C; V is the carry into bit 7 against the carry out. */

val Add8 : (bits(8), bits(8), bits(1)) -> bits(8)

function Add8 (a, b, c) = {
    let d : bits(9) = ZeroExtend(a, 9) + ZeroExtend(b, 9) + ZeroExtend(c, 9);
    let r = d[7 .. 0];
    FH = [xor_vec(xor_vec(a, b), r)[4]];
    FN = [r[7]];
    FZ = Bit(r == 0x00);
    FV = xor_vec(xor_vec([a[7]], [b[7]]), xor_vec([r[7]], [d[8]]));
    FC = [d[8]];
    r
}

/** a - b - c with N Z V C. */

val Sub8 : (bits(8), bits(8), bits(1)) -> bits(8)

function Sub8 (a, b, c) = {
    let d : bits(9) = ZeroExtend(a, 9) - ZeroExtend(b, 9) - ZeroExtend(c, 9);
    let r = d[7 .. 0];
    FN = [r[7]];
    FZ = Bit(r == 0x00);
    FV = xor_vec(xor_vec([a[7]], [b[7]]), xor_vec([r[7]], [d[8]]));
    FC = [d[8]];
    r
}

val Add16 : (bits(16), bits(16)) -> bits(16)

function Add16 (a, b) = {
    let d : bits(17) = ZeroExtend(a, 17) + ZeroExtend(b, 17);
    let r = d[15 .. 0];
    FN = [r[15]];
    FZ = Bit(r == 0x0000);
    FV = xor_vec(xor_vec([a[15]], [b[15]]), xor_vec([r[15]], [d[16]]));
    FC = [d[16]];
    r
}

val Sub16 : (bits(16), bits(16)) -> bits(16)

function Sub16 (a, b) = {
    let d : bits(17) = ZeroExtend(a, 17) - ZeroExtend(b, 17);
    let r = d[15 .. 0];
    FN = [r[15]];
    FZ = Bit(r == 0x0000);
    FV = xor_vec(xor_vec([a[15]], [b[15]]), xor_vec([r[15]], [d[16]]));
    FC = [d[16]];
    r
}

val IdxGet : bits(2) -> bits(16)

function IdxGet (r) = match r {
    0b00 => X,
    0b01 => Y,
    0b10 => U,
    _ => S
}

val IdxSet : (bits(2), bits(16)) -> unit

function IdxSet (r, v) = match r {
    0b00 => X = v,
    0b01 => Y = v,
    0b10 => U = v,
    _ => S = v
}

val EaDirect : unit -> bits(16)

function EaDirect () = {
    let o = Fetch();
    Vma(1);
    DP @ o
}

val EaExtended : unit -> bits(16)

function EaExtended () = {
    let a = Fetch16();
    Vma(1);
    a
}

/** The indexed address: the postbyte's register in bits 5 and 6, bit 4 the
   indirection. The forms the datasheet leaves undefined follow the oracle:
   every postbyte with bit 7 set and a low nibble of 7, 10 or 14 addresses
   0, and the non-indirect low nibble 15 is an extended address. */

val EaIndexed : unit -> bits(16)

function EaIndexed () = {
    let pb = Fetch();
    let r = pb[6 .. 5];
    if pb[7] == bitzero then {
        let t = IdxGet(r) + SignExtend(pb[4 .. 0], 16);
        Dummy();
        Vma(1);
        t
    } else {
        let t : bits(16) = match pb[3 .. 0] {
            0x0 => {
                let v = IdxGet(r);
                IdxSet(r, v + 0x0001);
                Dummy();
                Vma(2);
                v
            },
            0x1 => {
                let v = IdxGet(r);
                IdxSet(r, v + 0x0002);
                Dummy();
                Vma(3);
                v
            },
            0x2 => {
                let v = IdxGet(r) - 0x0001;
                IdxSet(r, v);
                Dummy();
                Vma(2);
                v
            },
            0x3 => {
                let v = IdxGet(r) - 0x0002;
                IdxSet(r, v);
                Dummy();
                Vma(3);
                v
            },
            0x4 => {
                Dummy();
                IdxGet(r)
            },
            0x5 => {
                let v = IdxGet(r) + SignExtend(B, 16);
                Dummy();
                Vma(1);
                v
            },
            0x6 => {
                let v = IdxGet(r) + SignExtend(A, 16);
                Dummy();
                Vma(1);
                v
            },
            0x8 => {
                let o = Fetch();
                let v = IdxGet(r) + SignExtend(o, 16);
                Dummy();
                v
            },
            0x9 => {
                let o = Fetch16();
                let v = IdxGet(r) + o;
                Vma(3);
                v
            },
            0xB => {
                let v = IdxGet(r) + (A @ B);
                Dummy();
                Dummy2();
                Vma(3);
                v
            },
            0xC => {
                let o = Fetch();
                let v = FetchAddr + SignExtend(o, 16);
                Vma(1);
                v
            },
            0xD => {
                let o = Fetch16();
                let v = FetchAddr + o;
                Vma(4);
                v
            },
            0xF => {
                let o = Fetch16();
                Vma(1);
                o
            },
            _ => 0x0000
        };
        if pb[4] == bitone then {
            let v = Rd16(t);
            Vma(1);
            v
        } else t
    }
}

/** The address of a memory addressing mode: 1 direct, 2 indexed, 3 extended. */

val Addr : bits(8) -> bits(16)

function Addr (mode) = match mode {
    0x01 => EaDirect(),
    0x02 => EaIndexed(),
    _ => EaExtended()
}

val Operand8 : bits(8) -> bits(8)

function Operand8 (mode) = if mode == 0x00 then Fetch() else Rd(Addr(mode))

val Operand16 : bits(8) -> bits(16)

function Operand16 (mode) = if mode == 0x00 then Fetch16() else Rd16(Addr(mode))

val Reg8 : bits(8) -> bits(8)

function Reg8 (rg) = if rg == 0x00 then A else B

val SetReg8 : (bits(8), bits(8)) -> unit

function SetReg8 (rg, v) = if rg == 0x00 then A = v else B = v

/** The 16-bit registers: 0 D, 1 X, 2 Y, 3 U, 4 S. */

val Reg16 : bits(8) -> bits(16)

function Reg16 (rg) = match rg {
    0x00 => A @ B,
    0x01 => X,
    0x02 => Y,
    0x03 => U,
    _ => S
}

val SetReg16 : (bits(8), bits(16)) -> unit

function SetReg16 (rg, v) = match rg {
    0x00 => { A = v[15 .. 8]; B = v[7 .. 0] },
    0x01 => X = v,
    0x02 => Y = v,
    0x03 => U = v,
    _ => S = v
}

/** The 8-bit operations on A or B: 0 SUB 1 CMP 2 SBC 4 AND 5 BIT 6 LD 7 ST
   8 EOR 9 ADC 10 OR 11 ADD 15 store-immediate. */

val execute_ALU8 : (bits(8), bits(8), bits(8)) -> unit

function execute_ALU8 (mode, rg, op) = match op {
    0x07 => {
        let ea = Addr(mode);
        let v = Reg8(rg);
        SetNZ8(v);
        FV = 0b0;
        Wr(ea, v)
    },
    0x0F => {
        let _ = Fetch();
        let v = Reg8(rg);
        SetNZ8(v);
        FV = 0b0
    },
    _ => {
        let m = Operand8(mode);
        let a = Reg8(rg);
        match op {
            0x00 => SetReg8(rg, Sub8(a, m, 0b0)),
            0x01 => { let _ = Sub8(a, m, 0b0); () },
            0x02 => SetReg8(rg, Sub8(a, m, FC)),
            0x04 => { let r = a & m; SetNZ8(r); FV = 0b0; SetReg8(rg, r) },
            0x05 => { let r = a & m; SetNZ8(r); FV = 0b0 },
            0x06 => { SetNZ8(m); FV = 0b0; SetReg8(rg, m) },
            0x08 => { let r = xor_vec(a, m); SetNZ8(r); FV = 0b0; SetReg8(rg, r) },
            0x09 => SetReg8(rg, Add8(a, m, FC)),
            0x0A => { let r = a | m; SetNZ8(r); FV = 0b0; SetReg8(rg, r) },
            _ => SetReg8(rg, Add8(a, m, 0b0))
        }
    }
}

/** The 16-bit operations: 0 SUB 1 ADD 2 CMP 3 LD 4 ST 5 store-immediate
   6 ADD that sets the flags and keeps the register. */

val execute_ALU16 : (bits(8), bits(8), bits(8)) -> unit

function execute_ALU16 (mode, rg, op) = match op {
    0x04 => {
        let ea = Addr(mode);
        let v = Reg16(rg);
        Wr16(ea, v);
        SetNZ16(v);
        FV = 0b0
    },
    0x05 => {
        let _ = Fetch();
        let v = Reg16(rg);
        Wr(FetchAddr, v[7 .. 0]);
        Consume(FetchAddr);
        FetchAddr = FetchAddr + 0x0001;
        SetNZ16(v);
        FV = 0b0
    },
    0x03 => {
        let m = Operand16(mode);
        SetNZ16(m);
        FV = 0b0;
        SetReg16(rg, m)
    },
    _ => {
        let m = Operand16(mode);
        let a = Reg16(rg);
        match op {
            0x00 => { let r = Sub16(a, m); Dummy(); SetReg16(rg, r) },
            0x01 => { let r = Add16(a, m); Dummy(); SetReg16(rg, r) },
            0x06 => { let _ = Add16(a, m); Dummy() },
            _ => { let _ = Sub16(a, m); Dummy() }
        }
    }
}

/** The read-modify-write operations: 0 NEG 1 COM 2 LSR 3 ROR 4 ASR 5 ASL
   6 ROL 7 DEC 8 INC 9 TST 10 CLR 11 NEG-or-COM by C 12 DEC with C 13 CLR
   keeping C. Gives the result (TST gives its operand). */

val RmwOp : (bits(8), bits(8)) -> bits(8)

function RmwOp (op, v) = match op {
    0x00 => Sub8(0x00, v, 0b0),
    0x01 => { let r = not_vec(v); SetNZ8(r); FV = 0b0; FC = 0b1; r },
    0x02 => { FC = [v[0]]; let r = 0b0 @ v[7 .. 1]; SetNZ8(r); r },
    0x03 => { let r = FC @ v[7 .. 1]; FC = [v[0]]; SetNZ8(r); r },
    0x04 => { FC = [v[0]]; let r = [v[7]] @ v[7 .. 1]; SetNZ8(r); r },
    0x05 => {
        let r = v[6 .. 0] @ 0b0;
        FC = [v[7]];
        FV = xor_vec([v[7]], [v[6]]);
        SetNZ8(r);
        r
    },
    0x06 => {
        let r = v[6 .. 0] @ FC;
        FV = xor_vec([v[7]], [v[6]]);
        FC = [v[7]];
        SetNZ8(r);
        r
    },
    0x07 => {
        let r = v - 0x01;
        FV = Bit(v == 0x80);
        SetNZ8(r);
        r
    },
    0x08 => {
        let r = v + 0x01;
        FV = Bit(v == 0x7F);
        SetNZ8(r);
        r
    },
    0x09 => { SetNZ8(v); FV = 0b0; v },
    0x0A => { FN = 0b0; FZ = 0b1; FV = 0b0; FC = 0b0; 0x00 },
    0x0B => {
        if FC == 0b1 then {
            let r = not_vec(v);
            SetNZ8(r);
            FV = 0b0;
            FC = 0b1;
            r
        } else Sub8(0x00, v, 0b0)
    },
    0x0C => {
        let r = v - 0x01;
        FC = Bit(v != 0x00);
        FV = Bit(v == 0x80);
        SetNZ8(r);
        r
    },
    _ => { FN = 0b0; FZ = 0b1; FV = 0b0; 0x00 }
}

/** Register mode: mode 4 is A, mode 5 is B. */

val execute_RMW : (bits(8), bits(8)) -> unit

function execute_RMW (mode, op) = {
    if mode == 0x04 | mode == 0x05 then {
        let rg : bits(8) = if mode == 0x04 then 0x00 else 0x01;
        let v = Reg8(rg);
        let r = RmwOp(op, v);
        if op == 0x09 then Vma(1) else {
            Dummy();
            SetReg8(rg, r)
        }
    } else {
        let ea = Addr(mode);
        let v = Rd(ea);
        let r = RmwOp(op, v);
        if op == 0x09 then {
            Vma(1);
            Vma(1)
        } else {
            Dummy();
            Wr(ea, r)
        }
    }
}

val execute_JMP : bits(8) -> unit

function execute_JMP (mode) = {
    let ea = Addr(mode);
    BranchTo(ea, BranchType_JMP)
}

val Subroutine : bits(16) -> unit

function Subroutine (ea) = {
    Wr(S - 0x0001, FetchAddr[7 .. 0]);
    Wr(S - 0x0002, FetchAddr[15 .. 8]);
    S = S - 0x0002;
    BranchTo(ea, BranchType_CALL)
}

val execute_JSR : bits(8) -> unit

function execute_JSR (mode) = {
    let ea = Addr(mode);
    Dummy();
    Vma(1);
    Subroutine(ea)
}

val execute_BSR : unit -> unit

function execute_BSR () = {
    let o = Fetch();
    let ea = FetchAddr + SignExtend(o, 16);
    Vma(3);
    Subroutine(ea)
}

val execute_LBSR : unit -> unit

function execute_LBSR () = {
    let o = Fetch16();
    let ea = FetchAddr + o;
    Vma(4);
    Subroutine(ea)
}

val execute_LBRA : unit -> unit

function execute_LBRA () = {
    let o = Fetch16();
    Vma(2);
    BranchTo(FetchAddr + o, BranchType_JMP)
}

/** cc: 0 BRA 1 BRN 2 BHI 3 BLS 4 BCC 5 BCS 6 BNE 7 BEQ 8 BVC 9 BVS 10 BPL
   11 BMI 12 BGE 13 BLT 14 BGT 15 BLE. */

val CondValue : bits(4) -> bool

function CondValue (cc) = match cc {
    0x0 => true,
    0x1 => false,
    0x2 => FC == 0b0 & FZ == 0b0,
    0x3 => FC == 0b1 | FZ == 0b1,
    0x4 => FC == 0b0,
    0x5 => FC == 0b1,
    0x6 => FZ == 0b0,
    0x7 => FZ == 0b1,
    0x8 => FV == 0b0,
    0x9 => FV == 0b1,
    0xA => FN == 0b0,
    0xB => FN == 0b1,
    0xC => FN == FV,
    0xD => FN != FV,
    0xE => FN == FV & FZ == 0b0,
    _ => FN != FV | FZ == 0b1
}

val execute_BRANCH : bits(4) -> unit

function execute_BRANCH (cc) = {
    let o = Fetch();
    Vma(1);
    let t = FetchAddr + SignExtend(o, 16);
    if CondValue(cc) then BranchTo(t, BranchType_JMP)
}

/** The long branches of page 2: a taken branch has one more cycle, so the
   bus cycles depend on the condition. */

val execute_LBRANCH : bits(4) -> unit

function execute_LBRANCH (cc) = {
    let o = Fetch16();
    Vma(1);
    let t = FetchAddr + o;
    if Decide(CondValue(cc)) then {
        Vma(1);
        BranchTo(t, BranchType_JMP)
    }
}

val execute_NOP : unit -> unit

function execute_NOP () = Dummy()

/** The free-run opcodes stop after the opcode fetch. */

val execute_FREERUN : unit -> unit

function execute_FREERUN () = ()

val execute_X18 : unit -> unit

function execute_X18 () = {
    let m = Rd(FetchAddr);
    let cc = CC_read();
    let c = cc & m;
    let t = c[6 .. 0] @ 0b0;
    CC_write(t | (0b000000 @ [cc[2]] @ 0b0))
}

val execute_ORCC : unit -> unit

function execute_ORCC () = {
    let m = Fetch();
    CC_write(CC_read() | m);
    Dummy()
}

val execute_ANDCC : bool -> unit

function execute_ANDCC (idle) = {
    if idle then Idle(1);
    let m = Fetch();
    CC_write(CC_read() & m);
    Dummy()
}

val execute_SEX : unit -> unit

function execute_SEX () = {
    let h : bits(8) = if B[7] == bitone then 0xFF else 0x00;
    A = h;
    SetNZ16(h @ B);
    Dummy()
}

val execute_DAA : unit -> unit

function execute_DAA () = {
    let lsn = A[3 .. 0];
    let msn = A[7 .. 4];
    let c6 : bits(8) = if unsigned(lsn) > 9 | FH == 0b1 then 0x06 else 0x00;
    let c60a : bits(8) = if unsigned(msn) > 8 & unsigned(lsn) > 9 then 0x60 else 0x00;
    let c60b : bits(8) = if unsigned(msn) > 9 | FC == 0b1 then 0x60 else 0x00;
    let t : bits(9) = ZeroExtend(A, 9) + ZeroExtend(c6 | c60a | c60b, 9);
    FV = 0b0;
    if t[8] == bitone then FC = 0b1;
    A = t[7 .. 0];
    SetNZ8(t[7 .. 0]);
    Dummy()
}

val execute_ABX : unit -> unit

function execute_ABX () = {
    X = X + ZeroExtend(B, 16);
    Dummy();
    Vma(1)
}

val execute_MUL : unit -> unit

function execute_MUL () = {
    let p : bits(16) = mult_bits(ZeroExtend(A, 16), ZeroExtend(B, 16));
    A = p[15 .. 8];
    B = p[7 .. 0];
    FZ = Bit(p == 0x0000);
    FC = [p[7]];
    Dummy();
    Vma(9)
}

/** LEA: 0 X, 1 Y (which set Z), 2 S, 3 U. */

val execute_LEA : bits(8) -> unit

function execute_LEA (rg) = {
    let ea = EaIndexed();
    match rg {
        0x00 => { X = ea; FZ = Bit(ea == 0x0000) },
        0x01 => { Y = ea; FZ = Bit(ea == 0x0000) },
        0x02 => S = ea,
        _ => U = ea
    };
    Vma(1)
}

val ReadTfr : bits(4) -> bits(16)

function ReadTfr (n) = match n {
    0x0 => A @ B,
    0x1 => X,
    0x2 => Y,
    0x3 => U,
    0x4 => S,
    0x5 => FetchAddr,
    0x8 => 0xFF @ A,
    0x9 => 0xFF @ B,
    0xA => CC_read() @ CC_read(),
    0xB => DP @ DP,
    _ => 0xFFFF
}

val ReadExg : bits(4) -> bits(16)

function ReadExg (n) = match n {
    0xA => 0xFF @ CC_read(),
    0xB => 0xFF @ DP,
    _ => ReadTfr(n)
}

val WriteReg : (bits(4), bits(16)) -> unit

function WriteReg (n, v) = match n {
    0x0 => { A = v[15 .. 8]; B = v[7 .. 0] },
    0x1 => X = v,
    0x2 => Y = v,
    0x3 => U = v,
    0x4 => S = v,
    0x5 => BranchTo(v, BranchType_JMP),
    0x8 => A = v[7 .. 0],
    0x9 => B = v[7 .. 0],
    0xA => CC_write(v[7 .. 0]),
    0xB => DP = v[7 .. 0],
    _ => ()
}

val execute_TFR : unit -> unit

function execute_TFR () = {
    let p = Fetch();
    let v = ReadTfr(p[7 .. 4]);
    WriteReg(p[3 .. 0], v);
    Vma(4)
}

val execute_EXG : unit -> unit

function execute_EXG () = {
    let p = Fetch();
    let (r1, r2) : (bits(16), bits(16)) = if p[7] == bitone then
        (ReadTfr(p[7 .. 4]), ReadTfr(p[3 .. 0]))
    else
        (ReadExg(p[7 .. 4]), ReadExg(p[3 .. 0]));
    WriteReg(p[3 .. 0], r1);
    WriteReg(p[7 .. 4], r2);
    Vma(6)
}

/** The stack pointer a push or pull uses: 0 S, 1 U; Other is the other. */

val Sp : bits(1) -> bits(16)

function Sp (u) = if u == 0b1 then U else S

val SetSp : (bits(1), bits(16)) -> unit

function SetSp (u, v) = if u == 0b1 then U = v else S = v

val Other : bits(1) -> bits(16)

function Other (u) = if u == 0b1 then S else U

val SetOther : (bits(1), bits(16)) -> unit

function SetOther (u, v) = if u == 0b1 then S = v else U = v

val PushByte : (bits(1), bits(8)) -> unit

function PushByte (u, v) = {
    let p = Sp(u) - 0x0001;
    SetSp(u, p);
    Wr(p, v)
}

val PushWord : (bits(1), bits(16)) -> unit

function PushWord (u, v) = {
    PushByte(u, v[7 .. 0]);
    PushByte(u, v[15 .. 8])
}

/** Pushes the registers of the mask m, as PSHS (u 0) and PSHU (u 1) do. */

val PushRegs : (bits(1), bits(8)) -> unit

function PushRegs (u, m) = {
    if m[7] == bitone then PushWord(u, FetchAddr);
    if m[6] == bitone then PushWord(u, Other(u));
    if m[5] == bitone then PushWord(u, Y);
    if m[4] == bitone then PushWord(u, X);
    if m[3] == bitone then PushByte(u, DP);
    if m[2] == bitone then PushByte(u, B);
    if m[1] == bitone then PushByte(u, A);
    if m[0] == bitone then PushByte(u, CC_read())
}

val PullByte : bits(1) -> bits(8)

function PullByte (u) = {
    let p = Sp(u);
    let v = Rd(p);
    SetSp(u, p + 0x0001);
    v
}

val PullWord : bits(1) -> bits(16)

function PullWord (u) = {
    let hi = PullByte(u);
    let lo = PullByte(u);
    hi @ lo
}

/** Pulls the registers of the mask m, then reads the byte the pointer is on. */

val PullRegs : (bits(1), bits(8)) -> unit

function PullRegs (u, m) = {
    if m[0] == bitone then CC_write(PullByte(u));
    if m[1] == bitone then A = PullByte(u);
    if m[2] == bitone then B = PullByte(u);
    if m[3] == bitone then DP = PullByte(u);
    if m[4] == bitone then X = PullWord(u);
    if m[5] == bitone then Y = PullWord(u);
    if m[6] == bitone then SetOther(u, PullWord(u));
    if m[7] == bitone then {
        let t = PullWord(u);
        BranchTo(t, BranchType_RET)
    };
    let _ = Rd(Sp(u));
    ()
}

val execute_PSH : bits(1) -> unit

function execute_PSH (u) = {
    let m = Fetch();
    Vma(2);
    let _ = Rd(Sp(u));
    PushRegs(u, m)
}

val execute_PUL : bits(1) -> unit

function execute_PUL (u) = {
    let m = Fetch();
    Vma(2);
    PullRegs(u, m)
}

val execute_RTS : unit -> unit

function execute_RTS () = {
    Dummy();
    PullRegs(0b0, 0x80)
}

val execute_RTI : unit -> unit

function execute_RTI () = {
    Dummy();
    CC_write(PullByte(0b0));
    if Decide(FE == 0b1) then PullRegs(0b0, 0xFE) else PullRegs(0b0, 0x80)
}

/** The interrupt sequence after the opcode: the E flag as given, every
   register pushed, then the I and F flags as given, the vector. */

val Interrupt : (bits(1), bits(1), bits(16)) -> unit

function Interrupt (e, mask, vec) = {
    if e == 0b1 then FE = 0b1;
    Dummy();
    Vma(1);
    PushRegs(0b0, 0xFF);
    if mask == 0b1 then {
        FI = 0b1;
        FF = 0b1
    };
    Vma(1);
    let t = Rd16(vec);
    Vma(1);
    BranchTo(t, BranchType_JMP)
}

val execute_SWI : unit -> unit

function execute_SWI () = Interrupt(0b1, 0b1, 0xFFFA)

val execute_XRES : unit -> unit

function execute_XRES () = Interrupt(0b0, 0b0, 0xFFFE)

/** SYNC: the opcode fetch and a dummy read, then the stop; after it one
   cycle without a bus access. */

val execute_SYNC : unit -> unit

function execute_SYNC () = {
    Dummy();
    WaitSync();
    Idle(1)
}

/** CWAI: clears the CC bits the byte clears, sets E and pushes every
   register; then the stop until a line is asserted, which gives the vector
   the wake-up entry takes. */

val execute_CWAI : unit -> unit

function execute_CWAI () = {
    let m = Fetch();
    CC_write(CC_read() & m);
    Dummy();
    Vma(1);
    FE = 0b1;
    PushRegs(0b0, 0xFF);
    VEC = WaitCwai()
}

val __Decode6809 : bits(8) -> unit

scattered function __Decode6809

function clause __Decode6809 (0x00) = execute_RMW(0x01, 0x00)

function clause __Decode6809 (0x01) = execute_RMW(0x01, 0x00)

function clause __Decode6809 (0x02) = execute_RMW(0x01, 0x0B)

function clause __Decode6809 (0x03) = execute_RMW(0x01, 0x01)

function clause __Decode6809 (0x04) = execute_RMW(0x01, 0x02)

function clause __Decode6809 (0x05) = execute_RMW(0x01, 0x02)

function clause __Decode6809 (0x06) = execute_RMW(0x01, 0x03)

function clause __Decode6809 (0x07) = execute_RMW(0x01, 0x04)

function clause __Decode6809 (0x08) = execute_RMW(0x01, 0x05)

function clause __Decode6809 (0x09) = execute_RMW(0x01, 0x06)

function clause __Decode6809 (0x0A) = execute_RMW(0x01, 0x07)

function clause __Decode6809 (0x0B) = execute_RMW(0x01, 0x0C)

function clause __Decode6809 (0x0C) = execute_RMW(0x01, 0x08)

function clause __Decode6809 (0x0D) = execute_RMW(0x01, 0x09)

function clause __Decode6809 (0x0E) = execute_JMP(0x01)

function clause __Decode6809 (0x0F) = execute_RMW(0x01, 0x0A)

function clause __Decode6809 (0x12) = execute_NOP()

function clause __Decode6809 (0x13) = execute_SYNC()

function clause __Decode6809 (0x14) = execute_FREERUN()

function clause __Decode6809 (0x15) = execute_FREERUN()

function clause __Decode6809 (0x16) = execute_LBRA()

function clause __Decode6809 (0x17) = execute_LBSR()

function clause __Decode6809 (0x18) = execute_X18()

function clause __Decode6809 (0x19) = execute_DAA()

function clause __Decode6809 (0x1A) = execute_ORCC()

function clause __Decode6809 (0x1B) = execute_NOP()

function clause __Decode6809 (0x1C) = execute_ANDCC(false)

function clause __Decode6809 (0x1D) = execute_SEX()

function clause __Decode6809 (0x1E) = execute_EXG()

function clause __Decode6809 (0x1F) = execute_TFR()

function clause __Decode6809 (0x20) = execute_BRANCH(0x0)

function clause __Decode6809 (0x21) = execute_BRANCH(0x1)

function clause __Decode6809 (0x22) = execute_BRANCH(0x2)

function clause __Decode6809 (0x23) = execute_BRANCH(0x3)

function clause __Decode6809 (0x24) = execute_BRANCH(0x4)

function clause __Decode6809 (0x25) = execute_BRANCH(0x5)

function clause __Decode6809 (0x26) = execute_BRANCH(0x6)

function clause __Decode6809 (0x27) = execute_BRANCH(0x7)

function clause __Decode6809 (0x28) = execute_BRANCH(0x8)

function clause __Decode6809 (0x29) = execute_BRANCH(0x9)

function clause __Decode6809 (0x2A) = execute_BRANCH(0xA)

function clause __Decode6809 (0x2B) = execute_BRANCH(0xB)

function clause __Decode6809 (0x2C) = execute_BRANCH(0xC)

function clause __Decode6809 (0x2D) = execute_BRANCH(0xD)

function clause __Decode6809 (0x2E) = execute_BRANCH(0xE)

function clause __Decode6809 (0x2F) = execute_BRANCH(0xF)

function clause __Decode6809 (0x30) = execute_LEA(0x00)

function clause __Decode6809 (0x31) = execute_LEA(0x01)

function clause __Decode6809 (0x32) = execute_LEA(0x02)

function clause __Decode6809 (0x33) = execute_LEA(0x03)

function clause __Decode6809 (0x34) = execute_PSH(0b0)

function clause __Decode6809 (0x35) = execute_PUL(0b0)

function clause __Decode6809 (0x36) = execute_PSH(0b1)

function clause __Decode6809 (0x37) = execute_PUL(0b1)

function clause __Decode6809 (0x38) = execute_ANDCC(true)

function clause __Decode6809 (0x39) = execute_RTS()

function clause __Decode6809 (0x3A) = execute_ABX()

function clause __Decode6809 (0x3B) = execute_RTI()

function clause __Decode6809 (0x3C) = execute_CWAI()

function clause __Decode6809 (0x3D) = execute_MUL()

function clause __Decode6809 (0x3E) = execute_XRES()

function clause __Decode6809 (0x3F) = execute_SWI()

function clause __Decode6809 (0x40) = execute_RMW(0x04, 0x00)

function clause __Decode6809 (0x41) = execute_RMW(0x04, 0x00)

function clause __Decode6809 (0x42) = execute_RMW(0x04, 0x0B)

function clause __Decode6809 (0x43) = execute_RMW(0x04, 0x01)

function clause __Decode6809 (0x44) = execute_RMW(0x04, 0x02)

function clause __Decode6809 (0x45) = execute_RMW(0x04, 0x02)

function clause __Decode6809 (0x46) = execute_RMW(0x04, 0x03)

function clause __Decode6809 (0x47) = execute_RMW(0x04, 0x04)

function clause __Decode6809 (0x48) = execute_RMW(0x04, 0x05)

function clause __Decode6809 (0x49) = execute_RMW(0x04, 0x06)

function clause __Decode6809 (0x4A) = execute_RMW(0x04, 0x07)

function clause __Decode6809 (0x4B) = execute_RMW(0x04, 0x0C)

function clause __Decode6809 (0x4C) = execute_RMW(0x04, 0x08)

function clause __Decode6809 (0x4D) = execute_RMW(0x04, 0x09)

function clause __Decode6809 (0x4E) = execute_RMW(0x04, 0x0D)

function clause __Decode6809 (0x4F) = execute_RMW(0x04, 0x0A)

function clause __Decode6809 (0x50) = execute_RMW(0x05, 0x00)

function clause __Decode6809 (0x51) = execute_RMW(0x05, 0x00)

function clause __Decode6809 (0x52) = execute_RMW(0x05, 0x0B)

function clause __Decode6809 (0x53) = execute_RMW(0x05, 0x01)

function clause __Decode6809 (0x54) = execute_RMW(0x05, 0x02)

function clause __Decode6809 (0x55) = execute_RMW(0x05, 0x02)

function clause __Decode6809 (0x56) = execute_RMW(0x05, 0x03)

function clause __Decode6809 (0x57) = execute_RMW(0x05, 0x04)

function clause __Decode6809 (0x58) = execute_RMW(0x05, 0x05)

function clause __Decode6809 (0x59) = execute_RMW(0x05, 0x06)

function clause __Decode6809 (0x5A) = execute_RMW(0x05, 0x07)

function clause __Decode6809 (0x5B) = execute_RMW(0x05, 0x0C)

function clause __Decode6809 (0x5C) = execute_RMW(0x05, 0x08)

function clause __Decode6809 (0x5D) = execute_RMW(0x05, 0x09)

function clause __Decode6809 (0x5E) = execute_RMW(0x05, 0x0D)

function clause __Decode6809 (0x5F) = execute_RMW(0x05, 0x0A)

function clause __Decode6809 (0x60) = execute_RMW(0x02, 0x00)

function clause __Decode6809 (0x61) = execute_RMW(0x02, 0x00)

function clause __Decode6809 (0x62) = execute_RMW(0x02, 0x0B)

function clause __Decode6809 (0x63) = execute_RMW(0x02, 0x01)

function clause __Decode6809 (0x64) = execute_RMW(0x02, 0x02)

function clause __Decode6809 (0x65) = execute_RMW(0x02, 0x02)

function clause __Decode6809 (0x66) = execute_RMW(0x02, 0x03)

function clause __Decode6809 (0x67) = execute_RMW(0x02, 0x04)

function clause __Decode6809 (0x68) = execute_RMW(0x02, 0x05)

function clause __Decode6809 (0x69) = execute_RMW(0x02, 0x06)

function clause __Decode6809 (0x6A) = execute_RMW(0x02, 0x07)

function clause __Decode6809 (0x6B) = execute_RMW(0x02, 0x0C)

function clause __Decode6809 (0x6C) = execute_RMW(0x02, 0x08)

function clause __Decode6809 (0x6D) = execute_RMW(0x02, 0x09)

function clause __Decode6809 (0x6E) = execute_JMP(0x02)

function clause __Decode6809 (0x6F) = execute_RMW(0x02, 0x0A)

function clause __Decode6809 (0x70) = execute_RMW(0x03, 0x00)

function clause __Decode6809 (0x71) = execute_RMW(0x03, 0x00)

function clause __Decode6809 (0x72) = execute_RMW(0x03, 0x0B)

function clause __Decode6809 (0x73) = execute_RMW(0x03, 0x01)

function clause __Decode6809 (0x74) = execute_RMW(0x03, 0x02)

function clause __Decode6809 (0x75) = execute_RMW(0x03, 0x02)

function clause __Decode6809 (0x76) = execute_RMW(0x03, 0x03)

function clause __Decode6809 (0x77) = execute_RMW(0x03, 0x04)

function clause __Decode6809 (0x78) = execute_RMW(0x03, 0x05)

function clause __Decode6809 (0x79) = execute_RMW(0x03, 0x06)

function clause __Decode6809 (0x7A) = execute_RMW(0x03, 0x07)

function clause __Decode6809 (0x7B) = execute_RMW(0x03, 0x0C)

function clause __Decode6809 (0x7C) = execute_RMW(0x03, 0x08)

function clause __Decode6809 (0x7D) = execute_RMW(0x03, 0x09)

function clause __Decode6809 (0x7E) = execute_JMP(0x03)

function clause __Decode6809 (0x7F) = execute_RMW(0x03, 0x0A)

function clause __Decode6809 (0x80) = execute_ALU8(0x00, 0x00, 0x00)

function clause __Decode6809 (0x81) = execute_ALU8(0x00, 0x00, 0x01)

function clause __Decode6809 (0x82) = execute_ALU8(0x00, 0x00, 0x02)

function clause __Decode6809 (0x83) = execute_ALU16(0x00, 0x00, 0x00)

function clause __Decode6809 (0x84) = execute_ALU8(0x00, 0x00, 0x04)

function clause __Decode6809 (0x85) = execute_ALU8(0x00, 0x00, 0x05)

function clause __Decode6809 (0x86) = execute_ALU8(0x00, 0x00, 0x06)

function clause __Decode6809 (0x87) = execute_ALU8(0x00, 0x00, 0x0F)

function clause __Decode6809 (0x88) = execute_ALU8(0x00, 0x00, 0x08)

function clause __Decode6809 (0x89) = execute_ALU8(0x00, 0x00, 0x09)

function clause __Decode6809 (0x8A) = execute_ALU8(0x00, 0x00, 0x0A)

function clause __Decode6809 (0x8B) = execute_ALU8(0x00, 0x00, 0x0B)

function clause __Decode6809 (0x8C) = execute_ALU16(0x00, 0x01, 0x02)

function clause __Decode6809 (0x8D) = execute_BSR()

function clause __Decode6809 (0x8E) = execute_ALU16(0x00, 0x01, 0x03)

function clause __Decode6809 (0x8F) = execute_ALU16(0x00, 0x01, 0x05)

function clause __Decode6809 (0x90) = execute_ALU8(0x01, 0x00, 0x00)

function clause __Decode6809 (0x91) = execute_ALU8(0x01, 0x00, 0x01)

function clause __Decode6809 (0x92) = execute_ALU8(0x01, 0x00, 0x02)

function clause __Decode6809 (0x93) = execute_ALU16(0x01, 0x00, 0x00)

function clause __Decode6809 (0x94) = execute_ALU8(0x01, 0x00, 0x04)

function clause __Decode6809 (0x95) = execute_ALU8(0x01, 0x00, 0x05)

function clause __Decode6809 (0x96) = execute_ALU8(0x01, 0x00, 0x06)

function clause __Decode6809 (0x97) = execute_ALU8(0x01, 0x00, 0x07)

function clause __Decode6809 (0x98) = execute_ALU8(0x01, 0x00, 0x08)

function clause __Decode6809 (0x99) = execute_ALU8(0x01, 0x00, 0x09)

function clause __Decode6809 (0x9A) = execute_ALU8(0x01, 0x00, 0x0A)

function clause __Decode6809 (0x9B) = execute_ALU8(0x01, 0x00, 0x0B)

function clause __Decode6809 (0x9C) = execute_ALU16(0x01, 0x01, 0x02)

function clause __Decode6809 (0x9D) = execute_JSR(0x01)

function clause __Decode6809 (0x9E) = execute_ALU16(0x01, 0x01, 0x03)

function clause __Decode6809 (0x9F) = execute_ALU16(0x01, 0x01, 0x04)

function clause __Decode6809 (0xA0) = execute_ALU8(0x02, 0x00, 0x00)

function clause __Decode6809 (0xA1) = execute_ALU8(0x02, 0x00, 0x01)

function clause __Decode6809 (0xA2) = execute_ALU8(0x02, 0x00, 0x02)

function clause __Decode6809 (0xA3) = execute_ALU16(0x02, 0x00, 0x00)

function clause __Decode6809 (0xA4) = execute_ALU8(0x02, 0x00, 0x04)

function clause __Decode6809 (0xA5) = execute_ALU8(0x02, 0x00, 0x05)

function clause __Decode6809 (0xA6) = execute_ALU8(0x02, 0x00, 0x06)

function clause __Decode6809 (0xA7) = execute_ALU8(0x02, 0x00, 0x07)

function clause __Decode6809 (0xA8) = execute_ALU8(0x02, 0x00, 0x08)

function clause __Decode6809 (0xA9) = execute_ALU8(0x02, 0x00, 0x09)

function clause __Decode6809 (0xAA) = execute_ALU8(0x02, 0x00, 0x0A)

function clause __Decode6809 (0xAB) = execute_ALU8(0x02, 0x00, 0x0B)

function clause __Decode6809 (0xAC) = execute_ALU16(0x02, 0x01, 0x02)

function clause __Decode6809 (0xAD) = execute_JSR(0x02)

function clause __Decode6809 (0xAE) = execute_ALU16(0x02, 0x01, 0x03)

function clause __Decode6809 (0xAF) = execute_ALU16(0x02, 0x01, 0x04)

function clause __Decode6809 (0xB0) = execute_ALU8(0x03, 0x00, 0x00)

function clause __Decode6809 (0xB1) = execute_ALU8(0x03, 0x00, 0x01)

function clause __Decode6809 (0xB2) = execute_ALU8(0x03, 0x00, 0x02)

function clause __Decode6809 (0xB3) = execute_ALU16(0x03, 0x00, 0x00)

function clause __Decode6809 (0xB4) = execute_ALU8(0x03, 0x00, 0x04)

function clause __Decode6809 (0xB5) = execute_ALU8(0x03, 0x00, 0x05)

function clause __Decode6809 (0xB6) = execute_ALU8(0x03, 0x00, 0x06)

function clause __Decode6809 (0xB7) = execute_ALU8(0x03, 0x00, 0x07)

function clause __Decode6809 (0xB8) = execute_ALU8(0x03, 0x00, 0x08)

function clause __Decode6809 (0xB9) = execute_ALU8(0x03, 0x00, 0x09)

function clause __Decode6809 (0xBA) = execute_ALU8(0x03, 0x00, 0x0A)

function clause __Decode6809 (0xBB) = execute_ALU8(0x03, 0x00, 0x0B)

function clause __Decode6809 (0xBC) = execute_ALU16(0x03, 0x01, 0x02)

function clause __Decode6809 (0xBD) = execute_JSR(0x03)

function clause __Decode6809 (0xBE) = execute_ALU16(0x03, 0x01, 0x03)

function clause __Decode6809 (0xBF) = execute_ALU16(0x03, 0x01, 0x04)

function clause __Decode6809 (0xC0) = execute_ALU8(0x00, 0x01, 0x00)

function clause __Decode6809 (0xC1) = execute_ALU8(0x00, 0x01, 0x01)

function clause __Decode6809 (0xC2) = execute_ALU8(0x00, 0x01, 0x02)

function clause __Decode6809 (0xC3) = execute_ALU16(0x00, 0x00, 0x01)

function clause __Decode6809 (0xC4) = execute_ALU8(0x00, 0x01, 0x04)

function clause __Decode6809 (0xC5) = execute_ALU8(0x00, 0x01, 0x05)

function clause __Decode6809 (0xC6) = execute_ALU8(0x00, 0x01, 0x06)

function clause __Decode6809 (0xC7) = execute_ALU8(0x00, 0x01, 0x0F)

function clause __Decode6809 (0xC8) = execute_ALU8(0x00, 0x01, 0x08)

function clause __Decode6809 (0xC9) = execute_ALU8(0x00, 0x01, 0x09)

function clause __Decode6809 (0xCA) = execute_ALU8(0x00, 0x01, 0x0A)

function clause __Decode6809 (0xCB) = execute_ALU8(0x00, 0x01, 0x0B)

function clause __Decode6809 (0xCC) = execute_ALU16(0x00, 0x00, 0x03)

function clause __Decode6809 (0xCD) = execute_FREERUN()

function clause __Decode6809 (0xCE) = execute_ALU16(0x00, 0x03, 0x03)

function clause __Decode6809 (0xCF) = execute_ALU16(0x00, 0x03, 0x05)

function clause __Decode6809 (0xD0) = execute_ALU8(0x01, 0x01, 0x00)

function clause __Decode6809 (0xD1) = execute_ALU8(0x01, 0x01, 0x01)

function clause __Decode6809 (0xD2) = execute_ALU8(0x01, 0x01, 0x02)

function clause __Decode6809 (0xD3) = execute_ALU16(0x01, 0x00, 0x01)

function clause __Decode6809 (0xD4) = execute_ALU8(0x01, 0x01, 0x04)

function clause __Decode6809 (0xD5) = execute_ALU8(0x01, 0x01, 0x05)

function clause __Decode6809 (0xD6) = execute_ALU8(0x01, 0x01, 0x06)

function clause __Decode6809 (0xD7) = execute_ALU8(0x01, 0x01, 0x07)

function clause __Decode6809 (0xD8) = execute_ALU8(0x01, 0x01, 0x08)

function clause __Decode6809 (0xD9) = execute_ALU8(0x01, 0x01, 0x09)

function clause __Decode6809 (0xDA) = execute_ALU8(0x01, 0x01, 0x0A)

function clause __Decode6809 (0xDB) = execute_ALU8(0x01, 0x01, 0x0B)

function clause __Decode6809 (0xDC) = execute_ALU16(0x01, 0x00, 0x03)

function clause __Decode6809 (0xDD) = execute_ALU16(0x01, 0x00, 0x04)

function clause __Decode6809 (0xDE) = execute_ALU16(0x01, 0x03, 0x03)

function clause __Decode6809 (0xDF) = execute_ALU16(0x01, 0x03, 0x04)

function clause __Decode6809 (0xE0) = execute_ALU8(0x02, 0x01, 0x00)

function clause __Decode6809 (0xE1) = execute_ALU8(0x02, 0x01, 0x01)

function clause __Decode6809 (0xE2) = execute_ALU8(0x02, 0x01, 0x02)

function clause __Decode6809 (0xE3) = execute_ALU16(0x02, 0x00, 0x01)

function clause __Decode6809 (0xE4) = execute_ALU8(0x02, 0x01, 0x04)

function clause __Decode6809 (0xE5) = execute_ALU8(0x02, 0x01, 0x05)

function clause __Decode6809 (0xE6) = execute_ALU8(0x02, 0x01, 0x06)

function clause __Decode6809 (0xE7) = execute_ALU8(0x02, 0x01, 0x07)

function clause __Decode6809 (0xE8) = execute_ALU8(0x02, 0x01, 0x08)

function clause __Decode6809 (0xE9) = execute_ALU8(0x02, 0x01, 0x09)

function clause __Decode6809 (0xEA) = execute_ALU8(0x02, 0x01, 0x0A)

function clause __Decode6809 (0xEB) = execute_ALU8(0x02, 0x01, 0x0B)

function clause __Decode6809 (0xEC) = execute_ALU16(0x02, 0x00, 0x03)

function clause __Decode6809 (0xED) = execute_ALU16(0x02, 0x00, 0x04)

function clause __Decode6809 (0xEE) = execute_ALU16(0x02, 0x03, 0x03)

function clause __Decode6809 (0xEF) = execute_ALU16(0x02, 0x03, 0x04)

function clause __Decode6809 (0xF0) = execute_ALU8(0x03, 0x01, 0x00)

function clause __Decode6809 (0xF1) = execute_ALU8(0x03, 0x01, 0x01)

function clause __Decode6809 (0xF2) = execute_ALU8(0x03, 0x01, 0x02)

function clause __Decode6809 (0xF3) = execute_ALU16(0x03, 0x00, 0x01)

function clause __Decode6809 (0xF4) = execute_ALU8(0x03, 0x01, 0x04)

function clause __Decode6809 (0xF5) = execute_ALU8(0x03, 0x01, 0x05)

function clause __Decode6809 (0xF6) = execute_ALU8(0x03, 0x01, 0x06)

function clause __Decode6809 (0xF7) = execute_ALU8(0x03, 0x01, 0x07)

function clause __Decode6809 (0xF8) = execute_ALU8(0x03, 0x01, 0x08)

function clause __Decode6809 (0xF9) = execute_ALU8(0x03, 0x01, 0x09)

function clause __Decode6809 (0xFA) = execute_ALU8(0x03, 0x01, 0x0A)

function clause __Decode6809 (0xFB) = execute_ALU8(0x03, 0x01, 0x0B)

function clause __Decode6809 (0xFC) = execute_ALU16(0x03, 0x00, 0x03)

function clause __Decode6809 (0xFD) = execute_ALU16(0x03, 0x00, 0x04)

function clause __Decode6809 (0xFE) = execute_ALU16(0x03, 0x03, 0x03)

function clause __Decode6809 (0xFF) = execute_ALU16(0x03, 0x03, 0x04)

/** Page 2 (prefix 0x10): the long branches, SWI2, the compares of D and Y,
   the loads and stores of Y and S. */

val __Decode6809P2 : bits(8) -> unit

scattered function __Decode6809P2

function clause __Decode6809P2 (0x20) = execute_LBRANCH(0x0)

function clause __Decode6809P2 (0x21) = execute_LBRANCH(0x1)

function clause __Decode6809P2 (0x22) = execute_LBRANCH(0x2)

function clause __Decode6809P2 (0x23) = execute_LBRANCH(0x3)

function clause __Decode6809P2 (0x24) = execute_LBRANCH(0x4)

function clause __Decode6809P2 (0x25) = execute_LBRANCH(0x5)

function clause __Decode6809P2 (0x26) = execute_LBRANCH(0x6)

function clause __Decode6809P2 (0x27) = execute_LBRANCH(0x7)

function clause __Decode6809P2 (0x28) = execute_LBRANCH(0x8)

function clause __Decode6809P2 (0x29) = execute_LBRANCH(0x9)

function clause __Decode6809P2 (0x2A) = execute_LBRANCH(0xA)

function clause __Decode6809P2 (0x2B) = execute_LBRANCH(0xB)

function clause __Decode6809P2 (0x2C) = execute_LBRANCH(0xC)

function clause __Decode6809P2 (0x2D) = execute_LBRANCH(0xD)

function clause __Decode6809P2 (0x2E) = execute_LBRANCH(0xE)

function clause __Decode6809P2 (0x2F) = execute_LBRANCH(0xF)

function clause __Decode6809P2 (0x3E) = Interrupt(0b0, 0b0, 0xFFF4)

function clause __Decode6809P2 (0x3F) = Interrupt(0b1, 0b0, 0xFFF4)

function clause __Decode6809P2 (0x83) = execute_ALU16(0x00, 0x00, 0x02)

function clause __Decode6809P2 (0x87) = execute_ALU8(0x00, 0x00, 0x0F)

function clause __Decode6809P2 (0x8C) = execute_ALU16(0x00, 0x02, 0x02)

function clause __Decode6809P2 (0x8E) = execute_ALU16(0x00, 0x02, 0x03)

function clause __Decode6809P2 (0x8F) = execute_ALU16(0x00, 0x02, 0x05)

function clause __Decode6809P2 (0x93) = execute_ALU16(0x01, 0x00, 0x02)

function clause __Decode6809P2 (0x9C) = execute_ALU16(0x01, 0x02, 0x02)

function clause __Decode6809P2 (0x9E) = execute_ALU16(0x01, 0x02, 0x03)

function clause __Decode6809P2 (0x9F) = execute_ALU16(0x01, 0x02, 0x04)

function clause __Decode6809P2 (0xA3) = execute_ALU16(0x02, 0x00, 0x02)

function clause __Decode6809P2 (0xAC) = execute_ALU16(0x02, 0x02, 0x02)

function clause __Decode6809P2 (0xAE) = execute_ALU16(0x02, 0x02, 0x03)

function clause __Decode6809P2 (0xAF) = execute_ALU16(0x02, 0x02, 0x04)

function clause __Decode6809P2 (0xB3) = execute_ALU16(0x03, 0x00, 0x02)

function clause __Decode6809P2 (0xBC) = execute_ALU16(0x03, 0x02, 0x02)

function clause __Decode6809P2 (0xBE) = execute_ALU16(0x03, 0x02, 0x03)

function clause __Decode6809P2 (0xBF) = execute_ALU16(0x03, 0x02, 0x04)

function clause __Decode6809P2 (0xC3) = execute_ALU16(0x00, 0x00, 0x06)

function clause __Decode6809P2 (0xC7) = execute_ALU8(0x00, 0x01, 0x0F)

function clause __Decode6809P2 (0xCE) = execute_ALU16(0x00, 0x04, 0x03)

function clause __Decode6809P2 (0xCF) = execute_ALU16(0x00, 0x04, 0x05)

function clause __Decode6809P2 (0xD3) = execute_ALU16(0x01, 0x00, 0x06)

function clause __Decode6809P2 (0xDE) = execute_ALU16(0x01, 0x04, 0x03)

function clause __Decode6809P2 (0xDF) = execute_ALU16(0x01, 0x04, 0x04)

function clause __Decode6809P2 (0xE3) = execute_ALU16(0x02, 0x00, 0x06)

function clause __Decode6809P2 (0xEE) = execute_ALU16(0x02, 0x04, 0x03)

function clause __Decode6809P2 (0xEF) = execute_ALU16(0x02, 0x04, 0x04)

function clause __Decode6809P2 (0xF3) = execute_ALU16(0x03, 0x00, 0x06)

function clause __Decode6809P2 (0xFE) = execute_ALU16(0x03, 0x04, 0x03)

function clause __Decode6809P2 (0xFF) = execute_ALU16(0x03, 0x04, 0x04)

/** Page 3 (prefix 0x11): FIRQ's software form, SWI3, the compares of U and
   S, and the undocumented store-immediates and adds. */

val __Decode6809P3 : bits(8) -> unit

scattered function __Decode6809P3

function clause __Decode6809P3 (0x3E) = Interrupt(0b0, 0b0, 0xFFF6)

function clause __Decode6809P3 (0x3F) = Interrupt(0b1, 0b0, 0xFFF2)

function clause __Decode6809P3 (0x83) = execute_ALU16(0x00, 0x03, 0x02)

function clause __Decode6809P3 (0x87) = execute_ALU8(0x00, 0x00, 0x0F)

function clause __Decode6809P3 (0x8C) = execute_ALU16(0x00, 0x04, 0x02)

function clause __Decode6809P3 (0x8F) = execute_ALU16(0x00, 0x01, 0x05)

function clause __Decode6809P3 (0x93) = execute_ALU16(0x01, 0x03, 0x02)

function clause __Decode6809P3 (0x9C) = execute_ALU16(0x01, 0x04, 0x02)

function clause __Decode6809P3 (0xA3) = execute_ALU16(0x02, 0x03, 0x02)

function clause __Decode6809P3 (0xAC) = execute_ALU16(0x02, 0x04, 0x02)

function clause __Decode6809P3 (0xB3) = execute_ALU16(0x03, 0x03, 0x02)

function clause __Decode6809P3 (0xBC) = execute_ALU16(0x03, 0x04, 0x02)

function clause __Decode6809P3 (0xC3) = execute_ALU16(0x00, 0x03, 0x06)

function clause __Decode6809P3 (0xC7) = execute_ALU8(0x00, 0x01, 0x0F)

function clause __Decode6809P3 (0xCF) = execute_ALU16(0x00, 0x03, 0x05)

function clause __Decode6809P3 (0xD3) = execute_ALU16(0x01, 0x03, 0x06)

function clause __Decode6809P3 (0xE3) = execute_ALU16(0x02, 0x03, 0x06)

function clause __Decode6809P3 (0xF3) = execute_ALU16(0x03, 0x03, 0x06)

/** An interrupt line accepted between instructions, the return address
   PC: two reads at it (the aborted fetch), the push of the registers in
   the mask, the vector. */

val Accept : (bits(1), bits(8), bits(1), bits(16)) -> unit

function Accept (e, pushed, mask_f, vec) = {
    FetchAddr = PC;
    Dummy();
    Dummy();
    Vma(1);
    FE = e;
    PushRegs(0b0, pushed);
    FI = 0b1;
    if mask_f == 0b1 then FF = 0b1;
    Vma(1);
    let t = Rd16(vec);
    Vma(1);
    BranchTo(t, BranchType_JMP)
}

val AcceptReset : unit -> unit

function AcceptReset () = {
    DP = 0x00;
    FI = 0b1;
    FF = 0b1;
    Vma(1);
    let t = Rd16(0xFFFE);
    Vma(1);
    BranchTo(t, BranchType_JMP)
}

/** The vector fetch after CWAI: the mask bits and the vector the line
   chose, which the stop left in VEC. */

val AcceptWake : unit -> unit

function AcceptWake () = {
    FI = 0b1;
    if VEC != 0xFFF8 then FF = 0b1;
    Vma(1);
    let t = Rd16(VEC);
    Vma(1);
    BranchTo(t, BranchType_JMP)
}

val __6809_Accept : bits(3) -> unit

scattered function __6809_Accept

function clause __6809_Accept (0b000) = Accept(0b1, 0xFF, 0b0, 0xFFF8)

function clause __6809_Accept (0b001) = Accept(0b0, 0x81, 0b1, 0xFFF6)

function clause __6809_Accept (0b010) = Accept(0b1, 0xFF, 0b1, 0xFFFC)

function clause __6809_Accept (0b011) = AcceptReset()

function clause __6809_Accept (0b100) = AcceptWake()
