/*!
The Sony SPC700 instruction set (the SNES sound CPU, the S-SMP's core): all
256 opcodes. Part of relift, MIT licensed; our own work from the fullsnes
and SNESdev wiki SPC700 pages and the bus cycles SingleStepTests spc700
records.

State: A, X, Y and SP (8 bits each; YA is Y and A as one 16-bit value),
the flags of PSW one bit each (N V P B H I Z C, bits 7 to 0), and PC, the
16-bit address of the instruction (known at lift time). P selects the
direct page: 0x00xx when clear, 0x01xx when set. The stack is in page 1.

Every bus cycle is a cut call in order: MemFetch for the instruction's
own bytes (known at lift time), MemDummy for the read of the byte after a
one-byte opcode (its value is never used), MemRead and MemWrite for the
data cycles, and Idle for an internal cycle, which puts nothing on the bus.
Only an internal cycle may depend on run-time state (a taken branch); a
memory cycle never does. BranchTo is a control transfer; an instruction
without one goes on to the next. Sleep and Stop are the per-CPU layer's
SLEEP and STOP, entered after the first round of the halt loop (a read of
the next byte, an internal cycle). The SNES has no interrupt lines into
the SPC700, so BRK (vector 0xFFDE) is the only interrupt entry, and it is
an opcode.
*/

default Order dec

$include <prelude.sail>

register A : bits(8)
register X : bits(8)
register Y : bits(8)
register SP : bits(8)
register FN : bits(1)
register FV : bits(1)
register FP : bits(1)
register FB : bits(1)
register FH : bits(1)
register FI : bits(1)
register FZ : bits(1)
register FC : bits(1)
register PC : bits(16)

/** Lift-time value of the model: the address of the next instruction
   byte. */
register FetchAddr : bits(16)

enum BranchType = {BranchType_JMP, BranchType_CALL, BranchType_RET}

val MemFetch : bits(16) -> bits(8)

val MemDummy : bits(16) -> unit

val MemRead : bits(16) -> bits(8)

val MemWrite : (bits(16), bits(8)) -> unit

val Idle : unit -> unit

val BranchTo : (bits(16), BranchType) -> unit

val Sleep : unit -> unit

val Stop : unit -> unit

