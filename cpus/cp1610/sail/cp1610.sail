/*!
The General Instrument CP1610 (CP-1600 family) instruction set: every
10-bit instruction word (decle), the SDBD double-byte-data forms, the
three-word jumps, and the interrupt and reset entries. Part of relift, MIT
licensed; our own work from the General Instrument "CP-1600 Microprocessor
Users Manual" (S16DOC-CP1600-04, May 1975).

State: R0 to R6 (R4 and R5 auto-increment as pointers, R6 is the stack,
which grows up: a push writes at R6 then increments it, a pull decrements
R6 then reads), the flags S Z O C one bit each, I (the interrupt enable
flip-flop INTFF), and PC, which in an interrupt entry is the address the
interrupt returns to. R7, the program counter, is not a register of the
model: reading it gives FetchAddr, the address of the next instruction
word (known at lift time), and writing it is a BranchTo.

Double is the SDBD latch, fixed per template set: an instruction that
follows SDBD runs with Double set, and its indirect or immediate read is
two reads whose low bytes make the low and high byte of the operand.
SDBD itself ends its block through Prefix; the next instruction is a
block of its own lifted with Double set.

Every bus access is a cut call with its cycle: MemFetch for the
instruction's own words, MemRead and MemWrite for the rest, one bus cycle
of three CPU cycles each (BAR, then DTB or DWS) in the order the
instruction makes them. Cycles gives the total. NoInterrupt marks the
instructions after which the CPU takes no interrupt and grants no bus
request (SDBD, EIS, DIS, TCI, CLRC, SETC, the shifts and rotates, and
MVO in every mode). Halt, Tci and Sin drive the HALT, TCI and PCIT pins;
External reads the BEXT condition line it selects.
*/

default Order dec

$include <prelude.sail>

register R0 : bits(16)
register R1 : bits(16)
register R2 : bits(16)
register R3 : bits(16)
register R4 : bits(16)
register R5 : bits(16)
register R6 : bits(16)
register FS : bits(1)
register FZ : bits(1)
register FO : bits(1)
register FC : bits(1)
register FI : bits(1)
register PC : bits(16)

/** Lift-time value of the model: the address of the next instruction word. */
register FetchAddr : bits(16)

/** Lift-time value of the model: the bus cycle the next access takes. */
register Slot : bits(8)

/** Lift-time value of the model: the SDBD latch, fixed per template set. */
register Double : bits(1)

enum BranchType = {BranchType_JMP, BranchType_CALL, BranchType_RET}

val MemFetch : (bits(16), int) -> bits(16)

val MemRead : (bits(16), int) -> bits(16)

val MemWrite : (bits(16), bits(16), int) -> unit

val Cycles : int -> unit

val BranchTo : (bits(16), BranchType) -> unit

val Extent : bits(16) -> unit

val Prefix : unit -> unit

val NoInterrupt : unit -> unit

val Halt : unit -> unit

val Tci : unit -> unit

val Sin : unit -> unit

val External : bits(4) -> bool

