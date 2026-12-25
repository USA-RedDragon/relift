/*!
The Intel MCS-48 instruction set (8048, 8049, 8035, 8039): every defined
opcode of the 8048 table and the two interrupt entries (external INT at
0x003, timer at 0x007). Part of relift, MIT licensed; our own work, with
the instruction semantics, flag algorithms, timer prescaler and cycle
counts ported from MAME's BSD-3-Clause MCS-48 core
(src/devices/cpu/mcs48/mcs48.cpp, copyright-holders Dan Boris, Mirko
Buffoni, Aaron Giles, Couriersud; see cpus/mcs48/NOTICE-mame).

State: A, the PSW bits CY AC F0 BS and the stack pointer SP (bits 7, 6,
5, 4 and 2 to 0 of PSW; bit 3 reads as 1), F1, MB (the A11 latch that SEL
MB0 and SEL MB1 set and JMP and CALL apply), IIP (an interrupt is in
progress until RETR), XIE and TIE (external and timer interrupt enables),
the timer T with its prescaler PRE (32 machine cycles per count), TEN and
CEN (timer or event counter running), TF (the flag JTF tests), TOVF (the
pending timer interrupt), T1H (the T1 sample the event counter edge
detector starts from), the port latches P1 and P2, and PC (the address
of the instruction, and in an interrupt entry the address it returns to).

R0 to R7, the stack (two bytes per level from 0x08) and @R0/@R1 are the
internal data RAM, reached through MemRead and MemWrite at its address in
the RAM window (0x1000 plus the address masked to the RAM size, which
RamMask gives at lift time: 64 bytes on the 8048, 128 on the 8049).
Every other access is a bus access at its machine cycle: MOVX at 0x1100
plus the address, MOVP, MOVP3 and JMPP at the program address, the BUS at
0x1200, the port pins P1 and P2 at 0x1201 and 0x1202, PROG at 0x1203, the
T0, T1 and INT pins at 0x1204, 0x1205 and 0x1206 (1 when T0 or T1 is high
or INT is asserted) and the T0 clock output enable at 0x1207. Cycles
gives the instruction's total in machine cycles (15 oscillator clocks).
The timer advances at the start of each instruction, before it runs, as
MAME's core does; the event counter's T1 edges are the per-CPU layer's.
*/

default Order dec

$include <prelude.sail>

register A : bits(8)
register CY : bits(1)
register AC : bits(1)
register F0 : bits(1)
register BS : bits(1)
register SP : bits(3)
register F1 : bits(1)
register MB : bits(1)
register IIP : bits(1)
register XIE : bits(1)
register TIE : bits(1)
register TF : bits(1)
register TOVF : bits(1)
register TEN : bits(1)
register CEN : bits(1)
register PRE : bits(5)
register T : bits(8)
register T1H : bits(8)
register P1 : bits(8)
register P2 : bits(8)
register PC : bits(12)

/** Lift-time value of the model: the address of the next instruction byte. */
register FetchAddr : bits(12)

enum BranchType = {BranchType_JMP, BranchType_CALL, BranchType_RET}

val MemFetch : (bits(12), int) -> bits(8)

val MemRead : (bits(16), int) -> bits(8)

val MemWrite : (bits(16), bits(8), int) -> unit

val RamMask : unit -> bits(8)

val Cycles : int -> unit

val BranchTo : (bits(12), BranchType) -> unit