val ZeroExtend : forall 'n 'm, 'm >= 'n. (bits('n), int('m)) -> bits('m)

function ZeroExtend (x, m) = sail_zero_extend(x, m)

val SignExtend : forall 'n 'm, 'm >= 'n. (bits('n), int('m)) -> bits('m)

function SignExtend (x, m) = sail_sign_extend(x, m)

val Bit : bool -> bits(1)

function Bit (b) = if b then 0b1 else 0b0

val Begin : unit -> unit

function Begin () = {
    let op = MemFetch(PC);
    FetchAddr = PC + 0x0001
}

val Fetch : unit -> bits(8)

function Fetch () = {
    let v = MemFetch(FetchAddr);
    FetchAddr = FetchAddr + 0x0001;
    v
}

/** The read of the byte after a one-byte opcode. */

val Dummy : unit -> unit

function Dummy () = MemDummy(FetchAddr)

val Rd : bits(16) -> bits(8)

function Rd (a) = MemRead(a)

val Wr : (bits(16), bits(8)) -> unit

function Wr (a, v) = MemWrite(a, v)

/** The direct page address of the offset `o`. */

val DP : bits(8) -> bits(16)

function DP (o) = 0b0000000 @ FP @ o

val PSW : unit -> bits(8)

function PSW () = FN @ FV @ FP @ FB @ FH @ FI @ FZ @ FC

val SetPSW : bits(8) -> unit

function SetPSW (v) = {
    FN = [v[7]];
    FV = [v[6]];
    FP = [v[5]];
    FB = [v[4]];
    FH = [v[3]];
    FI = [v[2]];
    FZ = [v[1]];
    FC = [v[0]]
}

val Push : bits(8) -> unit

function Push (v) = {
    Wr(0x01 @ SP, v);
    SP = SP - 0x01
}

val Pull : unit -> bits(8)

function Pull () = {
    SP = SP + 0x01;
    Rd(0x01 @ SP)
}

val SetNZ : bits(8) -> unit

function SetNZ (v) = {
    FN = [v[7]];
    FZ = Bit(v == 0x00)
}

val Adc : (bits(8), bits(8)) -> bits(8)

function Adc (x, y) = {
    let s : bits(9) = ZeroExtend(x, 9) + ZeroExtend(y, 9) + ZeroExtend(FC, 9);
    let r : bits(8) = s[7 .. 0];
    FC = [s[8]];
    FH = [xor_vec(xor_vec(x, y), r)[4]];
    FV = [(not_vec(xor_vec(x, y)) & xor_vec(x, r))[7]];
    SetNZ(r);
    r
}

val Cmp : (bits(8), bits(8)) -> unit

function Cmp (x, y) = {
    let d : bits(9) = ZeroExtend(x, 9) - ZeroExtend(y, 9);
    FC = not_vec([d[8]]);
    SetNZ(d[7 .. 0])
}

/** The two-operand operations: 0 OR 1 AND 2 EOR 3 CMP 4 ADC 5 SBC 6 MOV
   (the value read, with N and Z). CMP leaves `x`. */

val Alu : (bits(8), bits(8), bits(8)) -> bits(8)

function Alu (op, x, y) = match op {
    0x00 => { let r = x | y; SetNZ(r); r },
    0x01 => { let r = x & y; SetNZ(r); r },
    0x02 => { let r = xor_vec(x, y); SetNZ(r); r },
    0x03 => { Cmp(x, y); x },
    0x04 => Adc(x, y),
    0x05 => Adc(x, not_vec(y)),
    _ => { SetNZ(y); y }
}

/** The one-operand operations: 0 ASL 1 ROL 2 LSR 3 ROR 4 DEC 5 INC. */

val Shift : (bits(8), bits(8)) -> bits(8)

function Shift (op, v) = {
    let r : bits(8) = match op {
        0x00 => { FC = [v[7]]; v[6 .. 0] @ 0b0 },
        0x01 => { let c = FC; FC = [v[7]]; v[6 .. 0] @ c },
        0x02 => { FC = [v[0]]; 0b0 @ v[7 .. 1] },
        0x03 => { let c = FC; FC = [v[0]]; c @ v[7 .. 1] },
        0x04 => v - 0x01,
        _ => v + 0x01
    };
    SetNZ(r);
    r
}

val GetR : bits(8) -> bits(8)

function GetR (r) = match r {
    0x00 => A,
    0x01 => X,
    _ => Y
}

val SetR : (bits(8), bits(8)) -> unit

function SetR (r, v) = match r {
    0x00 => A = v,
    0x01 => X = v,
    _ => Y = v
}

/** Addressing: 1 d 2 d+X 3 !a 4 !a+X 5 !a+Y 6 (X) 7 [d+X] 8 [d]+Y 9 d+Y.
   EA runs the cycles before the access and gives its address; `w` is a
   store, which takes the internal cycle of [d]+Y after the pointer. */

val EA : (bits(8), bool) -> bits(16)

function EA (mode, w) = match mode {
    0x01 => DP(Fetch()),
    0x02 => {
        let o = Fetch();
        Idle();
        DP(o + X)
    },
    0x03 => {
        let lo = Fetch();
        let hi = Fetch();
        hi @ lo
    },
    0x04 => {
        let lo = Fetch();
        let hi = Fetch();
        Idle();
        (hi @ lo) + ZeroExtend(X, 16)
    },
    0x05 => {
        let lo = Fetch();
        let hi = Fetch();
        Idle();
        (hi @ lo) + ZeroExtend(Y, 16)
    },
    0x06 => {
        Dummy();
        DP(X)
    },
    0x07 => {
        let o = Fetch();
        Idle();
        let lo = Rd(DP(o + X));
        let hi = Rd(DP(o + X + 0x01));
        hi @ lo
    },
    0x08 => {
        let o = Fetch();
        if w then () else Idle();
        let lo = Rd(DP(o));
        let hi = Rd(DP(o + 0x01));
        if w then Idle() else ();
        (hi @ lo) + ZeroExtend(Y, 16)
    },
    _ => {
        let o = Fetch();
        Idle();
        DP(o + Y)
    }
}

/** A register `r` (0 A 1 X 2 Y) and a value in memory or immediate (mode
   0) under `op`. */

val execute_READ : (bits(8), bits(8), bits(8)) -> unit

function execute_READ (mode, op, r) = {
    let v = if mode == 0x00 then Fetch() else Rd(EA(mode, false));
    SetR(r, Alu(op, GetR(r), v))
}

/** A store of register `r`: the address is read first. */

val execute_WRITE : (bits(8), bits(8)) -> unit

function execute_WRITE (mode, r) = {
    let a = EA(mode, true);
    let _ = Rd(a);
    Wr(a, GetR(r))
}

val execute_RMW : (bits(8), bits(8)) -> unit

function execute_RMW (mode, op) = {
    let a = EA(mode, true);
    let v = Rd(a);
    Wr(a, Shift(op, v))
}

val execute_RMW_REG : (bits(8), bits(8)) -> unit

function execute_RMW_REG (r, op) = {
    Dummy();
    SetR(r, Shift(op, GetR(r)))
}

/** d,#i: the immediate, then the direct page offset. */

val execute_DPIMM : bits(8) -> unit

function execute_DPIMM (op) = {
    let i = Fetch();
    let a = DP(Fetch());
    let v = Rd(a);
    if op == 0x06 then Wr(a, i) else {
        let r = Alu(op, v, i);
        if op == 0x03 then Idle() else Wr(a, r)
    }
}

/** dd,ds: the source offset first. */

val execute_DPDP : bits(8) -> unit

function execute_DPDP (op) = {
    let s = Rd(DP(Fetch()));
    let a = DP(Fetch());
    if op == 0x06 then Wr(a, s) else {
        let d = Rd(a);
        let r = Alu(op, d, s);
        if op == 0x03 then Idle() else Wr(a, r)
    }
}

/** (X),(Y). */

val execute_XY : bits(8) -> unit

function execute_XY (op) = {
    Dummy();
    let s = Rd(DP(Y));
    let d = Rd(DP(X));
    let r = Alu(op, d, s);
    if op == 0x03 then Idle() else Wr(DP(X), r)
}

val execute_SET1 : (int, bits(1)) -> unit

function execute_SET1 (b, v) = {
    let a = DP(Fetch());
    let d = Rd(a);
    let m : bits(8) = sail_shiftleft(0x01, b);
    Wr(a, if v == 0b1 then d | m else d & not_vec(m))
}

val Branch : (bool, bits(8)) -> unit

function Branch (c, off) = {
    let t : bits(16) = FetchAddr + SignExtend(off, 16);
    if c then {
        Idle();
        Idle();
        BranchTo(t, BranchType_JMP)
    } else ()
}

val execute_BBS : (int, bits(1)) -> unit

function execute_BBS (b, v) = {
    let d = Rd(DP(Fetch()));
    Idle();
    let off = Fetch();
    let m : bits(8) = sail_shiftleft(0x01, b);
    Branch(((d & m) != 0x00) == (v == 0b1), off)
}

/** cc: 0 BPL 1 BMI 2 BVC 3 BVS 4 BCC 5 BCS 6 BNE 7 BEQ 8 BRA. */

val CondValue : bits(8) -> bool

function CondValue (cc) = match cc {
    0x00 => FN == 0b0,
    0x01 => FN == 0b1,
    0x02 => FV == 0b0,
    0x03 => FV == 0b1,
    0x04 => FC == 0b0,
    0x05 => FC == 0b1,
    0x06 => FZ == 0b0,
    0x07 => FZ == 0b1,
    _ => true
}

val execute_BRANCH : bits(8) -> unit

function execute_BRANCH (cc) = {
    let off = Fetch();
    Branch(CondValue(cc), off)
}

val execute_CBNE : bool -> unit

function execute_CBNE (ix) = {
    let o = Fetch();
    if ix then Idle() else ();
    let d = Rd(DP(if ix then o + X else o));
    Idle();
    let off = Fetch();
    Branch(A != d, off)
}

val execute_DBNZ_DP : unit -> unit

function execute_DBNZ_DP () = {
    let a = DP(Fetch());
    let d = Rd(a) - 0x01;
    Wr(a, d);
    let off = Fetch();
    Branch(d != 0x00, off)
}

val execute_DBNZ_Y : unit -> unit

function execute_DBNZ_Y () = {
    Dummy();
    Idle();
    let off = Fetch();
    let y = Y - 0x01;
    Y = y;
    Branch(y != 0x00, off)
}

/** TCALL n: the vector at 0xFFDE less twice n. */

val execute_TCALL : bits(8) -> unit

function execute_TCALL (n) = {
    Dummy();
    Idle();
    let r = FetchAddr;
    Push(r[15 .. 8]);
    Push(r[7 .. 0]);
    Idle();
    let v : bits(16) = 0xFFDE - ZeroExtend(n, 16) - ZeroExtend(n, 16);
    let lo = Rd(v);
    let hi = Rd(v + 0x0001);
    BranchTo(hi @ lo, BranchType_CALL)
}

val execute_PCALL : unit -> unit

function execute_PCALL () = {
    let o = Fetch();
    Idle();
    let r = FetchAddr;
    Push(r[15 .. 8]);
    Push(r[7 .. 0]);
    Idle();
    BranchTo(0xFF @ o, BranchType_CALL)
}

val execute_CALL : unit -> unit

function execute_CALL () = {
    let lo = Fetch();
    let hi = Fetch();
    Idle();
    let r = FetchAddr;
    Push(r[15 .. 8]);
    Push(r[7 .. 0]);
    Idle();
    Idle();
    BranchTo(hi @ lo, BranchType_CALL)
}

val execute_JMP : unit -> unit

function execute_JMP () = {
    let lo = Fetch();
    let hi = Fetch();
    BranchTo(hi @ lo, BranchType_JMP)
}

val execute_JMP_INDX : unit -> unit

function execute_JMP_INDX () = {
    let lo = Fetch();
    let hi = Fetch();
    Idle();
    let p : bits(16) = (hi @ lo) + ZeroExtend(X, 16);
    let tl = Rd(p);
    let th = Rd(p + 0x0001);
    BranchTo(th @ tl, BranchType_JMP)
}

/** BRK: pushes the address after it and PSW, clears I, sets B and jumps
   through 0xFFDE. */

val execute_BRK : unit -> unit

function execute_BRK () = {
    Dummy();
    let r = FetchAddr;
    Push(r[15 .. 8]);
    Push(r[7 .. 0]);
    Push(PSW());
    Idle();
    let lo = Rd(0xFFDE);
    let hi = Rd(0xFFDF);
    FI = 0b0;
    FB = 0b1;
    BranchTo(hi @ lo, BranchType_CALL)
}

val execute_RET : bool -> unit

function execute_RET (reti) = {
    Dummy();
    Idle();
    if reti then SetPSW(Pull()) else ();
    let lo = Pull();
    let hi = Pull();
    BranchTo(hi @ lo, BranchType_RET)
}

/** The pushes and pulls: 0 A 1 X 2 Y 3 PSW. */

val execute_PUSH : bits(8) -> unit

function execute_PUSH (r) = {
    Dummy();
    Push(if r == 0x03 then PSW() else GetR(r));
    Idle()
}

val execute_POP : bits(8) -> unit

function execute_POP (r) = {
    Dummy();
    Idle();
    let v = Pull();
    if r == 0x03 then SetPSW(v) else SetR(r, v)
}

/** The flag instructions: 0 CLRP 1 SETP 2 CLRC 3 SETC 4 EI 5 DI 6 CLRV
   (V and H) 7 NOTC. EI, DI and NOTC take an internal cycle. */

val execute_FLAG : bits(8) -> unit

function execute_FLAG (op) = {
    Dummy();
    match op {
        0x00 => FP = 0b0,
        0x01 => FP = 0b1,
        0x02 => FC = 0b0,
        0x03 => FC = 0b1,
        0x04 => { Idle(); FI = 0b1 },
        0x05 => { Idle(); FI = 0b0 },
        0x06 => { FV = 0b0; FH = 0b0 },
        _ => { Idle(); FC = not_vec(FC) }
    }
}

/** The transfers: 0 MOV X,A 1 MOV A,X 2 MOV Y,A 3 MOV A,Y 4 MOV X,SP
   5 MOV SP,X (no flags). */

val execute_MOVR : bits(8) -> unit

function execute_MOVR (op) = {
    Dummy();
    match op {
        0x00 => { X = A; SetNZ(A) },
        0x01 => { A = X; SetNZ(X) },
        0x02 => { Y = A; SetNZ(A) },
        0x03 => { A = Y; SetNZ(Y) },
        0x04 => { X = SP; SetNZ(SP) },
        _ => SP = X
    }
}

val execute_NOP : unit -> unit

function execute_NOP () = Dummy()

val execute_XCN : unit -> unit

function execute_XCN () = {
    Dummy();
    Idle();
    Idle();
    Idle();
    let r : bits(8) = A[3 .. 0] @ A[7 .. 4];
    A = r;
    SetNZ(r)
}

/** MUL: YA = Y times A; N and Z from Y. */

val execute_MUL : unit -> unit

function execute_MUL () = {
    Dummy();
    Idle();
    Idle();
    Idle();
    Idle();
    Idle();
    Idle();
    Idle();
    let p : bits(16) = get_slice_int(16, unsigned(Y) * unsigned(A), 0);
    A = p[7 .. 0];
    Y = p[15 .. 8];
    SetNZ(p[15 .. 8])
}

/** DIV: A = YA / X, Y = the remainder, when the quotient fits in 9 bits
   (Y less than twice X). Otherwise the hardware's iterative divider gives
   A = 255 - (YA - X * 512) / (256 - X) and Y = X + (YA - X * 512) mod
   (256 - X). V is Y not below X, H is the low nibble of Y not below that
   of X; N and Z come from A. */

val execute_DIV : unit -> unit

function execute_DIV () = {
    Dummy();
    Idle();
    Idle();
    Idle();
    Idle();
    Idle();
    Idle();
    Idle();
    Idle();
    Idle();
    Idle();
    let ya : int = unsigned(Y @ A);
    let x : int = unsigned(X);
    let y : int = unsigned(Y);
    FH = Bit(unsigned(Y[3 .. 0]) >= unsigned(X[3 .. 0]));
    FV = Bit(y >= x);
    if y < x + x then {
        A = get_slice_int(8, tdiv_int(ya, x), 0);
        Y = get_slice_int(8, ya - x * tdiv_int(ya, x), 0)
    } else {
        let n : int = ya - x * 512;
        let m : int = 256 - x;
        A = get_slice_int(8, 255 - tdiv_int(n, m), 0);
        Y = get_slice_int(8, x + (n - m * tdiv_int(n, m)), 0)
    };
    SetNZ(A)
}

val execute_DAA : unit -> unit

function execute_DAA () = {
    Dummy();
    Idle();
    if FC == 0b1 | unsigned(A) > 153 then {
        A = A + 0x60;
        FC = 0b1
    } else ();
    if FH == 0b1 | unsigned(A[3 .. 0]) > 9 then A = A + 0x06 else ();
    SetNZ(A)
}

val execute_DAS : unit -> unit

function execute_DAS () = {
    Dummy();
    Idle();
    if FC == 0b0 | unsigned(A) > 153 then {
        A = A - 0x60;
        FC = 0b0
    } else ();
    if FH == 0b0 | unsigned(A[3 .. 0]) > 9 then A = A - 0x06 else ();
    SetNZ(A)
}

/** MOV (X)+,A and MOV A,(X)+. */

val execute_XINC_ST : unit -> unit

function execute_XINC_ST () = {
    Dummy();
    Idle();
    Wr(DP(X), A);
    X = X + 0x01
}

val execute_XINC_LD : unit -> unit

function execute_XINC_LD () = {
    Dummy();
    let v = Rd(DP(X));
    X = X + 0x01;
    Idle();
    A = v;
    SetNZ(v)
}

/** The bit operations on m.b (13-bit address, bit number in the top 3
   bits): 0 OR1 1 OR1 not 2 AND1 3 AND1 not 4 EOR1 5 MOV1 C,m.b 6 MOV1
   m.b,C 7 NOT1. */

val execute_BITOP : bits(8) -> unit

function execute_BITOP (op) = {
    let lo = Fetch();
    let hi = Fetch();
    let w : bits(16) = hi @ lo;
    let a : bits(16) = 0b000 @ w[12 .. 0];
    let m : bits(8) = sail_shiftleft(0x01, unsigned(w[15 .. 13]));
    let d = Rd(a);
    let bit : bits(1) = Bit((d & m) != 0x00);
    match op {
        0x00 => { Idle(); FC = FC | bit },
        0x01 => { Idle(); FC = FC | not_vec(bit) },
        0x02 => FC = FC & bit,
        0x03 => FC = FC & not_vec(bit),
        0x04 => { Idle(); FC = xor_vec(FC, bit) },
        0x05 => FC = bit,
        0x06 => {
            Idle();
            Wr(a, if FC == 0b1 then d | m else d & not_vec(m))
        },
        _ => Wr(a, xor_vec(d, m))
    }
}

/** TSET1 and TCLR1: N and Z from A less the byte, then the byte with A's
   bits set or cleared. */

val execute_TSET : bool -> unit

function execute_TSET (set) = {
    let lo = Fetch();
    let hi = Fetch();
    let a : bits(16) = hi @ lo;
    let d = Rd(a);
    SetNZ(A - d);
    let _ = Rd(a);
    Wr(a, if set then d | A else d & not_vec(A))
}

/** The word operations on a direct page word (its high byte at the next
   offset in the page): 0 DECW 1 INCW 2 CMPW 3 ADDW 4 SUBW 5 MOVW YA,d
   6 MOVW d,YA. */

val execute_WORD : bits(8) -> unit

function execute_WORD (op) = {
    let o = Fetch();
    let a0 = DP(o);
    let a1 = DP(o + 0x01);
    match op {
        0x00 => {
            let lo = Rd(a0);
            let v0 : bits(16) = ZeroExtend(lo, 16) - 0x0001;
            Wr(a0, v0[7 .. 0]);
            let hi = Rd(a1);
            let v : bits(16) = v0 + (hi @ 0x00);
            Wr(a1, v[15 .. 8]);
            FN = [v[15]];
            FZ = Bit(v == 0x0000)
        },
        0x01 => {
            let lo = Rd(a0);
            let v0 : bits(16) = ZeroExtend(lo, 16) + 0x0001;
            Wr(a0, v0[7 .. 0]);
            let hi = Rd(a1);
            let v : bits(16) = v0 + (hi @ 0x00);
            Wr(a1, v[15 .. 8]);
            FN = [v[15]];
            FZ = Bit(v == 0x0000)
        },
        0x02 => {
            let lo = Rd(a0);
            let hi = Rd(a1);
            let d : bits(17) = ZeroExtend(Y @ A, 17) - ZeroExtend(hi @ lo, 17);
            FC = not_vec([d[16]]);
            FN = [d[15]];
            FZ = Bit(d[15 .. 0] == 0x0000)
        },
        0x03 => {
            let lo = Rd(a0);
            Idle();
            let hi = Rd(a1);
            FC = 0b0;
            let rl = Adc(A, lo);
            let rh = Adc(Y, hi);
            A = rl;
            Y = rh;
            FZ = Bit((rh @ rl) == 0x0000)
        },
        0x04 => {
            let lo = Rd(a0);
            Idle();
            let hi = Rd(a1);
            FC = 0b1;
            let rl = Adc(A, not_vec(lo));
            let rh = Adc(Y, not_vec(hi));
            A = rl;
            Y = rh;
            FZ = Bit((rh @ rl) == 0x0000)
        },
        0x05 => {
            let lo = Rd(a0);
            Idle();
            let hi = Rd(a1);
            A = lo;
            Y = hi;
            FN = [hi[7]];
            FZ = Bit((hi @ lo) == 0x0000)
        },
        _ => {
            let _ = Rd(a0);
            Wr(a0, A);
            Wr(a1, Y)
        }
    }
}

/** SLEEP and STOP: the first round of the halt loop, then the per-CPU
   layer, which repeats the round while the CPU is halted. */

val execute_HALT : bool -> unit

function execute_HALT (stop) = {
    Dummy();
    Idle();
    if stop then Stop() else Sleep()
}

val __DecodeSpc700 : bits(8) -> unit

scattered function __DecodeSpc700

function clause __DecodeSpc700 (0x00) = execute_NOP()

function clause __DecodeSpc700 (0x01) = execute_TCALL(0x00)

function clause __DecodeSpc700 (0x02) = execute_SET1(0, 0b1)

function clause __DecodeSpc700 (0x03) = execute_BBS(0, 0b1)

function clause __DecodeSpc700 (0x04) = execute_READ(0x01, 0x00, 0x00)

function clause __DecodeSpc700 (0x05) = execute_READ(0x03, 0x00, 0x00)

function clause __DecodeSpc700 (0x06) = execute_READ(0x06, 0x00, 0x00)

function clause __DecodeSpc700 (0x07) = execute_READ(0x07, 0x00, 0x00)

function clause __DecodeSpc700 (0x08) = execute_READ(0x00, 0x00, 0x00)

function clause __DecodeSpc700 (0x09) = execute_DPDP(0x00)

function clause __DecodeSpc700 (0x0A) = execute_BITOP(0x00)

function clause __DecodeSpc700 (0x0B) = execute_RMW(0x01, 0x00)

function clause __DecodeSpc700 (0x0C) = execute_RMW(0x03, 0x00)

function clause __DecodeSpc700 (0x0D) = execute_PUSH(0x03)

function clause __DecodeSpc700 (0x0E) = execute_TSET(true)

function clause __DecodeSpc700 (0x0F) = execute_BRK()

function clause __DecodeSpc700 (0x10) = execute_BRANCH(0x00)

function clause __DecodeSpc700 (0x11) = execute_TCALL(0x01)

function clause __DecodeSpc700 (0x12) = execute_SET1(0, 0b0)

function clause __DecodeSpc700 (0x13) = execute_BBS(0, 0b0)

function clause __DecodeSpc700 (0x14) = execute_READ(0x02, 0x00, 0x00)

function clause __DecodeSpc700 (0x15) = execute_READ(0x04, 0x00, 0x00)

function clause __DecodeSpc700 (0x16) = execute_READ(0x05, 0x00, 0x00)

function clause __DecodeSpc700 (0x17) = execute_READ(0x08, 0x00, 0x00)

function clause __DecodeSpc700 (0x18) = execute_DPIMM(0x00)

function clause __DecodeSpc700 (0x19) = execute_XY(0x00)

function clause __DecodeSpc700 (0x1A) = execute_WORD(0x00)

function clause __DecodeSpc700 (0x1B) = execute_RMW(0x02, 0x00)

function clause __DecodeSpc700 (0x1C) = execute_RMW_REG(0x00, 0x00)

function clause __DecodeSpc700 (0x1D) = execute_RMW_REG(0x01, 0x04)

function clause __DecodeSpc700 (0x1E) = execute_READ(0x03, 0x03, 0x01)

function clause __DecodeSpc700 (0x1F) = execute_JMP_INDX()

function clause __DecodeSpc700 (0x20) = execute_FLAG(0x00)

function clause __DecodeSpc700 (0x21) = execute_TCALL(0x02)

function clause __DecodeSpc700 (0x22) = execute_SET1(1, 0b1)

function clause __DecodeSpc700 (0x23) = execute_BBS(1, 0b1)

function clause __DecodeSpc700 (0x24) = execute_READ(0x01, 0x01, 0x00)

function clause __DecodeSpc700 (0x25) = execute_READ(0x03, 0x01, 0x00)

function clause __DecodeSpc700 (0x26) = execute_READ(0x06, 0x01, 0x00)

function clause __DecodeSpc700 (0x27) = execute_READ(0x07, 0x01, 0x00)

function clause __DecodeSpc700 (0x28) = execute_READ(0x00, 0x01, 0x00)

function clause __DecodeSpc700 (0x29) = execute_DPDP(0x01)

function clause __DecodeSpc700 (0x2A) = execute_BITOP(0x01)

function clause __DecodeSpc700 (0x2B) = execute_RMW(0x01, 0x01)

function clause __DecodeSpc700 (0x2C) = execute_RMW(0x03, 0x01)

function clause __DecodeSpc700 (0x2D) = execute_PUSH(0x00)

function clause __DecodeSpc700 (0x2E) = execute_CBNE(false)

function clause __DecodeSpc700 (0x2F) = execute_BRANCH(0x08)

function clause __DecodeSpc700 (0x30) = execute_BRANCH(0x01)

function clause __DecodeSpc700 (0x31) = execute_TCALL(0x03)

function clause __DecodeSpc700 (0x32) = execute_SET1(1, 0b0)

function clause __DecodeSpc700 (0x33) = execute_BBS(1, 0b0)

function clause __DecodeSpc700 (0x34) = execute_READ(0x02, 0x01, 0x00)

function clause __DecodeSpc700 (0x35) = execute_READ(0x04, 0x01, 0x00)

function clause __DecodeSpc700 (0x36) = execute_READ(0x05, 0x01, 0x00)

function clause __DecodeSpc700 (0x37) = execute_READ(0x08, 0x01, 0x00)

function clause __DecodeSpc700 (0x38) = execute_DPIMM(0x01)

function clause __DecodeSpc700 (0x39) = execute_XY(0x01)

function clause __DecodeSpc700 (0x3A) = execute_WORD(0x01)

function clause __DecodeSpc700 (0x3B) = execute_RMW(0x02, 0x01)

function clause __DecodeSpc700 (0x3C) = execute_RMW_REG(0x00, 0x01)

function clause __DecodeSpc700 (0x3D) = execute_RMW_REG(0x01, 0x05)

function clause __DecodeSpc700 (0x3E) = execute_READ(0x01, 0x03, 0x01)

function clause __DecodeSpc700 (0x3F) = execute_CALL()

function clause __DecodeSpc700 (0x40) = execute_FLAG(0x01)

function clause __DecodeSpc700 (0x41) = execute_TCALL(0x04)

function clause __DecodeSpc700 (0x42) = execute_SET1(2, 0b1)

function clause __DecodeSpc700 (0x43) = execute_BBS(2, 0b1)

function clause __DecodeSpc700 (0x44) = execute_READ(0x01, 0x02, 0x00)

function clause __DecodeSpc700 (0x45) = execute_READ(0x03, 0x02, 0x00)

function clause __DecodeSpc700 (0x46) = execute_READ(0x06, 0x02, 0x00)

function clause __DecodeSpc700 (0x47) = execute_READ(0x07, 0x02, 0x00)

function clause __DecodeSpc700 (0x48) = execute_READ(0x00, 0x02, 0x00)

function clause __DecodeSpc700 (0x49) = execute_DPDP(0x02)

function clause __DecodeSpc700 (0x4A) = execute_BITOP(0x02)

function clause __DecodeSpc700 (0x4B) = execute_RMW(0x01, 0x02)

function clause __DecodeSpc700 (0x4C) = execute_RMW(0x03, 0x02)

function clause __DecodeSpc700 (0x4D) = execute_PUSH(0x01)

function clause __DecodeSpc700 (0x4E) = execute_TSET(false)

function clause __DecodeSpc700 (0x4F) = execute_PCALL()

function clause __DecodeSpc700 (0x50) = execute_BRANCH(0x02)

function clause __DecodeSpc700 (0x51) = execute_TCALL(0x05)

function clause __DecodeSpc700 (0x52) = execute_SET1(2, 0b0)

function clause __DecodeSpc700 (0x53) = execute_BBS(2, 0b0)

function clause __DecodeSpc700 (0x54) = execute_READ(0x02, 0x02, 0x00)

function clause __DecodeSpc700 (0x55) = execute_READ(0x04, 0x02, 0x00)

function clause __DecodeSpc700 (0x56) = execute_READ(0x05, 0x02, 0x00)

function clause __DecodeSpc700 (0x57) = execute_READ(0x08, 0x02, 0x00)

function clause __DecodeSpc700 (0x58) = execute_DPIMM(0x02)

function clause __DecodeSpc700 (0x59) = execute_XY(0x02)

function clause __DecodeSpc700 (0x5A) = execute_WORD(0x02)

function clause __DecodeSpc700 (0x5B) = execute_RMW(0x02, 0x02)

function clause __DecodeSpc700 (0x5C) = execute_RMW_REG(0x00, 0x02)

function clause __DecodeSpc700 (0x5D) = execute_MOVR(0x00)

function clause __DecodeSpc700 (0x5E) = execute_READ(0x03, 0x03, 0x02)

function clause __DecodeSpc700 (0x5F) = execute_JMP()

function clause __DecodeSpc700 (0x60) = execute_FLAG(0x02)

function clause __DecodeSpc700 (0x61) = execute_TCALL(0x06)

function clause __DecodeSpc700 (0x62) = execute_SET1(3, 0b1)

function clause __DecodeSpc700 (0x63) = execute_BBS(3, 0b1)

function clause __DecodeSpc700 (0x64) = execute_READ(0x01, 0x03, 0x00)

function clause __DecodeSpc700 (0x65) = execute_READ(0x03, 0x03, 0x00)

function clause __DecodeSpc700 (0x66) = execute_READ(0x06, 0x03, 0x00)

function clause __DecodeSpc700 (0x67) = execute_READ(0x07, 0x03, 0x00)

function clause __DecodeSpc700 (0x68) = execute_READ(0x00, 0x03, 0x00)

function clause __DecodeSpc700 (0x69) = execute_DPDP(0x03)

function clause __DecodeSpc700 (0x6A) = execute_BITOP(0x03)

function clause __DecodeSpc700 (0x6B) = execute_RMW(0x01, 0x03)

function clause __DecodeSpc700 (0x6C) = execute_RMW(0x03, 0x03)

function clause __DecodeSpc700 (0x6D) = execute_PUSH(0x02)

function clause __DecodeSpc700 (0x6E) = execute_DBNZ_DP()

function clause __DecodeSpc700 (0x6F) = execute_RET(false)

function clause __DecodeSpc700 (0x70) = execute_BRANCH(0x03)

function clause __DecodeSpc700 (0x71) = execute_TCALL(0x07)

function clause __DecodeSpc700 (0x72) = execute_SET1(3, 0b0)

function clause __DecodeSpc700 (0x73) = execute_BBS(3, 0b0)

function clause __DecodeSpc700 (0x74) = execute_READ(0x02, 0x03, 0x00)

function clause __DecodeSpc700 (0x75) = execute_READ(0x04, 0x03, 0x00)

function clause __DecodeSpc700 (0x76) = execute_READ(0x05, 0x03, 0x00)

function clause __DecodeSpc700 (0x77) = execute_READ(0x08, 0x03, 0x00)

function clause __DecodeSpc700 (0x78) = execute_DPIMM(0x03)

function clause __DecodeSpc700 (0x79) = execute_XY(0x03)

function clause __DecodeSpc700 (0x7A) = execute_WORD(0x03)

function clause __DecodeSpc700 (0x7B) = execute_RMW(0x02, 0x03)

function clause __DecodeSpc700 (0x7C) = execute_RMW_REG(0x00, 0x03)

function clause __DecodeSpc700 (0x7D) = execute_MOVR(0x01)

function clause __DecodeSpc700 (0x7E) = execute_READ(0x01, 0x03, 0x02)

function clause __DecodeSpc700 (0x7F) = execute_RET(true)

function clause __DecodeSpc700 (0x80) = execute_FLAG(0x03)

function clause __DecodeSpc700 (0x81) = execute_TCALL(0x08)

function clause __DecodeSpc700 (0x82) = execute_SET1(4, 0b1)

function clause __DecodeSpc700 (0x83) = execute_BBS(4, 0b1)

function clause __DecodeSpc700 (0x84) = execute_READ(0x01, 0x04, 0x00)

function clause __DecodeSpc700 (0x85) = execute_READ(0x03, 0x04, 0x00)

function clause __DecodeSpc700 (0x86) = execute_READ(0x06, 0x04, 0x00)

function clause __DecodeSpc700 (0x87) = execute_READ(0x07, 0x04, 0x00)

function clause __DecodeSpc700 (0x88) = execute_READ(0x00, 0x04, 0x00)

function clause __DecodeSpc700 (0x89) = execute_DPDP(0x04)

function clause __DecodeSpc700 (0x8A) = execute_BITOP(0x04)

function clause __DecodeSpc700 (0x8B) = execute_RMW(0x01, 0x04)

function clause __DecodeSpc700 (0x8C) = execute_RMW(0x03, 0x04)

function clause __DecodeSpc700 (0x8D) = execute_READ(0x00, 0x06, 0x02)

function clause __DecodeSpc700 (0x8E) = execute_POP(0x03)

function clause __DecodeSpc700 (0x8F) = execute_DPIMM(0x06)

function clause __DecodeSpc700 (0x90) = execute_BRANCH(0x04)

function clause __DecodeSpc700 (0x91) = execute_TCALL(0x09)

function clause __DecodeSpc700 (0x92) = execute_SET1(4, 0b0)

function clause __DecodeSpc700 (0x93) = execute_BBS(4, 0b0)

function clause __DecodeSpc700 (0x94) = execute_READ(0x02, 0x04, 0x00)

function clause __DecodeSpc700 (0x95) = execute_READ(0x04, 0x04, 0x00)

function clause __DecodeSpc700 (0x96) = execute_READ(0x05, 0x04, 0x00)

function clause __DecodeSpc700 (0x97) = execute_READ(0x08, 0x04, 0x00)

function clause __DecodeSpc700 (0x98) = execute_DPIMM(0x04)

function clause __DecodeSpc700 (0x99) = execute_XY(0x04)

function clause __DecodeSpc700 (0x9A) = execute_WORD(0x04)

function clause __DecodeSpc700 (0x9B) = execute_RMW(0x02, 0x04)

function clause __DecodeSpc700 (0x9C) = execute_RMW_REG(0x00, 0x04)

function clause __DecodeSpc700 (0x9D) = execute_MOVR(0x04)

function clause __DecodeSpc700 (0x9E) = execute_DIV()

function clause __DecodeSpc700 (0x9F) = execute_XCN()

function clause __DecodeSpc700 (0xA0) = execute_FLAG(0x04)

function clause __DecodeSpc700 (0xA1) = execute_TCALL(0x0A)

function clause __DecodeSpc700 (0xA2) = execute_SET1(5, 0b1)

function clause __DecodeSpc700 (0xA3) = execute_BBS(5, 0b1)

function clause __DecodeSpc700 (0xA4) = execute_READ(0x01, 0x05, 0x00)

function clause __DecodeSpc700 (0xA5) = execute_READ(0x03, 0x05, 0x00)

function clause __DecodeSpc700 (0xA6) = execute_READ(0x06, 0x05, 0x00)

function clause __DecodeSpc700 (0xA7) = execute_READ(0x07, 0x05, 0x00)

function clause __DecodeSpc700 (0xA8) = execute_READ(0x00, 0x05, 0x00)

function clause __DecodeSpc700 (0xA9) = execute_DPDP(0x05)

function clause __DecodeSpc700 (0xAA) = execute_BITOP(0x05)

function clause __DecodeSpc700 (0xAB) = execute_RMW(0x01, 0x05)

function clause __DecodeSpc700 (0xAC) = execute_RMW(0x03, 0x05)

function clause __DecodeSpc700 (0xAD) = execute_READ(0x00, 0x03, 0x02)

function clause __DecodeSpc700 (0xAE) = execute_POP(0x00)

function clause __DecodeSpc700 (0xAF) = execute_XINC_ST()

function clause __DecodeSpc700 (0xB0) = execute_BRANCH(0x05)

function clause __DecodeSpc700 (0xB1) = execute_TCALL(0x0B)

function clause __DecodeSpc700 (0xB2) = execute_SET1(5, 0b0)

function clause __DecodeSpc700 (0xB3) = execute_BBS(5, 0b0)

function clause __DecodeSpc700 (0xB4) = execute_READ(0x02, 0x05, 0x00)

function clause __DecodeSpc700 (0xB5) = execute_READ(0x04, 0x05, 0x00)

function clause __DecodeSpc700 (0xB6) = execute_READ(0x05, 0x05, 0x00)

function clause __DecodeSpc700 (0xB7) = execute_READ(0x08, 0x05, 0x00)

function clause __DecodeSpc700 (0xB8) = execute_DPIMM(0x05)

function clause __DecodeSpc700 (0xB9) = execute_XY(0x05)

function clause __DecodeSpc700 (0xBA) = execute_WORD(0x05)

function clause __DecodeSpc700 (0xBB) = execute_RMW(0x02, 0x05)

function clause __DecodeSpc700 (0xBC) = execute_RMW_REG(0x00, 0x05)

function clause __DecodeSpc700 (0xBD) = execute_MOVR(0x05)

function clause __DecodeSpc700 (0xBE) = execute_DAS()

function clause __DecodeSpc700 (0xBF) = execute_XINC_LD()

function clause __DecodeSpc700 (0xC0) = execute_FLAG(0x05)

function clause __DecodeSpc700 (0xC1) = execute_TCALL(0x0C)

function clause __DecodeSpc700 (0xC2) = execute_SET1(6, 0b1)

function clause __DecodeSpc700 (0xC3) = execute_BBS(6, 0b1)

function clause __DecodeSpc700 (0xC4) = execute_WRITE(0x01, 0x00)

function clause __DecodeSpc700 (0xC5) = execute_WRITE(0x03, 0x00)

function clause __DecodeSpc700 (0xC6) = execute_WRITE(0x06, 0x00)

function clause __DecodeSpc700 (0xC7) = execute_WRITE(0x07, 0x00)

function clause __DecodeSpc700 (0xC8) = execute_READ(0x00, 0x03, 0x01)

function clause __DecodeSpc700 (0xC9) = execute_WRITE(0x03, 0x01)

function clause __DecodeSpc700 (0xCA) = execute_BITOP(0x06)

function clause __DecodeSpc700 (0xCB) = execute_WRITE(0x01, 0x02)

function clause __DecodeSpc700 (0xCC) = execute_WRITE(0x03, 0x02)

function clause __DecodeSpc700 (0xCD) = execute_READ(0x00, 0x06, 0x01)

function clause __DecodeSpc700 (0xCE) = execute_POP(0x01)

function clause __DecodeSpc700 (0xCF) = execute_MUL()

function clause __DecodeSpc700 (0xD0) = execute_BRANCH(0x06)

function clause __DecodeSpc700 (0xD1) = execute_TCALL(0x0D)

function clause __DecodeSpc700 (0xD2) = execute_SET1(6, 0b0)

function clause __DecodeSpc700 (0xD3) = execute_BBS(6, 0b0)

function clause __DecodeSpc700 (0xD4) = execute_WRITE(0x02, 0x00)

function clause __DecodeSpc700 (0xD5) = execute_WRITE(0x04, 0x00)

function clause __DecodeSpc700 (0xD6) = execute_WRITE(0x05, 0x00)

function clause __DecodeSpc700 (0xD7) = execute_WRITE(0x08, 0x00)

function clause __DecodeSpc700 (0xD8) = execute_WRITE(0x01, 0x01)

function clause __DecodeSpc700 (0xD9) = execute_WRITE(0x09, 0x01)

function clause __DecodeSpc700 (0xDA) = execute_WORD(0x06)

function clause __DecodeSpc700 (0xDB) = execute_WRITE(0x02, 0x02)

function clause __DecodeSpc700 (0xDC) = execute_RMW_REG(0x02, 0x04)

function clause __DecodeSpc700 (0xDD) = execute_MOVR(0x03)

function clause __DecodeSpc700 (0xDE) = execute_CBNE(true)

function clause __DecodeSpc700 (0xDF) = execute_DAA()

function clause __DecodeSpc700 (0xE0) = execute_FLAG(0x06)

function clause __DecodeSpc700 (0xE1) = execute_TCALL(0x0E)

function clause __DecodeSpc700 (0xE2) = execute_SET1(7, 0b1)

function clause __DecodeSpc700 (0xE3) = execute_BBS(7, 0b1)

function clause __DecodeSpc700 (0xE4) = execute_READ(0x01, 0x06, 0x00)

function clause __DecodeSpc700 (0xE5) = execute_READ(0x03, 0x06, 0x00)

function clause __DecodeSpc700 (0xE6) = execute_READ(0x06, 0x06, 0x00)

function clause __DecodeSpc700 (0xE7) = execute_READ(0x07, 0x06, 0x00)

function clause __DecodeSpc700 (0xE8) = execute_READ(0x00, 0x06, 0x00)

function clause __DecodeSpc700 (0xE9) = execute_READ(0x03, 0x06, 0x01)

function clause __DecodeSpc700 (0xEA) = execute_BITOP(0x07)

function clause __DecodeSpc700 (0xEB) = execute_READ(0x01, 0x06, 0x02)

function clause __DecodeSpc700 (0xEC) = execute_READ(0x03, 0x06, 0x02)

function clause __DecodeSpc700 (0xED) = execute_FLAG(0x07)

function clause __DecodeSpc700 (0xEE) = execute_POP(0x02)

function clause __DecodeSpc700 (0xEF) = execute_HALT(false)

function clause __DecodeSpc700 (0xF0) = execute_BRANCH(0x07)

function clause __DecodeSpc700 (0xF1) = execute_TCALL(0x0F)

function clause __DecodeSpc700 (0xF2) = execute_SET1(7, 0b0)

function clause __DecodeSpc700 (0xF3) = execute_BBS(7, 0b0)

function clause __DecodeSpc700 (0xF4) = execute_READ(0x02, 0x06, 0x00)

function clause __DecodeSpc700 (0xF5) = execute_READ(0x04, 0x06, 0x00)

function clause __DecodeSpc700 (0xF6) = execute_READ(0x05, 0x06, 0x00)

function clause __DecodeSpc700 (0xF7) = execute_READ(0x08, 0x06, 0x00)

function clause __DecodeSpc700 (0xF8) = execute_READ(0x01, 0x06, 0x01)

function clause __DecodeSpc700 (0xF9) = execute_READ(0x09, 0x06, 0x01)

function clause __DecodeSpc700 (0xFA) = execute_DPDP(0x06)

function clause __DecodeSpc700 (0xFB) = execute_READ(0x02, 0x06, 0x02)

function clause __DecodeSpc700 (0xFC) = execute_RMW_REG(0x02, 0x05)

function clause __DecodeSpc700 (0xFD) = execute_MOVR(0x02)

function clause __DecodeSpc700 (0xFE) = execute_DBNZ_Y()

function clause __DecodeSpc700 (0xFF) = execute_HALT(true)

end __DecodeSpc700

/** One instruction, as the generator runs it: Begin, then the opcode's
   clause. */

val Step : unit -> unit

function Step () = {
    Begin();
    __DecodeSpc700(MemFetch(PC))
}