val ZeroExtend : forall 'n 'm, 'm >= 'n. (bits('n), int('m)) -> bits('m)

function ZeroExtend (x, m) = sail_zero_extend(x, m)

val Bit : bool -> bits(1)

function Bit (b) = if b then 0b1 else 0b0

val Begin : unit -> unit

function Begin () = {
    let op = MemFetch(PC, 0);
    FetchAddr = PC + 0x0001;
    Slot = 0x01
}

val Now : unit -> int

function Now () = 3 * unsigned(Slot)

val Fetch : unit -> bits(16)

function Fetch () = {
    let v = MemFetch(FetchAddr, Now());
    FetchAddr = FetchAddr + 0x0001;
    Slot = Slot + 0x01;
    v
}

val Rd : bits(16) -> bits(16)

function Rd (a) = {
    let v = MemRead(a, Now());
    Slot = Slot + 0x01;
    v
}

val Wr : (bits(16), bits(16)) -> unit

function Wr (a, v) = {
    MemWrite(a, v, Now());
    Slot = Slot + 0x01
}

val GetR : bits(3) -> bits(16)

function GetR (r) = match r {
    0b000 => R0,
    0b001 => R1,
    0b010 => R2,
    0b011 => R3,
    0b100 => R4,
    0b101 => R5,
    0b110 => R6,
    _ => FetchAddr
}

/** Writes register r; a write to R7 is a control transfer of kind k. */

val SetRK : (bits(3), bits(16), BranchType) -> unit

function SetRK (r, v, k) = match r {
    0b000 => R0 = v,
    0b001 => R1 = v,
    0b010 => R2 = v,
    0b011 => R3 = v,
    0b100 => R4 = v,
    0b101 => R5 = v,
    0b110 => R6 = v,
    _ => BranchTo(v, k)
}

val SetR : (bits(3), bits(16)) -> unit

function SetR (r, v) = SetRK(r, v, BranchType_JMP)

val SetSZ : bits(16) -> unit

function SetSZ (v) = {
    FS = [v[15]];
    FZ = Bit(v == 0x0000)
}

/** a + b + cin with S Z C and O (signed overflow). */

val Add : (bits(16), bits(16), bits(1)) -> bits(16)

function Add (a, b, cin) = {
    let s : bits(17) = ZeroExtend(a, 17) + ZeroExtend(b, 17) + ZeroExtend(cin, 17);
    let r = s[15 .. 0];
    FC = [s[16]];
    FO = [(not_vec(xor_vec(a, b)) & xor_vec(a, r))[15]];
    SetSZ(r);
    r
}

/** d - s as d + not s + 1: C is set when there is no borrow. */

val Sub : (bits(16), bits(16)) -> bits(16)

function Sub (d, s) = Add(d, not_vec(s), 0b1)

/** The operations of the external reference instructions and their
   register forms: 2 MVI (MOVR) 3 ADD 4 SUB 5 CMP 6 AND 7 XOR. */

val Apply : (bits(3), bits(3), bits(16)) -> unit

function Apply (op, d, v) = match op {
    0b010 => SetR(d, v),
    0b011 => SetR(d, Add(GetR(d), v, 0b0)),
    0b100 => SetR(d, Sub(GetR(d), v)),
    0b101 => { let _ = Sub(GetR(d), v); () },
    0b110 => {
        let r = GetR(d) & v;
        SetSZ(r);
        SetR(d, r)
    },
    _ => {
        let r = xor_vec(GetR(d), v);
        SetSZ(r);
        SetR(d, r)
    }
}

val execute_HLT : unit -> unit

function execute_HLT () = {
    Halt();
    Cycles(4)
}

val execute_SDBD : unit -> unit

function execute_SDBD () = {
    NoInterrupt();
    Prefix();
    Cycles(4)
}

val execute_FLAG : bits(3) -> unit

/** 2 EIS 3 DIS 5 TCI 6 CLRC 7 SETC: four cycles, not interruptible. */

function execute_FLAG (op) = {
    NoInterrupt();
    match op {
        0b010 => FI = 0b1,
        0b011 => FI = 0b0,
        0b101 => Tci(),
        0b110 => FC = 0b0,
        _ => FC = 0b1
    };
    Cycles(4)
}

/** Register one-operand: 1 INCR 2 DECR 3 COMR 4 NEGR 5 ADCR 7 RSWD. */

val execute_UNARY : (bits(3), bits(3)) -> unit

function execute_UNARY (op, r) = {
    let v = GetR(r);
    match op {
        0b001 => {
            let x = v + 0x0001;
            SetSZ(x);
            SetR(r, x)
        },
        0b010 => {
            let x = v - 0x0001;
            SetSZ(x);
            SetR(r, x)
        },
        0b011 => {
            let x = not_vec(v);
            SetSZ(x);
            SetR(r, x)
        },
        0b100 => SetR(r, Add(0x0000, not_vec(v), 0b1)),
        0b101 => SetR(r, Add(v, 0x0000, FC)),
        _ => {
            FS = [v[7]];
            FZ = [v[6]];
            FO = [v[5]];
            FC = [v[4]]
        }
    };
    Cycles(6)
}

val execute_GSWD : bits(2) -> unit

function execute_GSWD (r) = {
    let s : bits(8) = FS @ FZ @ FO @ FC @ 0x0;
    SetR(0b0 @ r, s @ s);
    Cycles(6)
}

val execute_NOP : unit -> unit

function execute_NOP () = Cycles(6)

val execute_SIN : unit -> unit

function execute_SIN () = {
    Sin();
    Cycles(6)
}

/** Shifts and rotates of R0 to R3, one bit (n = 0) or two: 0 SWAP 1 SLL
   2 RLC 3 SLLC 4 SLR 5 SAR 6 RRC 7 SARC. The right shifts and SWAP take S
   from bit 7 of the result, the left shifts from bit 15. */

val execute_SHIFT : (bits(3), bits(1), bits(2)) -> unit

function execute_SHIFT (op, n, rr) = {
    NoInterrupt();
    let r : bits(3) = 0b0 @ rr;
    let v = GetR(r);
    let two = n == 0b1;
    let c = FC;
    let o = FO;
    let x : bits(16) = match op {
        0b000 => if two then v[7 .. 0] @ v[7 .. 0] else v[7 .. 0] @ v[15 .. 8],
        0b001 => if two then v[13 .. 0] @ 0b00 else v[14 .. 0] @ 0b0,
        0b010 => if two then v[13 .. 0] @ c @ o else v[14 .. 0] @ c,
        0b011 => if two then v[13 .. 0] @ 0b00 else v[14 .. 0] @ 0b0,
        0b100 => if two then 0b00 @ v[15 .. 2] else 0b0 @ v[15 .. 1],
        0b101 => if two then [v[15]] @ [v[15]] @ v[15 .. 2] else [v[15]] @ v[15 .. 1],
        0b110 => if two then o @ c @ v[15 .. 2] else c @ v[15 .. 1],
        _ => if two then [v[15]] @ [v[15]] @ v[15 .. 2] else [v[15]] @ v[15 .. 1]
    };
    match op {
        0b010 => {
            FC = [v[15]];
            if two then FO = [v[14]]
        },
        0b011 => {
            FC = [v[15]];
            if two then FO = [v[14]]
        },
        0b110 => {
            FC = [v[0]];
            if two then FO = [v[1]]
        },
        0b111 => {
            FC = [v[0]];
            if two then FO = [v[1]]
        },
        _ => ()
    };
    if op == 0b001 | op == 0b010 | op == 0b011 then FS = [x[15]] else FS = [x[7]];
    FZ = Bit(x == 0x0000);
    SetR(r, x);
    Cycles(if two then 8 else 6)
}

/** Register to register: 2 MOVR (TSTR when s = d) 3 ADDR 4 SUBR 5 CMPR
   6 ANDR 7 XORR (CLRR when s = d). MOVR to R6 or R7 takes a cycle more;
   MOVR from R4 or R5 to R7 is a return. */

val execute_REG2 : (bits(3), bits(3), bits(3)) -> unit

function execute_REG2 (op, s, d) = {
    let v = GetR(s);
    if op == 0b010 then {
        SetSZ(v);
        let k = if s == 0b100 | s == 0b101 then BranchType_RET else BranchType_JMP;
        SetRK(d, v, k);
        Cycles(if d == 0b110 | d == 0b111 then 7 else 6)
    } else {
        Apply(op, d, v);
        Cycles(6)
    }
}

/** The branch conditions (bit 3 inverts): 0 always 1 C 2 O 3 not S 4 Z
   5 S xor O 6 Z or (S xor O) 7 C xor S. */

val Cond : bits(4) -> bool

function Cond (c) = {
    let t : bool = match c[2 .. 0] {
        0b000 => true,
        0b001 => FC == 0b1,
        0b010 => FO == 0b1,
        0b011 => FS == 0b0,
        0b100 => FZ == 0b1,
        0b101 => FS != FO,
        0b110 => FZ == 0b1 | FS != FO,
        _ => FC != FS
    };
    if c[3] == bitone then not_bool(t) else t
}

/** Branches: the displacement word follows; the target is the address
   after it plus the displacement, or minus the displacement plus one
   (a ones' complement subtraction) when dir is set. ext selects BEXT. */

val execute_BRANCH : (bits(1), bits(1), bits(4)) -> unit

function execute_BRANCH (dir, ext, c) = {
    let off = Fetch();
    let next = FetchAddr;
    let t = if dir == 0b1 then next + not_vec(off) else next + off;
    let take : bool = if ext == 0b1 then External(c) else Cond(c);
    if take then {
        BranchTo(t, BranchType_JMP);
        Cycles(9)
    } else {
        Cycles(7)
    }
}

/** MVO: 0 direct, 1 to 3 indirect, 4 to 6 indirect with post-increment
   (6 is PSHR), 7 to the word after the instruction (MVOI). */

val execute_MVO : (bits(3), bits(3)) -> unit

function execute_MVO (m, s) = {
    NoInterrupt();
    match m {
        0b000 => {
            let a = Fetch();
            Wr(a, GetR(s));
            Cycles(11)
        },
        0b111 => {
            let a = FetchAddr;
            Wr(a, GetR(s));
            FetchAddr = FetchAddr + 0x0001;
            Extent(a);
            Cycles(9)
        },
        _ => {
            let a = GetR(m);
            Wr(a, GetR(s));
            if m == 0b100 | m == 0b101 | m == 0b110 then SetR(m, a + 0x0001);
            Cycles(9)
        }
    }
}

/** The operand of an external reference read without SDBD. */

val ReadSingle : bits(3) -> bits(16)

function ReadSingle (m) = match m {
    0b000 => {
        let a = Fetch();
        Rd(a)
    },
    0b110 => {
        let a = R6 - 0x0001;
        R6 = a;
        Rd(a)
    },
    0b111 => Fetch(),
    _ => {
        let a = GetR(m);
        let v = Rd(a);
        if m == 0b100 | m == 0b101 then SetR(m, a + 0x0001);
        v
    }
}

/** The operand after SDBD: the low byte from the first read, the high
   byte from the second. R1 to R3 and a direct address read the same
   word twice; R4, R5 and R7 step to the next word; R6 pre-decrements
   twice. */

val ReadDouble : bits(3) -> bits(16)

function ReadDouble (m) = {
    let (lo, hi) : (bits(16), bits(16)) = match m {
        0b000 => {
            let a = Fetch();
            let l = Rd(a);
            (l, Rd(a))
        },
        0b110 => {
            let a = R6 - 0x0001;
            let l = Rd(a);
            let b = a - 0x0001;
            let h = Rd(b);
            R6 = b;
            (l, h)
        },
        0b111 => {
            let l = Fetch();
            (l, Fetch())
        },
        _ => {
            let a = GetR(m);
            if m == 0b100 | m == 0b101 then {
                let l = Rd(a);
                let h = Rd(a + 0x0001);
                SetR(m, a + 0x0002);
                (l, h)
            } else {
                let l = Rd(a);
                (l, Rd(a))
            }
        }
    };
    hi[7 .. 0] @ lo[7 .. 0]
}

/** External reference reads: op 2 MVI 3 ADD 4 SUB 5 CMP 6 AND 7 XOR, mode
   m as for MVO (6 pre-decrements R6: PULR), register d. The cycles do not
   count the SDBD before. A read from the stack into R7 is a return. */

val execute_READ : (bits(3), bits(3), bits(3)) -> unit

function execute_READ (op, m, d) = {
    let v = if Double == 0b1 then ReadDouble(m) else ReadSingle(m);
    if op == 0b010 & m == 0b110 then SetRK(d, v, BranchType_RET) else Apply(op, d, v);
    let n : int = if Double == 0b1 then {
        if m == 0b110 then 13 else 10
    } else {
        if m == 0b000 then 10 else if m == 0b110 then 11 else 8
    };
    Cycles(n)
}

/** J, JE, JD, JSR, JSRE, JSRD: two more words; bb 0 to 2 saves the
   address after the instruction in R4 to R6 (a call), 3 saves nothing;
   ii 1 sets I, 2 clears it, 3 is no instruction of the manual and does
   not jump. */

val execute_JUMP : (bits(2), bits(2)) -> unit

function execute_JUMP (bb, ii) = {
    let a1 = Fetch();
    let a2 = Fetch();
    let t : bits(16) = a1[7 .. 2] @ a2[9 .. 0];
    if ii != 0b11 then {
        if bb != 0b11 then SetR(0b1 @ bb, FetchAddr);
        if ii == 0b01 then FI = 0b1;
        if ii == 0b10 then FI = 0b0;
        BranchTo(t, if bb == 0b11 then BranchType_JMP else BranchType_CALL)
    };
    Cycles(12)
}

val __DecodeCP1610 : bits(10) -> unit

scattered function __DecodeCP1610

function clause __DecodeCP1610 (0b0000000000) = execute_HLT()

function clause __DecodeCP1610 (0b0000000001) = execute_SDBD()

function clause __DecodeCP1610 (0b0000000010) = execute_FLAG(0b010)

function clause __DecodeCP1610 (0b0000000011) = execute_FLAG(0b011)

function clause __DecodeCP1610 (0b0000000101) = execute_FLAG(0b101)

function clause __DecodeCP1610 (0b0000000110) = execute_FLAG(0b110)

function clause __DecodeCP1610 (0b0000000111) = execute_FLAG(0b111)

function clause __DecodeCP1610 (0b0000001 @ r : bits(3)) = execute_UNARY(0b001, r)

function clause __DecodeCP1610 (0b0000010 @ r : bits(3)) = execute_UNARY(0b010, r)

function clause __DecodeCP1610 (0b0000011 @ r : bits(3)) = execute_UNARY(0b011, r)

function clause __DecodeCP1610 (0b0000100 @ r : bits(3)) = execute_UNARY(0b100, r)

function clause __DecodeCP1610 (0b0000101 @ r : bits(3)) = execute_UNARY(0b101, r)

function clause __DecodeCP1610 (0b00001100 @ r : bits(2)) = execute_GSWD(r)

function clause __DecodeCP1610 (0b000011010 @ x : bits(1)) = execute_NOP()

function clause __DecodeCP1610 (0b000011011 @ x : bits(1)) = execute_SIN()

function clause __DecodeCP1610 (0b0000111 @ r : bits(3)) = execute_UNARY(0b111, r)

function clause __DecodeCP1610 (0b0001 @ op : bits(3) @ n : bits(1) @ r : bits(2)) = execute_SHIFT(op, n, r)

function clause __DecodeCP1610 (0b0 @ op : bits(3) @ s : bits(3) @ d : bits(3)) = execute_REG2(op, s, d)

function clause __DecodeCP1610 (0b1000 @ dir : bits(1) @ ext : bits(1) @ c : bits(4)) = execute_BRANCH(dir, ext, c)

function clause __DecodeCP1610 (0b1001 @ m : bits(3) @ s : bits(3)) = execute_MVO(m, s)

function clause __DecodeCP1610 (0b1 @ op : bits(3) @ m : bits(3) @ d : bits(3)) = execute_READ(op, m, d)

end __DecodeCP1610

/** The jumps, by the second word's bits 9 and 8 (bb) and 1 and 0 (ii). */

val __CP1610_Jump : bits(4) -> unit

scattered function __CP1610_Jump

function clause __CP1610_Jump (0b00 @ ii : bits(2)) = execute_JUMP(0b00, ii)

function clause __CP1610_Jump (0b01 @ ii : bits(2)) = execute_JUMP(0b01, ii)

function clause __CP1610_Jump (0b10 @ ii : bits(2)) = execute_JUMP(0b10, ii)

function clause __CP1610_Jump (0b11 @ ii : bits(2)) = execute_JUMP(0b11, ii)

end __CP1610_Jump

/** The entries the generator makes: 0 the interrupt sequence (push PC on
   the stack, then the address the interrupting device puts on the bus,
   0x1004 on the machines relift runs), 1 reset (the starting address,
   0x1000). PC is the address the interrupt returns to. */

val execute_INTERRUPT : unit -> unit

function execute_INTERRUPT () = {
    Slot = 0x01;
    Wr(R6, PC);
    R6 = R6 + 0x0001;
    BranchTo(0x1004, BranchType_CALL);
    Cycles(9)
}

val execute_RESET : unit -> unit

function execute_RESET () = BranchTo(0x1000, BranchType_JMP)

val __CP1610_Accept : bits(2) -> unit

scattered function __CP1610_Accept

function clause __CP1610_Accept (0b00) = execute_INTERRUPT()

function clause __CP1610_Accept (0b01) = execute_RESET()

end __CP1610_Accept

/** One instruction, as the generator runs it: Begin, then the decle's
   clause. */

val Step : unit -> unit

function Step () = {
    Begin();
    __DecodeCP1610(MemFetch(PC, 0)[9 .. 0])
}
