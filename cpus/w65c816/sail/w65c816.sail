/*!
The WDC W65C816S instruction set: all 256 opcodes in emulation mode and
in native mode with each width of the accumulator and memory (M) and of
the index registers (X), and the interrupt entries (IRQ, NMI, ABORT,
RESET; BRK and COP are opcodes). Part of relift, MIT licensed; our own
work from the WDC W65C816S datasheet (its table of the address bus in
each cycle), the fullsnes and SNESdev wiki CPU pages, and the bus cycles
SingleStepTests 65816 records.

Mode: E, M and X of the template set are the lift-time registers ModeE,
ModeM and ModeX, fixed per template as Page is in the Z80 model (in
emulation mode M and X are 1). Every instruction reads them; the
instructions that change a mode bit (REP, SEP, XCE, PLP, RTI and the
RESET entry) write the state flags FE, FM and FX, and the lifter ends the
block there with the next block in the set the new flags give.

State: A (the 16-bit accumulator C; A is its low byte when M is 1), X,
Y, S, D (direct page), DB (data bank), the flags N V D I Z C one bit each,
FE, FM and FX, and PC: the 24-bit address K:PC of the instruction, and in
an interrupt entry the address it returns to. The program bank K is the
high byte of PC. With X set the high bytes of X and Y are 0; in emulation
mode the high byte of S is 1.

Every bus cycle is a cut call in order: MemFetch for the instruction's
own bytes (known at lift time), MemRead and MemWrite with the kind of the
cycle (0 a data cycle, 1 a vector pull, 2 a locked cycle of a
read-modify-write, 3 its emulation-mode dummy write, which drives no data
address), and Idle for an internal cycle with the address the CPU puts on
the bus (kind 2 when locked). MemSkip is the internal cycle of WDM's
second byte. An internal cycle may depend on run-time state (the low byte
of D, a page crossing, a taken branch); a memory cycle never does.
BranchTo is a control transfer; an instruction without one goes on to the
next. Wai and Stp are the per-CPU layer's WAI and STP, each one cycle
without an address.
*/

default Order dec

$include <prelude.sail>

register A : bits(16)
register X : bits(16)
register Y : bits(16)
register S : bits(16)
register D : bits(16)
register DB : bits(8)
register FN : bits(1)
register FV : bits(1)
register FD : bits(1)
register FI : bits(1)
register FZ : bits(1)
register FC : bits(1)
register FM : bits(1)
register FX : bits(1)
register FE : bits(1)
register PC : bits(24)

/** Lift-time values of the model: the template set's E, M and X. */
register ModeE : bits(1)
register ModeM : bits(1)
register ModeX : bits(1)

/** Lift-time value of the model: the offset in the bank of the next
   instruction byte. */
register FetchAddr : bits(16)

enum BranchType = {BranchType_JMP, BranchType_CALL, BranchType_RET}

val MemFetch : bits(24) -> bits(8)

val MemRead : (bits(24), int) -> bits(8)

val MemWrite : (bits(24), bits(8), int) -> unit

val Idle : (bits(24), int) -> unit

val MemSkip : bits(24) -> unit

val BranchTo : (bits(24), BranchType) -> unit

val Wai : unit -> unit

val Stp : unit -> unit