val ZeroExtend : forall 'n 'm, 'm >= 'n. (bits('n), int('m)) -> bits('m)

function ZeroExtend (x, m) = sail_zero_extend(x, m)

val Bit : bool -> bits(1)

function Bit (b) = if b then 0b1 else 0b0

val Next : bits(12) -> bits(12)

function Next (a) = a[11 .. 11] @ (a[10 .. 0] + 0b00000000001)

val Begin : unit -> unit

function Begin () = {
    let op = MemFetch(PC, 0);
    FetchAddr = Next(PC)
}

val Fetch : int -> bits(8)

function Fetch (k) = {
    let v = MemFetch(FetchAddr, k);
    FetchAddr = Next(FetchAddr);
    v
}

/** The timer: `n` machine cycles into the prescaler, a count every 32;
   an overflow sets TF, and TOVF while the timer interrupt is enabled. */

val Burn : bits(8) -> unit

function Burn (n) = {
    if TEN == 0b1 then {
        let p : bits(8) = ZeroExtend(PRE, 8) + n;
        let s : bits(9) = ZeroExtend(T, 9) + ZeroExtend(p[7 .. 5], 9);
        T = s[7 .. 0];
        PRE = p[4 .. 0];
        if s[8] == bitone then {
            TF = 0b1;
            if TIE == 0b1 then TOVF = 0b1
        }
    }
}

val RamAddr : bits(8) -> bits(16)

function RamAddr (a) = 0x10 @ (a & RamMask())

val RamR : (bits(8), int) -> bits(8)

function RamR (a, k) = MemRead(RamAddr(a), k)

val RamW : (bits(8), bits(8), int) -> unit

function RamW (a, v, k) = MemWrite(RamAddr(a), v, k)

val RegAddr : bits(3) -> bits(8)

function RegAddr (n) = (if BS == 0b1 then 0x18 else 0x00) + ZeroExtend(n, 8)

val RegR : bits(3) -> bits(8)

function RegR (n) = RamR(RegAddr(n), 0)

val RegW : (bits(3), bits(8)) -> unit

function RegW (n, v) = RamW(RegAddr(n), v, 0)

val PortAddr : bits(8) -> bits(16)

function PortAddr (p) = 0x12 @ p

val PswRead : unit -> bits(8)

function PswRead () = CY @ AC @ F0 @ BS @ 0b1 @ SP

val PswHi : unit -> bits(4)

function PswHi () = CY @ AC @ F0 @ BS

/** Pushes the return address `ret` with PSW's high nibble. */

val Push : (bits(12), int) -> unit

function Push (ret, k) = {
    let a : bits(8) = 0x08 + ZeroExtend(SP @ 0b0, 8);
    RamW(a, ret[7 .. 0], k);
    RamW(a + 0x01, PswHi() @ ret[11 .. 8], k);
    SP = SP + 0b001
}

/** Pops a return address, also PSW's high nibble when `psw`. */

val Pull : bool -> unit

function Pull (psw) = {
    let sp : bits(3) = SP - 0b001;
    let a : bits(8) = 0x08 + ZeroExtend(sp @ 0b0, 8);
    let lo = RamR(a, 0);
    let hi = RamR(a + 0x01, 0);
    SP = sp;
    if psw then {
        CY = [hi[7]];
        AC = [hi[6]];
        F0 = [hi[5]];
        BS = [hi[4]]
    };
    let top : bits(1) = if IIP == 0b1 then 0b0 else [hi[3]];
    BranchTo(top @ hi[2 .. 0] @ lo, BranchType_RET)
}

val Add : (bits(8), bits(1)) -> unit

function Add (m, c) = {
    let r : bits(9) = ZeroExtend(A, 9) + ZeroExtend(m, 9) + ZeroExtend(c, 9);
    let h : bits(5) = ZeroExtend(A[3 .. 0], 5) + ZeroExtend(m[3 .. 0], 5) + ZeroExtend(c, 5);
    AC = [h[4]];
    CY = [r[8]];
    A = r[7 .. 0]
}

/** The A operations: 0 ADD 1 ADDC 2 ANL 3 ORL 4 XRL 5 MOV. */

val AluOp : (bits(8), bits(8)) -> unit

function AluOp (op, m) = match op {
    0x00 => Add(m, 0b0),
    0x01 => Add(m, CY),
    0x02 => A = A & m,
    0x03 => A = A | m,
    0x04 => A = xor_vec(A, m),
    _ => A = m
}

/** Operand sources: 0-7 Rn, 8 @R0, 9 @R1, 10 #data. */

val execute_ALU : (bits(8), bits(8)) -> unit

function execute_ALU (op, src) = {
    if src == 0x0A then {
        Burn(0x02);
        AluOp(op, Fetch(1));
        Cycles(2)
    } else if (src == 0x08) | (src == 0x09) then {
        Burn(0x01);
        let p = RegR(if src == 0x08 then 0b000 else 0b001);
        AluOp(op, RamR(p, 0));
        Cycles(1)
    } else {
        Burn(0x01);
        AluOp(op, RegR(src[2 .. 0]));
        Cycles(1)
    }
}

/** Register and RAM destinations: 0 INC 1 DEC 2 MOV dst,A 3 MOV dst,#data
   4 XCH 5 XCHD. `src` as for execute_ALU (0-9). */

val execute_DST : (bits(8), bits(8)) -> unit

function execute_DST (op, src) = {
    let ind = (src == 0x08) | (src == 0x09);
    let n : bits(8) = if op == 0x03 then 0x02 else 0x01;
    Burn(n);
    let addr : bits(8) = if ind then RegR(if src == 0x08 then 0b000 else 0b001) else RegAddr(src[2 .. 0]);
    match op {
        0x00 => RamW(addr, RamR(addr, 0) + 0x01, 0),
        0x01 => RamW(addr, RamR(addr, 0) - 0x01, 0),
        0x02 => RamW(addr, A, 0),
        0x03 => RamW(addr, Fetch(1), 0),
        0x04 => {
            let v = RamR(addr, 0);
            RamW(addr, A, 0);
            A = v
        },
        _ => {
            let v = RamR(addr, 0);
            RamW(addr, v[7 .. 4] @ A[3 .. 0], 0);
            A = A[7 .. 4] @ v[3 .. 0]
        }
    };
    Cycles(unsigned(n))
}

/** Accumulator: 0 CLR 1 CPL 2 INC 3 DEC 4 SWAP 5 RL 6 RLC 7 RR 8 RRC 9 DA
   10 NOP. */

val execute_ACC : bits(8) -> unit

function execute_ACC (op) = {
    Burn(0x01);
    match op {
        0x00 => A = 0x00,
        0x01 => A = not_vec(A),
        0x02 => A = A + 0x01,
        0x03 => A = A - 0x01,
        0x04 => A = A[3 .. 0] @ A[7 .. 4],
        0x05 => A = A[6 .. 0] @ A[7 .. 7],
        0x06 => {
            let c = CY;
            CY = [A[7]];
            A = A[6 .. 0] @ c
        },
        0x07 => A = A[0 .. 0] @ A[7 .. 1],
        0x08 => {
            let c = CY;
            CY = [A[0]];
            A = c @ A[7 .. 1]
        },
        0x09 => {
            let a1 : bits(8) = if (unsigned(A[3 .. 0]) > 9) | (AC == 0b1) then A + 0x06 else A;
            let c1 : bits(1) = if ((unsigned(A[3 .. 0]) > 9) | (AC == 0b1)) & (unsigned(A) > 249) then 0b1 else CY;
            let up = (unsigned(a1[7 .. 4]) > 9) | (c1 == 0b1);
            A = if up then a1 + 0x60 else a1;
            CY = if up then 0b1 else c1
        },
        _ => ()
    };
    Cycles(1)
}

/** Flags and modes: 0 CLR C 1 CPL C 2 CLR F0 3 CPL F0 4 CLR F1 5 CPL F1
   6 SEL RB0 7 SEL RB1 8 SEL MB0 9 SEL MB1 10 EN I 11 DIS I 12 EN TCNTI
   13 DIS TCNTI 14 STRT T 15 STRT CNT 16 STOP TCNT 17 MOV A,T 18 MOV T,A
   19 MOV A,PSW 20 MOV PSW,A 21 ENT0 CLK. */

val execute_MISC : bits(8) -> unit

function execute_MISC (op) = {
    Burn(0x01);
    match op {
        0x00 => CY = 0b0,
        0x01 => CY = not_vec(CY),
        0x02 => F0 = 0b0,
        0x03 => F0 = not_vec(F0),
        0x04 => F1 = 0b0,
        0x05 => F1 = not_vec(F1),
        0x06 => BS = 0b0,
        0x07 => BS = 0b1,
        0x08 => MB = 0b0,
        0x09 => MB = 0b1,
        0x0A => XIE = 0b1,
        0x0B => XIE = 0b0,
        0x0C => TIE = 0b1,
        0x0D => {
            TIE = 0b0;
            TOVF = 0b0
        },
        0x0E => {
            TEN = 0b1;
            CEN = 0b0;
            PRE = 0b00000
        },
        0x0F => {
            let t1 = MemRead(PortAddr(0x05), 0);
            if CEN == 0b0 then T1H = if t1 == 0x00 then 0x00 else 0x01;
            TEN = 0b0;
            CEN = 0b1
        },
        0x10 => {
            TEN = 0b0;
            CEN = 0b0
        },
        0x11 => A = T,
        0x12 => T = A,
        0x13 => A = PswRead(),
        0x14 => {
            CY = [A[7]];
            AC = [A[6]];
            F0 = [A[5]];
            BS = [A[4]];
            SP = A[2 .. 0]
        },
        _ => MemWrite(PortAddr(0x07), 0x01, 0)
    };
    Cycles(1)
}

/** Ports: 0 INS A,BUS 1 IN A,P1 2 IN A,P2 3 OUTL BUS,A 4 OUTL P1,A
   5 OUTL P2,A 6 ORL BUS,#data 7 ORL P1,#data 8 ORL P2,#data 9 ANL BUS,#data
   10 ANL P1,#data 11 ANL P2,#data. */

val execute_PORT : bits(8) -> unit

function execute_PORT (op) = {
    Burn(0x02);
    match op {
        0x00 => A = MemRead(PortAddr(0x00), 1),
        0x01 => A = MemRead(PortAddr(0x01), 1) & P1,
        0x02 => A = MemRead(PortAddr(0x02), 1) & P2,
        0x03 => MemWrite(PortAddr(0x00), A, 1),
        0x04 => {
            P1 = A;
            MemWrite(PortAddr(0x01), A, 1)
        },
        0x05 => {
            P2 = A;
            MemWrite(PortAddr(0x02), A, 1)
        },
        0x06 => {
            let n = Fetch(1);
            MemWrite(PortAddr(0x00), MemRead(PortAddr(0x00), 1) | n, 1)
        },
        0x07 => {
            P1 = P1 | Fetch(1);
            MemWrite(PortAddr(0x01), P1, 1)
        },
        0x08 => {
            P2 = P2 | Fetch(1);
            MemWrite(PortAddr(0x02), P2, 1)
        },
        0x09 => {
            let n = Fetch(1);
            MemWrite(PortAddr(0x00), MemRead(PortAddr(0x00), 1) & n, 1)
        },
        0x0A => {
            P1 = P1 & Fetch(1);
            MemWrite(PortAddr(0x01), P1, 1)
        },
        _ => {
            P2 = P2 & Fetch(1);
            MemWrite(PortAddr(0x02), P2, 1)
        }
    };
    Cycles(2)
}

/** The 8243 expander on P20-P23 and PROG: 0 MOVD A,Pp 1 MOVD Pp,A 2 ORLD
   3 ANLD, `p` 4 to 7. */

val execute_EXP : (bits(2), bits(2)) -> unit

function execute_EXP (op, p) = {
    Burn(0x02);
    P2 = P2[7 .. 4] @ op @ p;
    MemWrite(PortAddr(0x02), P2, 1);
    MemWrite(PortAddr(0x03), 0x00, 1);
    if op == 0b00 then {
        P2 = P2 | 0x0F;
        MemWrite(PortAddr(0x02), P2, 1);
        A = MemRead(PortAddr(0x02), 1) & 0x0F
    } else {
        P2 = P2[7 .. 4] @ A[3 .. 0];
        MemWrite(PortAddr(0x02), P2, 1)
    };
    MemWrite(PortAddr(0x03), 0x01, 1);
    Cycles(2)
}

/** MOVX A,@Ri (`w` 0) and MOVX @Ri,A (`w` 1). */

val execute_MOVX : (bits(1), bits(3)) -> unit

function execute_MOVX (w, r) = {
    Burn(0x02);
    let a = RegR(r);
    if w == 0b0 then A = MemRead(0x11 @ a, 1) else MemWrite(0x11 @ a, A, 1);
    Cycles(2)
}

/** Program memory: 0 MOVP A,@A 1 MOVP3 A,@A 2 JMPP @A. */

val execute_MOVP : bits(8) -> unit

function execute_MOVP (op) = {
    Burn(0x02);
    let page : bits(4) = if op == 0x01 then 0x3 else FetchAddr[11 .. 8];
    let v = MemRead(0x0 @ page @ A, 1);
    if op == 0x02 then BranchTo(FetchAddr[11 .. 8] @ v, BranchType_JMP) else A = v;
    Cycles(2)
}

/** JMP and CALL to `hi` (bits 10 to 8) and the address byte, with A11
   from MB unless an interrupt is in progress. */

val execute_JMP : (bits(3), bool) -> unit

function execute_JMP (hi, call) = {
    Burn(0x02);
    let lo = Fetch(1);
    let a11 : bits(1) = if IIP == 0b1 then 0b0 else MB;
    if call then {
        Push(FetchAddr, 0);
        BranchTo(a11 @ hi @ lo, BranchType_CALL)
    } else BranchTo(a11 @ hi @ lo, BranchType_JMP);
    Cycles(2)
}

/** Conditional jumps within the page of the address byte: 0-7 JBb 8 JC
   9 JNC 10 JZ 11 JNZ 12 JF0 13 JF1 14 JTF 15 JT0 16 JNT0 17 JT1 18 JNT1
   19 JNI 20-27 DJNZ Rn. */

val execute_JCC : bits(8) -> unit

function execute_JCC (op) = {
    Burn(0x02);
    let page = FetchAddr[11 .. 8];
    let off = Fetch(1);
    let c : bool = match op {
        0x08 => CY == 0b1,
        0x09 => CY == 0b0,
        0x0A => A == 0x00,
        0x0B => A != 0x00,
        0x0C => F0 == 0b1,
        0x0D => F1 == 0b1,
        0x0E => {
            let f = TF;
            TF = 0b0;
            f == 0b1
        },
        0x0F => MemRead(PortAddr(0x04), 1) != 0x00,
        0x10 => MemRead(PortAddr(0x04), 1) == 0x00,
        0x11 => MemRead(PortAddr(0x05), 1) != 0x00,
        0x12 => MemRead(PortAddr(0x05), 1) == 0x00,
        0x13 => MemRead(PortAddr(0x06), 1) != 0x00,
        _ => if unsigned(op) >= 20 then {
            let r : bits(3) = (op - 0x14)[2 .. 0];
            let v = RegR(r) - 0x01;
            RegW(r, v);
            v != 0x00
        } else [A[unsigned(op[2 .. 0])]] == 0b1
    };
    if c then BranchTo(page @ off, BranchType_JMP);
    Cycles(2)
}

/** RET (`psw` false) and RETR. */

val execute_RET : bool -> unit

function execute_RET (psw) = {
    Burn(0x02);
    if psw then IIP = 0b0;
    Pull(psw);
    Cycles(2)
}

val __Decode8048 : bits(8) -> unit

scattered function __Decode8048
function clause __Decode8048 (0x00) = execute_ACC(0x0A)

function clause __Decode8048 (0x02) = execute_PORT(0x03)

function clause __Decode8048 (0x03) = execute_ALU(0x00, 0x0A)

function clause __Decode8048 (0x04) = execute_JMP(0b000, false)

function clause __Decode8048 (0x05) = execute_MISC(0x0A)

function clause __Decode8048 (0x07) = execute_ACC(0x03)

function clause __Decode8048 (0x08) = execute_PORT(0x00)

function clause __Decode8048 (0x09) = execute_PORT(0x01)

function clause __Decode8048 (0x0A) = execute_PORT(0x02)

function clause __Decode8048 (0x0C) = execute_EXP(0b00, 0b00)

function clause __Decode8048 (0x0D) = execute_EXP(0b00, 0b01)

function clause __Decode8048 (0x0E) = execute_EXP(0b00, 0b10)

function clause __Decode8048 (0x0F) = execute_EXP(0b00, 0b11)

function clause __Decode8048 (0x10) = execute_DST(0x00, 0x08)

function clause __Decode8048 (0x11) = execute_DST(0x00, 0x09)

function clause __Decode8048 (0x12) = execute_JCC(0x00)

function clause __Decode8048 (0x13) = execute_ALU(0x01, 0x0A)

function clause __Decode8048 (0x14) = execute_JMP(0b000, true)

function clause __Decode8048 (0x15) = execute_MISC(0x0B)

function clause __Decode8048 (0x16) = execute_JCC(0x0E)

function clause __Decode8048 (0x17) = execute_ACC(0x02)

function clause __Decode8048 (0x18) = execute_DST(0x00, 0x00)

function clause __Decode8048 (0x19) = execute_DST(0x00, 0x01)

function clause __Decode8048 (0x1A) = execute_DST(0x00, 0x02)

function clause __Decode8048 (0x1B) = execute_DST(0x00, 0x03)

function clause __Decode8048 (0x1C) = execute_DST(0x00, 0x04)

function clause __Decode8048 (0x1D) = execute_DST(0x00, 0x05)

function clause __Decode8048 (0x1E) = execute_DST(0x00, 0x06)

function clause __Decode8048 (0x1F) = execute_DST(0x00, 0x07)

function clause __Decode8048 (0x20) = execute_DST(0x04, 0x08)

function clause __Decode8048 (0x21) = execute_DST(0x04, 0x09)

function clause __Decode8048 (0x23) = execute_ALU(0x05, 0x0A)

function clause __Decode8048 (0x24) = execute_JMP(0b001, false)

function clause __Decode8048 (0x25) = execute_MISC(0x0C)

function clause __Decode8048 (0x26) = execute_JCC(0x10)

function clause __Decode8048 (0x27) = execute_ACC(0x00)

function clause __Decode8048 (0x28) = execute_DST(0x04, 0x00)

function clause __Decode8048 (0x29) = execute_DST(0x04, 0x01)

function clause __Decode8048 (0x2A) = execute_DST(0x04, 0x02)

function clause __Decode8048 (0x2B) = execute_DST(0x04, 0x03)

function clause __Decode8048 (0x2C) = execute_DST(0x04, 0x04)

function clause __Decode8048 (0x2D) = execute_DST(0x04, 0x05)

function clause __Decode8048 (0x2E) = execute_DST(0x04, 0x06)

function clause __Decode8048 (0x2F) = execute_DST(0x04, 0x07)

function clause __Decode8048 (0x30) = execute_DST(0x05, 0x08)

function clause __Decode8048 (0x31) = execute_DST(0x05, 0x09)

function clause __Decode8048 (0x32) = execute_JCC(0x01)

function clause __Decode8048 (0x34) = execute_JMP(0b001, true)

function clause __Decode8048 (0x35) = execute_MISC(0x0D)

function clause __Decode8048 (0x36) = execute_JCC(0x0F)

function clause __Decode8048 (0x37) = execute_ACC(0x01)

function clause __Decode8048 (0x39) = execute_PORT(0x04)

function clause __Decode8048 (0x3A) = execute_PORT(0x05)

function clause __Decode8048 (0x3C) = execute_EXP(0b01, 0b00)

function clause __Decode8048 (0x3D) = execute_EXP(0b01, 0b01)

function clause __Decode8048 (0x3E) = execute_EXP(0b01, 0b10)

function clause __Decode8048 (0x3F) = execute_EXP(0b01, 0b11)

function clause __Decode8048 (0x40) = execute_ALU(0x03, 0x08)

function clause __Decode8048 (0x41) = execute_ALU(0x03, 0x09)

function clause __Decode8048 (0x42) = execute_MISC(0x11)

function clause __Decode8048 (0x43) = execute_ALU(0x03, 0x0A)

function clause __Decode8048 (0x44) = execute_JMP(0b010, false)

function clause __Decode8048 (0x45) = execute_MISC(0x0F)

function clause __Decode8048 (0x46) = execute_JCC(0x12)

function clause __Decode8048 (0x47) = execute_ACC(0x04)

function clause __Decode8048 (0x48) = execute_ALU(0x03, 0x00)

function clause __Decode8048 (0x49) = execute_ALU(0x03, 0x01)

function clause __Decode8048 (0x4A) = execute_ALU(0x03, 0x02)

function clause __Decode8048 (0x4B) = execute_ALU(0x03, 0x03)

function clause __Decode8048 (0x4C) = execute_ALU(0x03, 0x04)

function clause __Decode8048 (0x4D) = execute_ALU(0x03, 0x05)

function clause __Decode8048 (0x4E) = execute_ALU(0x03, 0x06)

function clause __Decode8048 (0x4F) = execute_ALU(0x03, 0x07)

function clause __Decode8048 (0x50) = execute_ALU(0x02, 0x08)

function clause __Decode8048 (0x51) = execute_ALU(0x02, 0x09)

function clause __Decode8048 (0x52) = execute_JCC(0x02)

function clause __Decode8048 (0x53) = execute_ALU(0x02, 0x0A)

function clause __Decode8048 (0x54) = execute_JMP(0b010, true)

function clause __Decode8048 (0x55) = execute_MISC(0x0E)

function clause __Decode8048 (0x56) = execute_JCC(0x11)

function clause __Decode8048 (0x57) = execute_ACC(0x09)

function clause __Decode8048 (0x58) = execute_ALU(0x02, 0x00)

function clause __Decode8048 (0x59) = execute_ALU(0x02, 0x01)

function clause __Decode8048 (0x5A) = execute_ALU(0x02, 0x02)

function clause __Decode8048 (0x5B) = execute_ALU(0x02, 0x03)

function clause __Decode8048 (0x5C) = execute_ALU(0x02, 0x04)

function clause __Decode8048 (0x5D) = execute_ALU(0x02, 0x05)

function clause __Decode8048 (0x5E) = execute_ALU(0x02, 0x06)

function clause __Decode8048 (0x5F) = execute_ALU(0x02, 0x07)

function clause __Decode8048 (0x60) = execute_ALU(0x00, 0x08)

function clause __Decode8048 (0x61) = execute_ALU(0x00, 0x09)

function clause __Decode8048 (0x62) = execute_MISC(0x12)

function clause __Decode8048 (0x64) = execute_JMP(0b011, false)

function clause __Decode8048 (0x65) = execute_MISC(0x10)

function clause __Decode8048 (0x67) = execute_ACC(0x08)

function clause __Decode8048 (0x68) = execute_ALU(0x00, 0x00)

function clause __Decode8048 (0x69) = execute_ALU(0x00, 0x01)

function clause __Decode8048 (0x6A) = execute_ALU(0x00, 0x02)

function clause __Decode8048 (0x6B) = execute_ALU(0x00, 0x03)

function clause __Decode8048 (0x6C) = execute_ALU(0x00, 0x04)

function clause __Decode8048 (0x6D) = execute_ALU(0x00, 0x05)

function clause __Decode8048 (0x6E) = execute_ALU(0x00, 0x06)

function clause __Decode8048 (0x6F) = execute_ALU(0x00, 0x07)

function clause __Decode8048 (0x70) = execute_ALU(0x01, 0x08)

function clause __Decode8048 (0x71) = execute_ALU(0x01, 0x09)

function clause __Decode8048 (0x72) = execute_JCC(0x03)

function clause __Decode8048 (0x74) = execute_JMP(0b011, true)

function clause __Decode8048 (0x75) = execute_MISC(0x15)

function clause __Decode8048 (0x76) = execute_JCC(0x0D)

function clause __Decode8048 (0x77) = execute_ACC(0x07)

function clause __Decode8048 (0x78) = execute_ALU(0x01, 0x00)

function clause __Decode8048 (0x79) = execute_ALU(0x01, 0x01)

function clause __Decode8048 (0x7A) = execute_ALU(0x01, 0x02)

function clause __Decode8048 (0x7B) = execute_ALU(0x01, 0x03)

function clause __Decode8048 (0x7C) = execute_ALU(0x01, 0x04)

function clause __Decode8048 (0x7D) = execute_ALU(0x01, 0x05)

function clause __Decode8048 (0x7E) = execute_ALU(0x01, 0x06)

function clause __Decode8048 (0x7F) = execute_ALU(0x01, 0x07)

function clause __Decode8048 (0x80) = execute_MOVX(0b0, 0b000)

function clause __Decode8048 (0x81) = execute_MOVX(0b0, 0b001)

function clause __Decode8048 (0x83) = execute_RET(false)

function clause __Decode8048 (0x84) = execute_JMP(0b100, false)

function clause __Decode8048 (0x85) = execute_MISC(0x02)

function clause __Decode8048 (0x86) = execute_JCC(0x13)

function clause __Decode8048 (0x88) = execute_PORT(0x06)

function clause __Decode8048 (0x89) = execute_PORT(0x07)

function clause __Decode8048 (0x8A) = execute_PORT(0x08)

function clause __Decode8048 (0x8C) = execute_EXP(0b10, 0b00)

function clause __Decode8048 (0x8D) = execute_EXP(0b10, 0b01)

function clause __Decode8048 (0x8E) = execute_EXP(0b10, 0b10)

function clause __Decode8048 (0x8F) = execute_EXP(0b10, 0b11)

function clause __Decode8048 (0x90) = execute_MOVX(0b1, 0b000)

function clause __Decode8048 (0x91) = execute_MOVX(0b1, 0b001)

function clause __Decode8048 (0x92) = execute_JCC(0x04)

function clause __Decode8048 (0x93) = execute_RET(true)

function clause __Decode8048 (0x94) = execute_JMP(0b100, true)

function clause __Decode8048 (0x95) = execute_MISC(0x03)

function clause __Decode8048 (0x96) = execute_JCC(0x0B)

function clause __Decode8048 (0x97) = execute_MISC(0x00)

function clause __Decode8048 (0x98) = execute_PORT(0x09)

function clause __Decode8048 (0x99) = execute_PORT(0x0A)

function clause __Decode8048 (0x9A) = execute_PORT(0x0B)

function clause __Decode8048 (0x9C) = execute_EXP(0b11, 0b00)

function clause __Decode8048 (0x9D) = execute_EXP(0b11, 0b01)

function clause __Decode8048 (0x9E) = execute_EXP(0b11, 0b10)

function clause __Decode8048 (0x9F) = execute_EXP(0b11, 0b11)

function clause __Decode8048 (0xA0) = execute_DST(0x02, 0x08)

function clause __Decode8048 (0xA1) = execute_DST(0x02, 0x09)

function clause __Decode8048 (0xA3) = execute_MOVP(0x00)

function clause __Decode8048 (0xA4) = execute_JMP(0b101, false)

function clause __Decode8048 (0xA5) = execute_MISC(0x04)

function clause __Decode8048 (0xA7) = execute_MISC(0x01)

function clause __Decode8048 (0xA8) = execute_DST(0x02, 0x00)

function clause __Decode8048 (0xA9) = execute_DST(0x02, 0x01)

function clause __Decode8048 (0xAA) = execute_DST(0x02, 0x02)

function clause __Decode8048 (0xAB) = execute_DST(0x02, 0x03)

function clause __Decode8048 (0xAC) = execute_DST(0x02, 0x04)

function clause __Decode8048 (0xAD) = execute_DST(0x02, 0x05)

function clause __Decode8048 (0xAE) = execute_DST(0x02, 0x06)

function clause __Decode8048 (0xAF) = execute_DST(0x02, 0x07)

function clause __Decode8048 (0xB0) = execute_DST(0x03, 0x08)

function clause __Decode8048 (0xB1) = execute_DST(0x03, 0x09)

function clause __Decode8048 (0xB2) = execute_JCC(0x05)

function clause __Decode8048 (0xB3) = execute_MOVP(0x02)

function clause __Decode8048 (0xB4) = execute_JMP(0b101, true)

function clause __Decode8048 (0xB5) = execute_MISC(0x05)

function clause __Decode8048 (0xB6) = execute_JCC(0x0C)

function clause __Decode8048 (0xB8) = execute_DST(0x03, 0x00)

function clause __Decode8048 (0xB9) = execute_DST(0x03, 0x01)

function clause __Decode8048 (0xBA) = execute_DST(0x03, 0x02)

function clause __Decode8048 (0xBB) = execute_DST(0x03, 0x03)

function clause __Decode8048 (0xBC) = execute_DST(0x03, 0x04)

function clause __Decode8048 (0xBD) = execute_DST(0x03, 0x05)

function clause __Decode8048 (0xBE) = execute_DST(0x03, 0x06)

function clause __Decode8048 (0xBF) = execute_DST(0x03, 0x07)

function clause __Decode8048 (0xC4) = execute_JMP(0b110, false)

function clause __Decode8048 (0xC5) = execute_MISC(0x06)

function clause __Decode8048 (0xC6) = execute_JCC(0x0A)

function clause __Decode8048 (0xC7) = execute_MISC(0x13)

function clause __Decode8048 (0xC8) = execute_DST(0x01, 0x00)

function clause __Decode8048 (0xC9) = execute_DST(0x01, 0x01)

function clause __Decode8048 (0xCA) = execute_DST(0x01, 0x02)

function clause __Decode8048 (0xCB) = execute_DST(0x01, 0x03)

function clause __Decode8048 (0xCC) = execute_DST(0x01, 0x04)

function clause __Decode8048 (0xCD) = execute_DST(0x01, 0x05)

function clause __Decode8048 (0xCE) = execute_DST(0x01, 0x06)

function clause __Decode8048 (0xCF) = execute_DST(0x01, 0x07)

function clause __Decode8048 (0xD0) = execute_ALU(0x04, 0x08)

function clause __Decode8048 (0xD1) = execute_ALU(0x04, 0x09)

function clause __Decode8048 (0xD2) = execute_JCC(0x06)

function clause __Decode8048 (0xD3) = execute_ALU(0x04, 0x0A)

function clause __Decode8048 (0xD4) = execute_JMP(0b110, true)

function clause __Decode8048 (0xD5) = execute_MISC(0x07)

function clause __Decode8048 (0xD7) = execute_MISC(0x14)

function clause __Decode8048 (0xD8) = execute_ALU(0x04, 0x00)

function clause __Decode8048 (0xD9) = execute_ALU(0x04, 0x01)

function clause __Decode8048 (0xDA) = execute_ALU(0x04, 0x02)

function clause __Decode8048 (0xDB) = execute_ALU(0x04, 0x03)

function clause __Decode8048 (0xDC) = execute_ALU(0x04, 0x04)

function clause __Decode8048 (0xDD) = execute_ALU(0x04, 0x05)

function clause __Decode8048 (0xDE) = execute_ALU(0x04, 0x06)

function clause __Decode8048 (0xDF) = execute_ALU(0x04, 0x07)

function clause __Decode8048 (0xE3) = execute_MOVP(0x01)

function clause __Decode8048 (0xE4) = execute_JMP(0b111, false)

function clause __Decode8048 (0xE5) = execute_MISC(0x08)

function clause __Decode8048 (0xE6) = execute_JCC(0x09)

function clause __Decode8048 (0xE7) = execute_ACC(0x05)

function clause __Decode8048 (0xE8) = execute_JCC(0x14)

function clause __Decode8048 (0xE9) = execute_JCC(0x15)

function clause __Decode8048 (0xEA) = execute_JCC(0x16)

function clause __Decode8048 (0xEB) = execute_JCC(0x17)

function clause __Decode8048 (0xEC) = execute_JCC(0x18)

function clause __Decode8048 (0xED) = execute_JCC(0x19)

function clause __Decode8048 (0xEE) = execute_JCC(0x1A)

function clause __Decode8048 (0xEF) = execute_JCC(0x1B)

function clause __Decode8048 (0xF0) = execute_ALU(0x05, 0x08)

function clause __Decode8048 (0xF1) = execute_ALU(0x05, 0x09)

function clause __Decode8048 (0xF2) = execute_JCC(0x07)

function clause __Decode8048 (0xF4) = execute_JMP(0b111, true)

function clause __Decode8048 (0xF5) = execute_MISC(0x09)

function clause __Decode8048 (0xF6) = execute_JCC(0x08)

function clause __Decode8048 (0xF7) = execute_ACC(0x06)

function clause __Decode8048 (0xF8) = execute_ALU(0x05, 0x00)

function clause __Decode8048 (0xF9) = execute_ALU(0x05, 0x01)

function clause __Decode8048 (0xFA) = execute_ALU(0x05, 0x02)

function clause __Decode8048 (0xFB) = execute_ALU(0x05, 0x03)

function clause __Decode8048 (0xFC) = execute_ALU(0x05, 0x04)

function clause __Decode8048 (0xFD) = execute_ALU(0x05, 0x05)

function clause __Decode8048 (0xFE) = execute_ALU(0x05, 0x06)

function clause __Decode8048 (0xFF) = execute_ALU(0x05, 0x07)

end __Decode8048


/** The interrupt entries the generator makes: 0 external (INT, to 0x003),
   1 timer (to 0x007, clearing the pending overflow). PC is the address
   the interrupt returns to. */

val Entry : (bits(12), bool) -> unit

function Entry (vec, timer) = {
    Burn(0x02);
    IIP = 0b1;
    Push(PC, 0);
    if timer then TOVF = 0b0;
    BranchTo(vec, BranchType_CALL);
    Cycles(2)
}

val __8048_Accept : bits(2) -> unit

scattered function __8048_Accept

function clause __8048_Accept (0b00) = Entry(0x003, false)

function clause __8048_Accept (0b01) = Entry(0x007, true)

end __8048_Accept

/** One instruction, as the generator runs it: Begin, then the opcode's
   clause. */

val Step : unit -> unit

function Step () = {
    Begin();
    __Decode8048(MemFetch(PC, 0))
}