val ZeroExtend : forall 'n 'm, 'm >= 'n. (bits('n), int('m)) -> bits('m)

function ZeroExtend (x, m) = sail_zero_extend(x, m)

val SignExtend : forall 'n 'm, 'm >= 'n. (bits('n), int('m)) -> bits('m)

function SignExtend (x, m) = sail_sign_extend(x, m)

val Bit : bool -> bits(1)

function Bit (b) = if b then 0b1 else 0b0

val MW : unit -> bool

function MW () = ModeM == 0b0

val XW : unit -> bool

function XW () = ModeX == 0b0

val K : unit -> bits(8)

function K () = PC[23 .. 16]

val Begin : unit -> unit

function Begin () = {
    let op = MemFetch(PC);
    FetchAddr = PC[15 .. 0] + 0x0001
}

val Fetch : unit -> bits(8)

function Fetch () = {
    let v = MemFetch(K() @ FetchAddr);
    FetchAddr = FetchAddr + 0x0001;
    v
}

/** The internal cycle after the opcode of a one-byte instruction, at the
   next byte; and the one after an operand, at the operand's last byte. */

val IdleNext : unit -> unit

function IdleNext () = Idle(K() @ FetchAddr, 0)

val IdleLast : unit -> unit

function IdleLast () = Idle(K() @ (FetchAddr - 0x0001), 0)

val Rd : (bits(24), int) -> bits(8)

function Rd (a, k) = MemRead(a, k)

val Wr : (bits(24), bits(8), int) -> unit

function Wr (a, v, k) = MemWrite(a, v, k)

/** `v` cut to the width `w` gives (16 bits, or the low byte). */

val Wd : (bool, bits(16)) -> bits(16)

function Wd (w, v) = if w then v else 0x00 @ v[7 .. 0]

val SetNZ : (bits(16), bool) -> unit

function SetNZ (v, w) = {
    if w then {
        FN = [v[15]];
        FZ = Bit(v == 0x0000)
    } else {
        FN = [v[7]];
        FZ = Bit(v[7 .. 0] == 0x00)
    }
}

val SetA : bits(16) -> unit

function SetA (v) = A = if MW() then v else A[15 .. 8] @ v[7 .. 0]

val IndexW : bits(16) -> bits(16)

function IndexW (v) = if XW() then v else 0x00 @ v[7 .. 0]

val P_read : bits(1) -> bits(8)

function P_read (b) = if ModeE == 0b1 then FN @ FV @ 0b1 @ b @ FD @ FI @ FZ @ FC
    else FN @ FV @ ModeM @ ModeX @ FD @ FI @ FZ @ FC

/** Writing P: in emulation mode M and X stay 1; in native mode a set X
   clears the high bytes of X and Y. */

val P_write : bits(8) -> unit

function P_write (v) = {
    FN = [v[7]];
    FV = [v[6]];
    FD = [v[3]];
    FI = [v[2]];
    FZ = [v[1]];
    FC = [v[0]];
    if ModeE == 0b0 then {
        FM = [v[5]];
        FX = [v[4]];
        if v[4] == bitone then {
            X = 0x00 @ X[7 .. 0];
            Y = 0x00 @ Y[7 .. 0]
        } else ()
    } else ()
}

/** The stack: Push and Pull keep S in page 1 in emulation mode; PushN and
   PullN (the instructions new in the 65816) move S over 16 bits, and
   FixS puts it back in page 1 at the end of the instruction. */

val Push : bits(8) -> unit

function Push (v) = {
    Wr(0x00 @ S, v, 0);
    S = if ModeE == 0b1 then 0x01 @ (S[7 .. 0] - 0x01) else S - 0x0001
}

val Pull : unit -> bits(8)

function Pull () = {
    S = if ModeE == 0b1 then 0x01 @ (S[7 .. 0] + 0x01) else S + 0x0001;
    Rd(0x00 @ S, 0)
}

val PushN : bits(8) -> unit

function PushN (v) = {
    Wr(0x00 @ S, v, 0);
    S = S - 0x0001
}

val PullN : unit -> bits(8)

function PullN () = {
    S = S + 0x0001;
    Rd(0x00 @ S, 0)
}

val FixS : unit -> unit

function FixS () = if ModeE == 0b1 then S = 0x01 @ S[7 .. 0] else ()

/** Direct page: bank 0 at D plus the offset, wrapping in the page when
   in emulation mode the low byte of D is 0. */

val DP : bits(16) -> bits(24)

function DP (o) = if ModeE == 0b1 then {
        if D[7 .. 0] == 0x00 then 0x00 @ D[15 .. 8] @ o[7 .. 0] else 0x00 @ (D + o)
    } else 0x00 @ (D + o)

/** Direct page without the emulation-mode wrap ([dp], PEI). */

val DPN : bits(16) -> bits(24)

function DPN (o) = 0x00 @ (D + o)

/** The pointer bytes of (dp,X): the direct page address of the offset
   plus X plus `k`, which in emulation mode wraps in the page only when
   the low byte of D is 0, as SingleStepTests records. */

val DPX : (bits(16), bits(16)) -> bits(24)

function DPX (o, k) = DP(o + k)

/** The extra cycle of a direct page access when the low byte of D is not
   0. */

val Idle2 : unit -> unit

function Idle2 () = if D[7 .. 0] != 0x00 then IdleLast() else ()

/** The data bank address of `v` plus the index `i` plus `k`, over 24
   bits. */

val Bank : (bits(16), bits(16), bits(24)) -> bits(24)

function Bank (v, i, k) = (DB @ 0x0000) + ZeroExtend(v, 24) + ZeroExtend(i, 24) + k

/** The cycle of indexing: always for a write or with 16-bit index
   registers, otherwise when the index crosses a page; at the address
   before the page is fixed. */

val Idle4 : (bits(16), bits(16), bool) -> unit

function Idle4 (v, i, w) = {
    let u : bits(24) = DB @ v[15 .. 8] @ (v[7 .. 0] + i[7 .. 0]);
    if w | XW() then Idle(u, 0) else {
        let s : bits(16) = v + i;
        if s[15 .. 8] != v[15 .. 8] then Idle(u, 0) else ()
    }
}

/** Addressing: 1 dp 2 dp,X 3 dp,Y 4 abs 5 abs,X 6 abs,Y 7 (dp,X) 8 (dp),Y
   9 (dp) 10 [dp] 11 [dp],Y 12 long 13 long,X 14 sr,S 15 (sr,S),Y. EA runs
   the cycles before the access and gives the addresses of its low and
   high byte; `w` is a write or read-modify-write, whose indexing always
   takes its cycle. */

val EA : (bits(8), bool) -> (bits(24), bits(24))

function EA (mode, w) = match mode {
    0x01 => {
        let u = ZeroExtend(Fetch(), 16);
        Idle2();
        (DP(u), DP(u + 0x0001))
    },
    0x02 => {
        let u = ZeroExtend(Fetch(), 16);
        Idle2();
        IdleLast();
        (DP(u + X), DP(u + X + 0x0001))
    },
    0x03 => {
        let u = ZeroExtend(Fetch(), 16);
        Idle2();
        IdleLast();
        (DP(u + Y), DP(u + Y + 0x0001))
    },
    0x04 => {
        let lo = Fetch();
        let hi = Fetch();
        (Bank(hi @ lo, 0x0000, 0x000000), Bank(hi @ lo, 0x0000, 0x000001))
    },
    0x05 => {
        let lo = Fetch();
        let hi = Fetch();
        Idle4(hi @ lo, X, w);
        (Bank(hi @ lo, X, 0x000000), Bank(hi @ lo, X, 0x000001))
    },
    0x06 => {
        let lo = Fetch();
        let hi = Fetch();
        Idle4(hi @ lo, Y, w);
        (Bank(hi @ lo, Y, 0x000000), Bank(hi @ lo, Y, 0x000001))
    },
    0x07 => {
        let u = ZeroExtend(Fetch(), 16);
        Idle2();
        IdleLast();
        let lo = Rd(DPX(u + X, 0x0000), 0);
        let hi = Rd(DPX(u + X, 0x0001), 0);
        (Bank(hi @ lo, 0x0000, 0x000000), Bank(hi @ lo, 0x0000, 0x000001))
    },
    0x08 => {
        let u = ZeroExtend(Fetch(), 16);
        Idle2();
        let lo = Rd(DP(u), 0);
        let hi = Rd(DP(u + 0x0001), 0);
        Idle4(hi @ lo, Y, w);
        (Bank(hi @ lo, Y, 0x000000), Bank(hi @ lo, Y, 0x000001))
    },
    0x09 => {
        let u = ZeroExtend(Fetch(), 16);
        Idle2();
        let lo = Rd(DP(u), 0);
        let hi = Rd(DP(u + 0x0001), 0);
        (Bank(hi @ lo, 0x0000, 0x000000), Bank(hi @ lo, 0x0000, 0x000001))
    },
    0x0A => {
        let u = ZeroExtend(Fetch(), 16);
        Idle2();
        let lo = Rd(DPN(u), 0);
        let hi = Rd(DPN(u + 0x0001), 0);
        let bk = Rd(DPN(u + 0x0002), 0);
        let v : bits(24) = bk @ hi @ lo;
        (v, v + 0x000001)
    },
    0x0B => {
        let u = ZeroExtend(Fetch(), 16);
        Idle2();
        let lo = Rd(DPN(u), 0);
        let hi = Rd(DPN(u + 0x0001), 0);
        let bk = Rd(DPN(u + 0x0002), 0);
        let v : bits(24) = (bk @ hi @ lo) + ZeroExtend(Y, 24);
        (v, v + 0x000001)
    },
    0x0C => {
        let lo = Fetch();
        let hi = Fetch();
        let bk = Fetch();
        let v : bits(24) = bk @ hi @ lo;
        (v, v + 0x000001)
    },
    0x0D => {
        let lo = Fetch();
        let hi = Fetch();
        let bk = Fetch();
        let v : bits(24) = (bk @ hi @ lo) + ZeroExtend(X, 24);
        (v, v + 0x000001)
    },
    0x0E => {
        let u = ZeroExtend(Fetch(), 16);
        IdleLast();
        (0x00 @ (S + u), 0x00 @ (S + u + 0x0001))
    },
    _ => {
        let u = ZeroExtend(Fetch(), 16);
        IdleLast();
        let lo = Rd(0x00 @ (S + u), 0);
        let hi = Rd(0x00 @ (S + u + 0x0001), 0);
        Idle(0x00 @ (S + u + 0x0001), 0);
        (Bank(hi @ lo, Y, 0x000000), Bank(hi @ lo, Y, 0x000001))
    }
}

/** ADC and SBC, binary or decimal, digit by digit; V comes from the sum
   before its last decimal adjustment. */

val AdcDec : (bits(32), bits(32), bits(32), bool) -> bits(32)

function AdcDec (a, d, c, w) = {
    let r0 : bits(32) = (a & 0x0000000F) + (d & 0x0000000F) + c;
    let s0 : bits(32) = if signed(r0) > 9 then r0 + 0x00000006 else r0;
    let c1 : bits(32) = if signed(s0) > 15 then 0x00000010 else 0x00000000;
    let r1 : bits(32) = (a & 0x000000F0) + (d & 0x000000F0) + c1 + (s0 & 0x0000000F);
    if w then {
        let s1 : bits(32) = if signed(r1) > 159 then r1 + 0x00000060 else r1;
        let c2 : bits(32) = if signed(s1) > 255 then 0x00000100 else 0x00000000;
        let r2 : bits(32) = (a & 0x00000F00) + (d & 0x00000F00) + c2 + (s1 & 0x000000FF);
        let s2 : bits(32) = if signed(r2) > 2559 then r2 + 0x00000600 else r2;
        let c3 : bits(32) = if signed(s2) > 4095 then 0x00001000 else 0x00000000;
        (a & 0x0000F000) + (d & 0x0000F000) + c3 + (s2 & 0x00000FFF)
    } else r1
}

val SbcDec : (bits(32), bits(32), bits(32), bool) -> bits(32)

function SbcDec (a, d, c, w) = {
    let r0 : bits(32) = (a & 0x0000000F) + (d & 0x0000000F) + c;
    let s0 : bits(32) = if signed(r0) <= 15 then r0 - 0x00000006 else r0;
    let c1 : bits(32) = if signed(s0) > 15 then 0x00000010 else 0x00000000;
    let r1 : bits(32) = (a & 0x000000F0) + (d & 0x000000F0) + c1 + (s0 & 0x0000000F);
    if w then {
        let s1 : bits(32) = if signed(r1) <= 255 then r1 - 0x00000060 else r1;
        let c2 : bits(32) = if signed(s1) > 255 then 0x00000100 else 0x00000000;
        let r2 : bits(32) = (a & 0x00000F00) + (d & 0x00000F00) + c2 + (s1 & 0x000000FF);
        let s2 : bits(32) = if signed(r2) <= 4095 then r2 - 0x00000600 else r2;
        let c3 : bits(32) = if signed(s2) > 4095 then 0x00001000 else 0x00000000;
        (a & 0x0000F000) + (d & 0x0000F000) + c3 + (s2 & 0x00000FFF)
    } else r1
}

val AddSub : (bits(16), bool) -> unit

function AddSub (v, sub) = {
    let w = MW();
    let a : bits(32) = ZeroExtend(Wd(w, A), 32);
    let m : bits(16) = if sub then not_vec(v) else v;
    let d : bits(32) = ZeroExtend(Wd(w, m), 32);
    let c : bits(32) = ZeroExtend(FC, 32);
    let r : bits(32) = if FD == 0b1 then {
        if sub then SbcDec(a, d, c, w) else AdcDec(a, d, c, w)
    } else a + d + c;
    let top : bits(32) = if w then 0x00008000 else 0x00000080;
    FV = Bit(((not_vec(xor_vec(a, d)) & xor_vec(a, r)) & top) != 0x00000000);
    let lim : int = if w then 65535 else 255;
    let top9 : int = if w then 40959 else 159;
    let fix : bits(32) = if w then 0x00006000 else 0x00000060;
    let r2 : bits(32) = if FD == 0b1 then {
        if sub then {
            if signed(r) <= lim then r - fix else r
        } else {
            if signed(r) > top9 then r + fix else r
        }
    } else r;
    FC = Bit(signed(r2) > lim);
    let res : bits(16) = r2[15 .. 0];
    SetNZ(res, w);
    SetA(res)
}

val Compare : (bits(16), bits(16), bool) -> unit

function Compare (r, v, w) = {
    let d : bits(17) = ZeroExtend(Wd(w, r), 17) - ZeroExtend(Wd(w, v), 17);
    FC = not_vec([d[16]]);
    SetNZ(d[15 .. 0], w)
}

/** The read operations: 0 LDA 1 LDX 2 LDY 3 EOR 4 AND 5 ORA 6 ADC 7 SBC
   8 CMP 9 CPX 10 CPY 11 BIT 12 BIT immediate (Z only). */

val ReadOp : (bits(8), bits(16)) -> unit

function ReadOp (op, v) = {
    let m = MW();
    let x = XW();
    match op {
        0x00 => { SetA(v); SetNZ(v, m) },
        0x01 => { X = IndexW(v); SetNZ(v, x) },
        0x02 => { Y = IndexW(v); SetNZ(v, x) },
        0x03 => { let r = xor_vec(A, v); SetA(r); SetNZ(r, m) },
        0x04 => { let r = A & v; SetA(r); SetNZ(r, m) },
        0x05 => { let r = A | v; SetA(r); SetNZ(r, m) },
        0x06 => AddSub(v, false),
        0x07 => AddSub(v, true),
        0x08 => Compare(A, v, m),
        0x09 => Compare(X, v, x),
        0x0A => Compare(Y, v, x),
        0x0B => {
            if m then {
                FN = [v[15]];
                FV = [v[14]]
            } else {
                FN = [v[7]];
                FV = [v[6]]
            };
            FZ = Bit(Wd(m, A & v) == 0x0000)
        },
        _ => FZ = Bit(Wd(m, A & v) == 0x0000)
    }
}

val execute_READ : (bits(8), bits(8)) -> unit

function execute_READ (mode, op) = {
    let w = if op == 0x01 | op == 0x02 | op == 0x09 | op == 0x0A then XW() else MW();
    let v : bits(16) = if mode == 0x00 then {
        let lo = Fetch();
        if w then {
            let hi = Fetch();
            hi @ lo
        } else 0x00 @ lo
    } else {
        let (a0, a1) = EA(mode, false);
        let lo = Rd(a0, 0);
        if w then {
            let hi = Rd(a1, 0);
            hi @ lo
        } else 0x00 @ lo
    };
    ReadOp(op, v)
}

/** The stores: 0 STA 1 STX 2 STY 3 STZ. */

val execute_WRITE : (bits(8), bits(8)) -> unit

function execute_WRITE (mode, r) = {
    let w = if r == 0x01 | r == 0x02 then XW() else MW();
    let v : bits(16) = match r {
        0x00 => A,
        0x01 => X,
        0x02 => Y,
        _ => 0x0000
    };
    let (a0, a1) = EA(mode, true);
    Wr(a0, v[7 .. 0], 0);
    if w then Wr(a1, v[15 .. 8], 0) else ()
}

/** The read-modify-write operations: 0 ASL 1 LSR 2 ROL 3 ROR 4 INC 5 DEC
   6 TSB 7 TRB, on `v` of the width `w`. */

val RmwOp : (bits(8), bits(16), bool) -> bits(16)

function RmwOp (op, v, w) = {
    let m = Wd(w, v);
    let hb : bits(1) = if w then [m[15]] else [m[7]];
    let r : bits(16) = match op {
        0x00 => { FC = hb; m[14 .. 0] @ 0b0 },
        0x01 => { FC = [m[0]]; 0b0 @ m[15 .. 1] },
        0x02 => { let c = FC; FC = hb; m[14 .. 0] @ c },
        0x03 => {
            let c = FC;
            FC = [m[0]];
            if w then c @ m[15 .. 1] else 0x00 @ c @ m[7 .. 1]
        },
        0x04 => m + 0x0001,
        0x05 => m - 0x0001,
        0x06 => { FZ = Bit(Wd(w, A & m) == 0x0000); m | A },
        _ => { FZ = Bit(Wd(w, A & m) == 0x0000); m & not_vec(A) }
    };
    let out = Wd(w, r);
    if op == 0x06 | op == 0x07 then () else SetNZ(out, w);
    out
}

val execute_RMW : (bits(8), bits(8)) -> unit

function execute_RMW (mode, op) = {
    let w = MW();
    let (a0, a1) = EA(mode, true);
    if ModeE == 0b1 then {
        let v = Rd(a0, 2);
        Wr(a0, v, 3);
        let r = RmwOp(op, 0x00 @ v, false);
        Wr(a0, r[7 .. 0], 2)
    } else {
        let lo = Rd(a0, 2);
        let v : bits(16) = if w then {
            let hi = Rd(a1, 2);
            hi @ lo
        } else 0x00 @ lo;
        Idle(if w then a1 else a0, 2);
        let r = RmwOp(op, v, w);
        if w then Wr(a1, r[15 .. 8], 2) else ();
        Wr(a0, r[7 .. 0], 2)
    }
}

val execute_ACC : bits(8) -> unit

function execute_ACC (op) = {
    IdleNext();
    SetA(RmwOp(op, A, MW()))
}

/** Implied: 0 NOP 1 INX 2 INY 3 DEX 4 DEY 5 TAX 6 TAY 7 TXA 8 TYA 9 TXY
   10 TYX 11 TSX 12 TXS 13 TCS 14 TSC 15 TCD 16 TDC 17 CLC 18 SEC 19 CLI
   20 SEI 21 CLV 22 CLD 23 SED. */

val execute_IMPLIED : bits(8) -> unit

function execute_IMPLIED (op) = {
    IdleNext();
    let m = MW();
    let x = XW();
    match op {
        0x00 => (),
        0x01 => { let r = IndexW(X + 0x0001); X = r; SetNZ(r, x) },
        0x02 => { let r = IndexW(Y + 0x0001); Y = r; SetNZ(r, x) },
        0x03 => { let r = IndexW(X - 0x0001); X = r; SetNZ(r, x) },
        0x04 => { let r = IndexW(Y - 0x0001); Y = r; SetNZ(r, x) },
        0x05 => { let r = IndexW(A); X = r; SetNZ(r, x) },
        0x06 => { let r = IndexW(A); Y = r; SetNZ(r, x) },
        0x07 => { SetA(X); SetNZ(X, m) },
        0x08 => { SetA(Y); SetNZ(Y, m) },
        0x09 => { let r = IndexW(X); Y = r; SetNZ(r, x) },
        0x0A => { let r = IndexW(Y); X = r; SetNZ(r, x) },
        0x0B => { let r = IndexW(S); X = r; SetNZ(r, x) },
        0x0C => S = if ModeE == 0b1 then 0x01 @ X[7 .. 0] else X,
        0x0D => S = if ModeE == 0b1 then 0x01 @ A[7 .. 0] else A,
        0x0E => { A = S; SetNZ(S, true) },
        0x0F => { D = A; SetNZ(A, true) },
        0x10 => { A = D; SetNZ(D, true) },
        0x11 => FC = 0b0,
        0x12 => FC = 0b1,
        0x13 => FI = 0b0,
        0x14 => FI = 0b1,
        0x15 => FV = 0b0,
        0x16 => FD = 0b0,
        _ => FD = 0b1
    }
}

val execute_XBA : unit -> unit

function execute_XBA () = {
    IdleNext();
    IdleNext();
    let r : bits(16) = A[7 .. 0] @ A[15 .. 8];
    A = r;
    SetNZ(r, false)
}

/** XCE swaps C and E; entering emulation mode sets M and X, clears the
   high bytes of X and Y and puts S in page 1. */

val execute_XCE : unit -> unit

function execute_XCE () = {
    IdleNext();
    let c = FC;
    FC = ModeE;
    FE = c;
    if c == 0b1 then {
        FM = 0b1;
        FX = 0b1;
        X = 0x00 @ X[7 .. 0];
        Y = 0x00 @ Y[7 .. 0];
        S = 0x01 @ S[7 .. 0]
    } else ()
}

/** REP and SEP. */

val execute_FLAGS : bool -> unit

function execute_FLAGS (set) = {
    let v = Fetch();
    IdleLast();
    let p = P_read(0b1);
    P_write(if set then p | v else p & not_vec(v))
}

/** The pushes: 0 PHP 1 PHA 2 PHX 3 PHY 4 PHB 5 PHK 6 PHD. */

val execute_PUSH : bits(8) -> unit

function execute_PUSH (r) = {
    IdleNext();
    match r {
        0x00 => Push(P_read(0b1)),
        0x01 => {
            if MW() then Push(A[15 .. 8]) else ();
            Push(A[7 .. 0])
        },
        0x02 => {
            if XW() then Push(X[15 .. 8]) else ();
            Push(X[7 .. 0])
        },
        0x03 => {
            if XW() then Push(Y[15 .. 8]) else ();
            Push(Y[7 .. 0])
        },
        0x04 => Push(DB),
        0x05 => Push(K()),
        _ => {
            PushN(D[15 .. 8]);
            PushN(D[7 .. 0]);
            FixS()
        }
    }
}

/** The pulls: 0 PLP 1 PLA 2 PLX 3 PLY 4 PLB 5 PLD. */

val execute_PULL : bits(8) -> unit

function execute_PULL (r) = {
    IdleNext();
    IdleNext();
    match r {
        0x00 => P_write(Pull()),
        0x01 => {
            let lo = Pull();
            let v : bits(16) = if MW() then {
                let hi = Pull();
                hi @ lo
            } else 0x00 @ lo;
            SetA(v);
            SetNZ(v, MW())
        },
        0x02 => {
            let lo = Pull();
            let v : bits(16) = if XW() then {
                let hi = Pull();
                hi @ lo
            } else 0x00 @ lo;
            X = v;
            SetNZ(v, XW())
        },
        0x03 => {
            let lo = Pull();
            let v : bits(16) = if XW() then {
                let hi = Pull();
                hi @ lo
            } else 0x00 @ lo;
            Y = v;
            SetNZ(v, XW())
        },
        0x04 => {
            let v = PullN();
            DB = v;
            SetNZ(0x00 @ v, false);
            FixS()
        },
        _ => {
            let lo = PullN();
            let hi = PullN();
            D = hi @ lo;
            SetNZ(hi @ lo, true);
            FixS()
        }
    }
}

val execute_PEA : unit -> unit

function execute_PEA () = {
    let lo = Fetch();
    let hi = Fetch();
    PushN(hi);
    PushN(lo);
    FixS()
}

val execute_PEI : unit -> unit

function execute_PEI () = {
    let u = ZeroExtend(Fetch(), 16);
    Idle2();
    let lo = Rd(DPN(u), 0);
    let hi = Rd(DPN(u + 0x0001), 0);
    PushN(hi);
    PushN(lo);
    FixS()
}

val execute_PER : unit -> unit

function execute_PER () = {
    let lo = Fetch();
    let hi = Fetch();
    IdleLast();
    let t : bits(16) = FetchAddr + (hi @ lo);
    PushN(t[15 .. 8]);
    PushN(t[7 .. 0]);
    FixS()
}

/** cc: 0 BPL 1 BMI 2 BVC 3 BVS 4 BCC 5 BCS 6 BNE 7 BEQ 8 BRA. A taken
   branch takes a cycle, and in emulation mode one more when it crosses a
   page. */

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
    let next = FetchAddr;
    let t : bits(16) = next + SignExtend(off, 16);
    let cross = ModeE == 0b1 & t[15 .. 8] != next[15 .. 8];
    if CondValue(cc) then {
        if cross then IdleLast() else ();
        IdleLast();
        BranchTo(K() @ t, BranchType_JMP)
    } else ()
}

val execute_BRL : unit -> unit

function execute_BRL () = {
    let lo = Fetch();
    let hi = Fetch();
    IdleLast();
    BranchTo(K() @ (FetchAddr + (hi @ lo)), BranchType_JMP)
}

val execute_JMP : unit -> unit

function execute_JMP () = {
    let lo = Fetch();
    let hi = Fetch();
    BranchTo(K() @ hi @ lo, BranchType_JMP)
}

val execute_JML : unit -> unit

function execute_JML () = {
    let lo = Fetch();
    let hi = Fetch();
    let bk = Fetch();
    BranchTo(bk @ hi @ lo, BranchType_JMP)
}

val execute_JMP_IND : unit -> unit

function execute_JMP_IND () = {
    let lo = Fetch();
    let hi = Fetch();
    let v : bits(16) = hi @ lo;
    let tl = Rd(0x00 @ v, 0);
    let th = Rd(0x00 @ (v + 0x0001), 0);
    BranchTo(K() @ th @ tl, BranchType_JMP)
}

val execute_JMP_INDX : unit -> unit

function execute_JMP_INDX () = {
    let lo = Fetch();
    let hi = Fetch();
    IdleLast();
    let p : bits(16) = (hi @ lo) + X;
    let tl = Rd(K() @ p, 0);
    let th = Rd(K() @ (p + 0x0001), 0);
    BranchTo(K() @ th @ tl, BranchType_JMP)
}

val execute_JML_IND : unit -> unit

function execute_JML_IND () = {
    let lo = Fetch();
    let hi = Fetch();
    let v : bits(16) = hi @ lo;
    let tl = Rd(0x00 @ v, 0);
    let th = Rd(0x00 @ (v + 0x0001), 0);
    let tb = Rd(0x00 @ (v + 0x0002), 0);
    BranchTo(tb @ th @ tl, BranchType_JMP)
}

val execute_JSR : unit -> unit

function execute_JSR () = {
    let lo = Fetch();
    let hi = Fetch();
    IdleLast();
    let r : bits(16) = FetchAddr - 0x0001;
    Push(r[15 .. 8]);
    Push(r[7 .. 0]);
    BranchTo(K() @ hi @ lo, BranchType_CALL)
}

val execute_JSL : unit -> unit

function execute_JSL () = {
    let lo = Fetch();
    let hi = Fetch();
    PushN(K());
    Idle(0x00 @ (S + 0x0001), 0);
    let bk = Fetch();
    let r : bits(16) = FetchAddr - 0x0001;
    PushN(r[15 .. 8]);
    PushN(r[7 .. 0]);
    FixS();
    BranchTo(bk @ hi @ lo, BranchType_CALL)
}

val execute_JSR_INDX : unit -> unit

function execute_JSR_INDX () = {
    let lo = Fetch();
    let r = FetchAddr;
    PushN(r[15 .. 8]);
    PushN(r[7 .. 0]);
    let hi = Fetch();
    IdleLast();
    let p : bits(16) = (hi @ lo) + X;
    let tl = Rd(K() @ p, 0);
    let th = Rd(K() @ (p + 0x0001), 0);
    FixS();
    BranchTo(K() @ th @ tl, BranchType_CALL)
}

val execute_RTS : unit -> unit

function execute_RTS () = {
    IdleNext();
    IdleNext();
    let lo = Pull();
    let hi = Pull();
    Idle(0x00 @ S, 0);
    BranchTo(K() @ ((hi @ lo) + 0x0001), BranchType_RET)
}

val execute_RTL : unit -> unit

function execute_RTL () = {
    IdleNext();
    IdleNext();
    let lo = PullN();
    let hi = PullN();
    let bk = PullN();
    FixS();
    BranchTo(bk @ ((hi @ lo) + 0x0001), BranchType_RET)
}

val execute_RTI : unit -> unit

function execute_RTI () = {
    IdleNext();
    IdleNext();
    P_write(Pull());
    let lo = Pull();
    let hi = Pull();
    if ModeE == 0b1 then BranchTo(K() @ hi @ lo, BranchType_RET) else {
        let bk = Pull();
        BranchTo(bk @ hi @ lo, BranchType_RET)
    }
}

/** The interrupt sequence after its first cycles: in native mode push K,
   then the return address and P (B as given in emulation mode), set I,
   clear D, and jump through the vector into bank 0. */

val Interrupt : (bits(24), bits(1), bits(16), bits(16)) -> unit

function Interrupt (ret, b, vn, ve) = {
    if ModeE == 0b0 then Push(ret[23 .. 16]) else ();
    Push(ret[15 .. 8]);
    Push(ret[7 .. 0]);
    Push(P_read(b));
    FI = 0b1;
    FD = 0b0;
    let vec : bits(16) = if ModeE == 0b1 then ve else vn;
    let lo = Rd(0x00 @ vec, 1);
    let hi = Rd(0x00 @ (vec + 0x0001), 1);
    BranchTo(0x00 @ hi @ lo, BranchType_CALL)
}

/** BRK and COP: the signature byte, then the interrupt sequence. */

val execute_BRK : bool -> unit

function execute_BRK (cop) = {
    let _ = Fetch();
    let ret : bits(24) = K() @ FetchAddr;
    if cop then Interrupt(ret, 0b1, 0xFFE4, 0xFFF4) else Interrupt(ret, 0b1, 0xFFE6, 0xFFFE)
}

/** MVN and MVP: one byte per execution; the instruction runs again until
   A, the count less one, wraps to 0xFFFF. */

val execute_MOVE : bool -> unit

function execute_MOVE (up) = {
    let dst = Fetch();
    let src = Fetch();
    DB = dst;
    let v = Rd(src @ X, 0);
    let at : bits(24) = dst @ Y;
    Wr(at, v, 0);
    Idle(at, 0);
    X = IndexW(if up then X + 0x0001 else X - 0x0001);
    Y = IndexW(if up then Y + 0x0001 else Y - 0x0001);
    Idle(at, 0);
    let n = A;
    A = n - 0x0001;
    if n != 0x0000 then BranchTo(PC, BranchType_JMP) else ()
}

val execute_WAIT : bool -> unit

function execute_WAIT (stop) = {
    IdleNext();
    IdleNext();
    if stop then Stp() else Wai()
}

val execute_WDM : unit -> unit

function execute_WDM () = MemSkip(K() @ FetchAddr)

val __Decode65816 : bits(8) -> unit

scattered function __Decode65816

function clause __Decode65816 (0x00) = execute_BRK(false)

function clause __Decode65816 (0x01) = execute_READ(0x07, 0x05)

function clause __Decode65816 (0x02) = execute_BRK(true)

function clause __Decode65816 (0x03) = execute_READ(0x0E, 0x05)

function clause __Decode65816 (0x04) = execute_RMW(0x01, 0x06)

function clause __Decode65816 (0x05) = execute_READ(0x01, 0x05)

function clause __Decode65816 (0x06) = execute_RMW(0x01, 0x00)

function clause __Decode65816 (0x07) = execute_READ(0x0A, 0x05)

function clause __Decode65816 (0x08) = execute_PUSH(0x00)

function clause __Decode65816 (0x09) = execute_READ(0x00, 0x05)

function clause __Decode65816 (0x0A) = execute_ACC(0x00)

function clause __Decode65816 (0x0B) = execute_PUSH(0x06)

function clause __Decode65816 (0x0C) = execute_RMW(0x04, 0x06)

function clause __Decode65816 (0x0D) = execute_READ(0x04, 0x05)

function clause __Decode65816 (0x0E) = execute_RMW(0x04, 0x00)

function clause __Decode65816 (0x0F) = execute_READ(0x0C, 0x05)

function clause __Decode65816 (0x10) = execute_BRANCH(0x00)

function clause __Decode65816 (0x11) = execute_READ(0x08, 0x05)

function clause __Decode65816 (0x12) = execute_READ(0x09, 0x05)

function clause __Decode65816 (0x13) = execute_READ(0x0F, 0x05)

function clause __Decode65816 (0x14) = execute_RMW(0x01, 0x07)

function clause __Decode65816 (0x15) = execute_READ(0x02, 0x05)

function clause __Decode65816 (0x16) = execute_RMW(0x02, 0x00)

function clause __Decode65816 (0x17) = execute_READ(0x0B, 0x05)

function clause __Decode65816 (0x18) = execute_IMPLIED(0x11)

function clause __Decode65816 (0x19) = execute_READ(0x06, 0x05)

function clause __Decode65816 (0x1A) = execute_ACC(0x04)

function clause __Decode65816 (0x1B) = execute_IMPLIED(0x0D)

function clause __Decode65816 (0x1C) = execute_RMW(0x04, 0x07)

function clause __Decode65816 (0x1D) = execute_READ(0x05, 0x05)

function clause __Decode65816 (0x1E) = execute_RMW(0x05, 0x00)

function clause __Decode65816 (0x1F) = execute_READ(0x0D, 0x05)

function clause __Decode65816 (0x20) = execute_JSR()

function clause __Decode65816 (0x21) = execute_READ(0x07, 0x04)

function clause __Decode65816 (0x22) = execute_JSL()

function clause __Decode65816 (0x23) = execute_READ(0x0E, 0x04)

function clause __Decode65816 (0x24) = execute_READ(0x01, 0x0B)

function clause __Decode65816 (0x25) = execute_READ(0x01, 0x04)

function clause __Decode65816 (0x26) = execute_RMW(0x01, 0x02)

function clause __Decode65816 (0x27) = execute_READ(0x0A, 0x04)

function clause __Decode65816 (0x28) = execute_PULL(0x00)

function clause __Decode65816 (0x29) = execute_READ(0x00, 0x04)

function clause __Decode65816 (0x2A) = execute_ACC(0x02)

function clause __Decode65816 (0x2B) = execute_PULL(0x05)

function clause __Decode65816 (0x2C) = execute_READ(0x04, 0x0B)

function clause __Decode65816 (0x2D) = execute_READ(0x04, 0x04)

function clause __Decode65816 (0x2E) = execute_RMW(0x04, 0x02)

function clause __Decode65816 (0x2F) = execute_READ(0x0C, 0x04)

function clause __Decode65816 (0x30) = execute_BRANCH(0x01)

function clause __Decode65816 (0x31) = execute_READ(0x08, 0x04)

function clause __Decode65816 (0x32) = execute_READ(0x09, 0x04)

function clause __Decode65816 (0x33) = execute_READ(0x0F, 0x04)

function clause __Decode65816 (0x34) = execute_READ(0x02, 0x0B)

function clause __Decode65816 (0x35) = execute_READ(0x02, 0x04)

function clause __Decode65816 (0x36) = execute_RMW(0x02, 0x02)

function clause __Decode65816 (0x37) = execute_READ(0x0B, 0x04)

function clause __Decode65816 (0x38) = execute_IMPLIED(0x12)

function clause __Decode65816 (0x39) = execute_READ(0x06, 0x04)

function clause __Decode65816 (0x3A) = execute_ACC(0x05)

function clause __Decode65816 (0x3B) = execute_IMPLIED(0x0E)

function clause __Decode65816 (0x3C) = execute_READ(0x05, 0x0B)

function clause __Decode65816 (0x3D) = execute_READ(0x05, 0x04)

function clause __Decode65816 (0x3E) = execute_RMW(0x05, 0x02)

function clause __Decode65816 (0x3F) = execute_READ(0x0D, 0x04)

function clause __Decode65816 (0x40) = execute_RTI()

function clause __Decode65816 (0x41) = execute_READ(0x07, 0x03)

function clause __Decode65816 (0x42) = execute_WDM()

function clause __Decode65816 (0x43) = execute_READ(0x0E, 0x03)

function clause __Decode65816 (0x44) = execute_MOVE(false)

function clause __Decode65816 (0x45) = execute_READ(0x01, 0x03)

function clause __Decode65816 (0x46) = execute_RMW(0x01, 0x01)

function clause __Decode65816 (0x47) = execute_READ(0x0A, 0x03)

function clause __Decode65816 (0x48) = execute_PUSH(0x01)

function clause __Decode65816 (0x49) = execute_READ(0x00, 0x03)

function clause __Decode65816 (0x4A) = execute_ACC(0x01)

function clause __Decode65816 (0x4B) = execute_PUSH(0x05)

function clause __Decode65816 (0x4C) = execute_JMP()

function clause __Decode65816 (0x4D) = execute_READ(0x04, 0x03)

function clause __Decode65816 (0x4E) = execute_RMW(0x04, 0x01)

function clause __Decode65816 (0x4F) = execute_READ(0x0C, 0x03)

function clause __Decode65816 (0x50) = execute_BRANCH(0x02)

function clause __Decode65816 (0x51) = execute_READ(0x08, 0x03)

function clause __Decode65816 (0x52) = execute_READ(0x09, 0x03)

function clause __Decode65816 (0x53) = execute_READ(0x0F, 0x03)

function clause __Decode65816 (0x54) = execute_MOVE(true)

function clause __Decode65816 (0x55) = execute_READ(0x02, 0x03)

function clause __Decode65816 (0x56) = execute_RMW(0x02, 0x01)

function clause __Decode65816 (0x57) = execute_READ(0x0B, 0x03)

function clause __Decode65816 (0x58) = execute_IMPLIED(0x13)

function clause __Decode65816 (0x59) = execute_READ(0x06, 0x03)

function clause __Decode65816 (0x5A) = execute_PUSH(0x03)

function clause __Decode65816 (0x5B) = execute_IMPLIED(0x0F)

function clause __Decode65816 (0x5C) = execute_JML()

function clause __Decode65816 (0x5D) = execute_READ(0x05, 0x03)

function clause __Decode65816 (0x5E) = execute_RMW(0x05, 0x01)

function clause __Decode65816 (0x5F) = execute_READ(0x0D, 0x03)

function clause __Decode65816 (0x60) = execute_RTS()

function clause __Decode65816 (0x61) = execute_READ(0x07, 0x06)

function clause __Decode65816 (0x62) = execute_PER()

function clause __Decode65816 (0x63) = execute_READ(0x0E, 0x06)

function clause __Decode65816 (0x64) = execute_WRITE(0x01, 0x03)

function clause __Decode65816 (0x65) = execute_READ(0x01, 0x06)

function clause __Decode65816 (0x66) = execute_RMW(0x01, 0x03)

function clause __Decode65816 (0x67) = execute_READ(0x0A, 0x06)

function clause __Decode65816 (0x68) = execute_PULL(0x01)

function clause __Decode65816 (0x69) = execute_READ(0x00, 0x06)

function clause __Decode65816 (0x6A) = execute_ACC(0x03)

function clause __Decode65816 (0x6B) = execute_RTL()

function clause __Decode65816 (0x6C) = execute_JMP_IND()

function clause __Decode65816 (0x6D) = execute_READ(0x04, 0x06)

function clause __Decode65816 (0x6E) = execute_RMW(0x04, 0x03)

function clause __Decode65816 (0x6F) = execute_READ(0x0C, 0x06)

function clause __Decode65816 (0x70) = execute_BRANCH(0x03)

function clause __Decode65816 (0x71) = execute_READ(0x08, 0x06)

function clause __Decode65816 (0x72) = execute_READ(0x09, 0x06)

function clause __Decode65816 (0x73) = execute_READ(0x0F, 0x06)

function clause __Decode65816 (0x74) = execute_WRITE(0x02, 0x03)

function clause __Decode65816 (0x75) = execute_READ(0x02, 0x06)

function clause __Decode65816 (0x76) = execute_RMW(0x02, 0x03)

function clause __Decode65816 (0x77) = execute_READ(0x0B, 0x06)

function clause __Decode65816 (0x78) = execute_IMPLIED(0x14)

function clause __Decode65816 (0x79) = execute_READ(0x06, 0x06)

function clause __Decode65816 (0x7A) = execute_PULL(0x03)

function clause __Decode65816 (0x7B) = execute_IMPLIED(0x10)

function clause __Decode65816 (0x7C) = execute_JMP_INDX()

function clause __Decode65816 (0x7D) = execute_READ(0x05, 0x06)

function clause __Decode65816 (0x7E) = execute_RMW(0x05, 0x03)

function clause __Decode65816 (0x7F) = execute_READ(0x0D, 0x06)

function clause __Decode65816 (0x80) = execute_BRANCH(0x08)

function clause __Decode65816 (0x81) = execute_WRITE(0x07, 0x00)

function clause __Decode65816 (0x82) = execute_BRL()

function clause __Decode65816 (0x83) = execute_WRITE(0x0E, 0x00)

function clause __Decode65816 (0x84) = execute_WRITE(0x01, 0x02)

function clause __Decode65816 (0x85) = execute_WRITE(0x01, 0x00)

function clause __Decode65816 (0x86) = execute_WRITE(0x01, 0x01)

function clause __Decode65816 (0x87) = execute_WRITE(0x0A, 0x00)

function clause __Decode65816 (0x88) = execute_IMPLIED(0x04)

function clause __Decode65816 (0x89) = execute_READ(0x00, 0x0C)

function clause __Decode65816 (0x8A) = execute_IMPLIED(0x07)

function clause __Decode65816 (0x8B) = execute_PUSH(0x04)

function clause __Decode65816 (0x8C) = execute_WRITE(0x04, 0x02)

function clause __Decode65816 (0x8D) = execute_WRITE(0x04, 0x00)

function clause __Decode65816 (0x8E) = execute_WRITE(0x04, 0x01)

function clause __Decode65816 (0x8F) = execute_WRITE(0x0C, 0x00)

function clause __Decode65816 (0x90) = execute_BRANCH(0x04)

function clause __Decode65816 (0x91) = execute_WRITE(0x08, 0x00)

function clause __Decode65816 (0x92) = execute_WRITE(0x09, 0x00)

function clause __Decode65816 (0x93) = execute_WRITE(0x0F, 0x00)

function clause __Decode65816 (0x94) = execute_WRITE(0x02, 0x02)

function clause __Decode65816 (0x95) = execute_WRITE(0x02, 0x00)

function clause __Decode65816 (0x96) = execute_WRITE(0x03, 0x01)

function clause __Decode65816 (0x97) = execute_WRITE(0x0B, 0x00)

function clause __Decode65816 (0x98) = execute_IMPLIED(0x08)

function clause __Decode65816 (0x99) = execute_WRITE(0x06, 0x00)

function clause __Decode65816 (0x9A) = execute_IMPLIED(0x0C)

function clause __Decode65816 (0x9B) = execute_IMPLIED(0x09)

function clause __Decode65816 (0x9C) = execute_WRITE(0x04, 0x03)

function clause __Decode65816 (0x9D) = execute_WRITE(0x05, 0x00)

function clause __Decode65816 (0x9E) = execute_WRITE(0x05, 0x03)

function clause __Decode65816 (0x9F) = execute_WRITE(0x0D, 0x00)

function clause __Decode65816 (0xA0) = execute_READ(0x00, 0x02)

function clause __Decode65816 (0xA1) = execute_READ(0x07, 0x00)

function clause __Decode65816 (0xA2) = execute_READ(0x00, 0x01)

function clause __Decode65816 (0xA3) = execute_READ(0x0E, 0x00)

function clause __Decode65816 (0xA4) = execute_READ(0x01, 0x02)

function clause __Decode65816 (0xA5) = execute_READ(0x01, 0x00)

function clause __Decode65816 (0xA6) = execute_READ(0x01, 0x01)

function clause __Decode65816 (0xA7) = execute_READ(0x0A, 0x00)

function clause __Decode65816 (0xA8) = execute_IMPLIED(0x06)

function clause __Decode65816 (0xA9) = execute_READ(0x00, 0x00)

function clause __Decode65816 (0xAA) = execute_IMPLIED(0x05)

function clause __Decode65816 (0xAB) = execute_PULL(0x04)

function clause __Decode65816 (0xAC) = execute_READ(0x04, 0x02)

function clause __Decode65816 (0xAD) = execute_READ(0x04, 0x00)

function clause __Decode65816 (0xAE) = execute_READ(0x04, 0x01)

function clause __Decode65816 (0xAF) = execute_READ(0x0C, 0x00)

function clause __Decode65816 (0xB0) = execute_BRANCH(0x05)

function clause __Decode65816 (0xB1) = execute_READ(0x08, 0x00)

function clause __Decode65816 (0xB2) = execute_READ(0x09, 0x00)

function clause __Decode65816 (0xB3) = execute_READ(0x0F, 0x00)

function clause __Decode65816 (0xB4) = execute_READ(0x02, 0x02)

function clause __Decode65816 (0xB5) = execute_READ(0x02, 0x00)

function clause __Decode65816 (0xB6) = execute_READ(0x03, 0x01)

function clause __Decode65816 (0xB7) = execute_READ(0x0B, 0x00)

function clause __Decode65816 (0xB8) = execute_IMPLIED(0x15)

function clause __Decode65816 (0xB9) = execute_READ(0x06, 0x00)

function clause __Decode65816 (0xBA) = execute_IMPLIED(0x0B)

function clause __Decode65816 (0xBB) = execute_IMPLIED(0x0A)

function clause __Decode65816 (0xBC) = execute_READ(0x05, 0x02)

function clause __Decode65816 (0xBD) = execute_READ(0x05, 0x00)

function clause __Decode65816 (0xBE) = execute_READ(0x06, 0x01)

function clause __Decode65816 (0xBF) = execute_READ(0x0D, 0x00)

function clause __Decode65816 (0xC0) = execute_READ(0x00, 0x0A)

function clause __Decode65816 (0xC1) = execute_READ(0x07, 0x08)

function clause __Decode65816 (0xC2) = execute_FLAGS(false)

function clause __Decode65816 (0xC3) = execute_READ(0x0E, 0x08)

function clause __Decode65816 (0xC4) = execute_READ(0x01, 0x0A)

function clause __Decode65816 (0xC5) = execute_READ(0x01, 0x08)

function clause __Decode65816 (0xC6) = execute_RMW(0x01, 0x05)

function clause __Decode65816 (0xC7) = execute_READ(0x0A, 0x08)

function clause __Decode65816 (0xC8) = execute_IMPLIED(0x02)

function clause __Decode65816 (0xC9) = execute_READ(0x00, 0x08)

function clause __Decode65816 (0xCA) = execute_IMPLIED(0x03)

function clause __Decode65816 (0xCB) = execute_WAIT(false)

function clause __Decode65816 (0xCC) = execute_READ(0x04, 0x0A)

function clause __Decode65816 (0xCD) = execute_READ(0x04, 0x08)

function clause __Decode65816 (0xCE) = execute_RMW(0x04, 0x05)

function clause __Decode65816 (0xCF) = execute_READ(0x0C, 0x08)

function clause __Decode65816 (0xD0) = execute_BRANCH(0x06)

function clause __Decode65816 (0xD1) = execute_READ(0x08, 0x08)

function clause __Decode65816 (0xD2) = execute_READ(0x09, 0x08)

function clause __Decode65816 (0xD3) = execute_READ(0x0F, 0x08)

function clause __Decode65816 (0xD4) = execute_PEI()

function clause __Decode65816 (0xD5) = execute_READ(0x02, 0x08)

function clause __Decode65816 (0xD6) = execute_RMW(0x02, 0x05)

function clause __Decode65816 (0xD7) = execute_READ(0x0B, 0x08)

function clause __Decode65816 (0xD8) = execute_IMPLIED(0x16)

function clause __Decode65816 (0xD9) = execute_READ(0x06, 0x08)

function clause __Decode65816 (0xDA) = execute_PUSH(0x02)

function clause __Decode65816 (0xDB) = execute_WAIT(true)

function clause __Decode65816 (0xDC) = execute_JML_IND()

function clause __Decode65816 (0xDD) = execute_READ(0x05, 0x08)

function clause __Decode65816 (0xDE) = execute_RMW(0x05, 0x05)

function clause __Decode65816 (0xDF) = execute_READ(0x0D, 0x08)

function clause __Decode65816 (0xE0) = execute_READ(0x00, 0x09)

function clause __Decode65816 (0xE1) = execute_READ(0x07, 0x07)

function clause __Decode65816 (0xE2) = execute_FLAGS(true)

function clause __Decode65816 (0xE3) = execute_READ(0x0E, 0x07)

function clause __Decode65816 (0xE4) = execute_READ(0x01, 0x09)

function clause __Decode65816 (0xE5) = execute_READ(0x01, 0x07)

function clause __Decode65816 (0xE6) = execute_RMW(0x01, 0x04)

function clause __Decode65816 (0xE7) = execute_READ(0x0A, 0x07)

function clause __Decode65816 (0xE8) = execute_IMPLIED(0x01)

function clause __Decode65816 (0xE9) = execute_READ(0x00, 0x07)

function clause __Decode65816 (0xEA) = execute_IMPLIED(0x00)

function clause __Decode65816 (0xEB) = execute_XBA()

function clause __Decode65816 (0xEC) = execute_READ(0x04, 0x09)

function clause __Decode65816 (0xED) = execute_READ(0x04, 0x07)

function clause __Decode65816 (0xEE) = execute_RMW(0x04, 0x04)

function clause __Decode65816 (0xEF) = execute_READ(0x0C, 0x07)

function clause __Decode65816 (0xF0) = execute_BRANCH(0x07)

function clause __Decode65816 (0xF1) = execute_READ(0x08, 0x07)

function clause __Decode65816 (0xF2) = execute_READ(0x09, 0x07)

function clause __Decode65816 (0xF3) = execute_READ(0x0F, 0x07)

function clause __Decode65816 (0xF4) = execute_PEA()

function clause __Decode65816 (0xF5) = execute_READ(0x02, 0x07)

function clause __Decode65816 (0xF6) = execute_RMW(0x02, 0x04)

function clause __Decode65816 (0xF7) = execute_READ(0x0B, 0x07)

function clause __Decode65816 (0xF8) = execute_IMPLIED(0x17)

function clause __Decode65816 (0xF9) = execute_READ(0x06, 0x07)

function clause __Decode65816 (0xFA) = execute_PULL(0x02)

function clause __Decode65816 (0xFB) = execute_XCE()

function clause __Decode65816 (0xFC) = execute_JSR_INDX()

function clause __Decode65816 (0xFD) = execute_READ(0x05, 0x07)

function clause __Decode65816 (0xFE) = execute_RMW(0x05, 0x04)

function clause __Decode65816 (0xFF) = execute_READ(0x0D, 0x07)

end __Decode65816

/** The interrupt entries the generator makes: 0 IRQ, 1 NMI, 2 ABORT,
   3 RESET. PC is the address the interrupt returns to; the CPU reads the
   opcode there and drops it, then takes an internal cycle. RESET reads
   the stack in place of the three pushes, enters emulation mode with M
   and X set, clears D and DB and puts S in page 1. */

val Entry : (bits(16), bits(16), bool) -> unit

function Entry (vn, ve, reset) = {
    let _ = Rd(PC, 0);
    Idle(PC, 0);
    if reset then {
        FE = 0b1;
        FM = 0b1;
        FX = 0b1;
        X = 0x00 @ X[7 .. 0];
        Y = 0x00 @ Y[7 .. 0];
        D = 0x0000;
        DB = 0x00;
        S = 0x01 @ S[7 .. 0];
        let _ = Rd(0x00 @ S, 0);
        S = 0x01 @ (S[7 .. 0] - 0x01);
        let _ = Rd(0x00 @ S, 0);
        S = 0x01 @ (S[7 .. 0] - 0x01);
        let _ = Rd(0x00 @ S, 0);
        S = 0x01 @ (S[7 .. 0] - 0x01);
        FI = 0b1;
        FD = 0b0;
        let lo = Rd(0x00FFFC, 1);
        let hi = Rd(0x00FFFD, 1);
        BranchTo(0x00 @ hi @ lo, BranchType_JMP)
    } else Interrupt(PC, 0b0, vn, ve)
}

val __65816_Accept : bits(2) -> unit

scattered function __65816_Accept

function clause __65816_Accept (0b00) = Entry(0xFFEE, 0xFFFE, false)

function clause __65816_Accept (0b01) = Entry(0xFFEA, 0xFFFA, false)

function clause __65816_Accept (0b10) = Entry(0xFFE8, 0xFFF8, false)

function clause __65816_Accept (0b11) = Entry(0xFFFC, 0xFFFC, true)

end __65816_Accept

/** One instruction, as the generator runs it: Begin, then the opcode's
   clause. */

val Step : unit -> unit

function Step () = {
    Begin();
    __Decode65816(MemFetch(PC))
}
