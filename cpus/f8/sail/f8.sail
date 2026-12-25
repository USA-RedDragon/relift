/*!
The Fairchild F8 instruction set: the 3850 CPU with the program and data
counters of a 3851 PSU or 3853 SMI. Every defined opcode of the 3850
table and the vectored interrupt entry of the 3853. Part of relift, MIT
licensed; our own work, with the instruction semantics, the status
algorithms (binary and decimal add) and the ROMC cycle sequence of each
instruction ported from MAME's BSD-3-Clause F8 core
(src/devices/cpu/f8/f8.cpp, copyright-holder Juergen Buchmueller; see
cpus/f8/NOTICE-mame).

State: A, the status bits of W (WS sign, set when bit 7 of the result is
0; WC carry; WZ zero; WO overflow; ICB interrupt control), IS (the 6-bit
scratchpad pointer ISAR), PC1 (the stack register), DC0 and DC1 (the data
counters) and PC (the address of the instruction, PC0 as the instruction
starts; in an interrupt entry the address it returns to). The 64-byte
scratchpad is reached through MemRead and MemWrite at 0x10000 plus the
register number; J is r9, H r10 and r11, K r12 and r13, Q r14 and r15.
Memory through DC0 is at its 16-bit address, the I/O ports at 0x10100
plus the port number (0 and 1 the CPU's own, 4 and up those of the PSU or
SMI), and the interrupting device's vector at 0x10200 (low byte) and
0x10201 (high byte). Every access is placed at its clock: a short ROMC
cycle is 4 clocks and a long one 6.

An instruction's clocks are its own ROMC cycles plus the fetch of the next
opcode that ends it (long after DS, short otherwise), as MAME counts them;
the opcode's own fetch is at clock 0. Interrupts are taken only after an
instruction that is not privileged (PK, EI, POP, LR W,J, OUT, PI, JMP and
OUTS 4 to 15); the per-CPU layer decides that from the opcode.
*/

default Order dec

$include <prelude.sail>

register A : bits(8)
register WS : bits(1)
register WC : bits(1)
register WZ : bits(1)
register WO : bits(1)
register ICB : bits(1)
register IS : bits(6)
register PC1 : bits(16)
register DC0 : bits(16)
register DC1 : bits(16)
register PC : bits(16)

/** Lift-time value of the model: the address of the next instruction byte. */
register FetchAddr : bits(16)

enum BranchType = {BranchType_JMP, BranchType_CALL, BranchType_RET}

val MemFetch : (bits(16), int) -> bits(8)

val MemRead : (bits(32), int) -> bits(8)

val MemWrite : (bits(32), bits(8), int) -> unit

val Cycles : int -> unit

val BranchTo : (bits(16), BranchType) -> unit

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

val RegR : (bits(6), int) -> bits(8)

function RegR (r, k) = MemRead(0x000100 @ 0b00 @ r, k)

val RegW : (bits(6), bits(8), int) -> unit

function RegW (r, v, k) = MemWrite(0x000100 @ 0b00 @ r, v, k)

val MemR : int -> bits(8)

function MemR (k) = {
    let v = MemRead(0x0000 @ DC0, k);
    DC0 = DC0 + 0x0001;
    v
}

val PortAddr : bits(8) -> bits(32)

function PortAddr (p) = 0x000101 @ p

/** The scratchpad register of operand `r`: 0 to 11 directly, 12 at IS,
   13 at IS then IS's low octal digit incremented, 14 decremented. */

val Sreg : bits(4) -> bits(6)

function Sreg (r) = if unsigned(r) < 12 then 0b00 @ r else IS

val Step_IS : bits(4) -> unit

function Step_IS (r) = {
    if r == 0xD then IS = IS[5 .. 3] @ (IS[2 .. 0] + 0b001)
    else if r == 0xE then IS = IS[5 .. 3] @ (IS[2 .. 0] - 0b001)
}

val ClrF : unit -> unit

function ClrF () = {
    WO = 0b0;
    WZ = 0b0;
    WC = 0b0;
    WS = 0b0
}

val SetSZ : bits(8) -> unit

function SetSZ (n) = {
    if n == 0x00 then WZ = 0b1;
    if n[7] == bitzero then WS = 0b1
}

val AddF : (bits(8), bits(8), bits(1)) -> bits(8)

function AddF (n, m, c) = {
    let r : bits(9) = ZeroExtend(n, 9) + ZeroExtend(m, 9) + ZeroExtend(c, 9);
    if r[8] == bitone then WC = 0b1;
    let v : bits(9) = xor_vec(ZeroExtend(n, 9), r) & xor_vec(ZeroExtend(m, 9), r);
    if v[7] == bitone then WO = 0b1;
    r[7 .. 0]
}

/** Decimal add (ASD, AMD) of an augend already biased by 0x66. */

val AddDec : (bits(8), bits(8)) -> bits(8)

function AddDec (a, b) = {
    let s : bits(9) = ZeroExtend(a, 9) + ZeroExtend(b, 9);
    let tmp = s[7 .. 0];
    let c = s[8] == bitone;
    let h : bits(5) = ZeroExtend(a[3 .. 0], 5) + ZeroExtend(b[3 .. 0], 5);
    let ic = h[4] == bitone;
    ClrF();
    let r = AddF(a, b, 0b0);
    SetSZ(tmp);
    let hi : bits(4) = if c then tmp[7 .. 4] else tmp[7 .. 4] + 0xA;
    let lo : bits(4) = if ic then tmp[3 .. 0] else tmp[3 .. 0] + 0xA;
    hi @ lo
}

/** The status word W. */

val W : unit -> bits(8)

function W () = 0b000 @ ICB @ WO @ WZ @ WC @ WS

val SetW : bits(8) -> unit

function SetW (w) = {
    ICB = [w[4]];
    WO = [w[3]];
    WZ = [w[2]];
    WC = [w[1]];
    WS = [w[0]]
}

/** The accumulator group: LR A,KU KL QU QL, LR KU KL QU QL,A. */

val execute_LRK : bits(8) -> unit

function execute_LRK (op) = {
    let r : bits(6) = 0b0011 @ op[1 .. 0];
    if op[2] == bitzero then A = RegR(r, 0) else RegW(r, A, 0);
    Cycles(4)
}

/** The register pairs: 0 LR K,P 1 LR P,K 2 LR Q,DC 3 LR DC,Q 4 LR DC,H
   5 LR H,DC. */

val execute_PAIR : bits(8) -> unit

function execute_PAIR (op) = {
    match op {
        0x00 => {
            RegW(0b001100, PC1[15 .. 8], 6);
            RegW(0b001101, PC1[7 .. 0], 12)
        },
        0x01 => {
            let hi = RegR(0b001100, 0);
            let lo = RegR(0b001101, 6);
            PC1 = hi @ lo
        },
        0x02 => {
            RegW(0b001110, DC0[15 .. 8], 6);
            RegW(0b001111, DC0[7 .. 0], 12)
        },
        0x03 => {
            let hi = RegR(0b001110, 0);
            let lo = RegR(0b001111, 6);
            DC0 = hi @ lo
        },
        0x04 => {
            let hi = RegR(0b001010, 0);
            let lo = RegR(0b001011, 6);
            DC0 = hi @ lo
        },
        _ => {
            RegW(0b001010, DC0[15 .. 8], 6);
            RegW(0b001011, DC0[7 .. 0], 12)
        }
    };
    Cycles(16)
}

/** Shifts and the one-operand accumulator operations: 0 SR 1 1 SL 1
   2 SR 4 3 SL 4 4 COM 5 LNK 6 INC. */

val execute_ACC : bits(8) -> unit

function execute_ACC (op) = {
    match op {
        0x00 => A = 0b0 @ A[7 .. 1],
        0x01 => A = A[6 .. 0] @ 0b0,
        0x02 => A = 0x0 @ A[7 .. 4],
        0x03 => A = A[3 .. 0] @ 0x0,
        0x04 => A = not_vec(A),
        0x05 => {
            let c = WC;
            ClrF();
            if c == 0b1 then A = AddF(A, 0x01, 0b0)
        },
        _ => ()
    };
    if op != 0x05 then ClrF();
    if op == 0x06 then A = AddF(A, 0x01, 0b0);
    SetSZ(A);
    Cycles(4)
}

/** The ALU on a byte `m`: 0 LR 1 NS 2 OS 3 XS 4 AS 5 CS (compare, A
   unchanged) 6 ASD. */

val Alu : (bits(8), bits(8)) -> unit

function Alu (op, m) = match op {
    0x00 => A = m,
    0x01 => {
        ClrF();
        A = A & m;
        SetSZ(A)
    },
    0x02 => {
        ClrF();
        A = A | m;
        SetSZ(A)
    },
    0x03 => {
        ClrF();
        A = xor_vec(A, m);
        SetSZ(A)
    },
    0x04 => {
        ClrF();
        A = AddF(A, m, 0b0);
        SetSZ(A)
    },
    0x05 => {
        ClrF();
        SetSZ(AddF(not_vec(A), m, 0b1))
    },
    _ => A = AddDec(A, m)
}

/** The immediates LI NI OI XI AI CI. */

val execute_IMM : bits(8) -> unit

function execute_IMM (op) = {
    Alu(op, Fetch(0));
    Cycles(10)
}

/** Memory through DC0: AM AMD NM OM XM CM and LM. */

val execute_MEM : bits(8) -> unit

function execute_MEM (op) = {
    Alu(op, MemR(0));
    Cycles(10)
}

/** The scratchpad operations on operand `r` (`Sreg`): 0 LR A,r 1 LR r,A
   2 DS 3 AS 4 ASD 5 XS 6 NS. */

val execute_SCR : (bits(8), bits(4)) -> unit

function execute_SCR (op, r) = {
    let n = Sreg(r);
    match op {
        0x00 => A = RegR(n, 0),
        0x01 => RegW(n, A, 0),
        0x02 => {
            ClrF();
            let d = AddF(RegR(n, 0), 0xFF, 0b0);
            RegW(n, d, 0);
            SetSZ(d)
        },
        0x03 => Alu(0x04, RegR(n, 0)),
        0x04 => Alu(0x06, RegR(n, 4)),
        0x05 => Alu(0x03, RegR(n, 0)),
        _ => Alu(0x01, RegR(n, 0))
    };
    Step_IS(r);
    Cycles(if op == 0x02 then 6 else if op == 0x04 then 8 else 4)
}

/** A relative branch taken when `c`, the displacement fetched at clock
   `k`; `t` and `n` the clocks taken and not. */

val Rel : (bool, int, int, int) -> unit

function Rel (c, k, t, n) = {
    let d = Fetch(k);
    let dest : bits(16) = PC + 0x0001 + SignExtend(d, 16);
    if c then {
        BranchTo(dest, BranchType_JMP);
        Cycles(t)
    } else Cycles(n)
}

/** BT `e`: branch when a bit of `e` (S C Z) is set in W. */

val execute_BT : bits(3) -> unit

function execute_BT (e) = {
    let w = W();
    Rel((w[2 .. 0] & e) != 0b000, 4, 14, 12)
}

/** BF `t`: branch when no bit of `t` (S C Z O) is set in W. */

val execute_BF : bits(4) -> unit

function execute_BF (t) = {
    let w = W();
    Rel((w[3 .. 0] & t) == 0x0, 4, 14, 12)
}

/** INS (`out` false) and OUTS on port `p`, short for ports 0 and 1. */

val execute_PORTS : (bits(4), bool) -> unit

function execute_PORTS (p, out) = {
    let k = if unsigned(p) < 2 then 4 else 6;
    let a = PortAddr(0x0 @ p);
    if out then MemWrite(a, A, k) else {
        ClrF();
        A = MemRead(a, k);
        SetSZ(A)
    };
    Cycles(if unsigned(p) < 2 then 8 else 16)
}

/** The rest: 0 LR A,IS 1 LR IS,A 2 PK 3 LR P0,Q 4 LM 5 ST 6 DI 7 EI 8 POP
   9 LR W,J 10 LR J,W 11 IN 12 OUT 13 PI 14 JMP 15 DCI 16 NOP 17 XDC
   18 ADC 19 BR7. */

val execute_MISC : bits(8) -> unit

function execute_MISC (op) = match op {
    0x00 => {
        A = 0b00 @ IS;
        Cycles(4)
    },
    0x01 => {
        IS = A[5 .. 0];
        Cycles(4)
    },
    0x02 => {
        let lo = RegR(0b001101, 0);
        let hi = RegR(0b001100, 6);
        PC1 = PC + 0x0001;
        BranchTo(hi @ lo, BranchType_CALL);
        Cycles(16)
    },
    0x03 => {
        let lo = RegR(0b001111, 0);
        let hi = RegR(0b001110, 6);
        BranchTo(hi @ lo, BranchType_JMP);
        Cycles(16)
    },
    0x04 => {
        A = MemR(0);
        Cycles(10)
    },
    0x05 => {
        MemWrite(0x0000 @ DC0, A, 0);
        DC0 = DC0 + 0x0001;
        Cycles(10)
    },
    0x06 => {
        ICB = 0b0;
        Cycles(8)
    },
    0x07 => {
        ICB = 0b1;
        Cycles(8)
    },
    0x08 => {
        BranchTo(PC1, BranchType_RET);
        Cycles(8)
    },
    0x09 => {
        SetW(RegR(0b001001, 4));
        Cycles(8)
    },
    0x0A => {
        RegW(0b001001, W(), 0);
        Cycles(4)
    },
    0x0B => {
        let p = Fetch(0);
        ClrF();
        A = MemRead(PortAddr(p), 6);
        SetSZ(A);
        Cycles(16)
    },
    0x0C => {
        let p = Fetch(0);
        MemWrite(PortAddr(p), A, 6);
        Cycles(16)
    },
    0x0D => {
        let hi = Fetch(0);
        A = hi;
        PC1 = PC + 0x0003;
        let lo = Fetch(10);
        BranchTo(hi @ lo, BranchType_CALL);
        Cycles(26)
    },
    0x0E => {
        let hi = Fetch(0);
        A = hi;
        let lo = Fetch(6);
        BranchTo(hi @ lo, BranchType_JMP);
        Cycles(22)
    },
    0x0F => {
        let hi = MemFetch(PC + 0x0001, 0);
        let x = MemFetch(PC + 0x0001, 6);
        let lo = MemFetch(PC + 0x0002, 10);
        let y = MemFetch(PC + 0x0002, 16);
        FetchAddr = PC + 0x0003;
        DC0 = hi @ lo;
        Cycles(24)
    },
    0x10 => Cycles(4),
    0x11 => {
        let t = DC0;
        DC0 = DC1;
        DC1 = t;
        Cycles(8)
    },
    0x12 => {
        DC0 = DC0 + SignExtend(A, 16);
        Cycles(10)
    },
    _ => Rel(IS[2 .. 0] != 0b111, 0, 10, 8)
}

/** LISU (`up`) and LISL: load one octal digit of IS. */

val execute_LIS : (bits(3), bool) -> unit

function execute_LIS (e, up) = {
    if up then IS = e @ IS[2 .. 0] else IS = IS[5 .. 3] @ e;
    Cycles(4)
}

/** LIS: load a 4-bit immediate into A. */

val execute_LI4 : bits(4) -> unit

function execute_LI4 (i) = {
    A = 0x0 @ i;
    Cycles(4)
}

val __DecodeF8 : bits(8) -> unit

scattered function __DecodeF8

function clause __DecodeF8 (0x00) = execute_LRK(0x00)

function clause __DecodeF8 (0x01) = execute_LRK(0x01)

function clause __DecodeF8 (0x02) = execute_LRK(0x02)

function clause __DecodeF8 (0x03) = execute_LRK(0x03)

function clause __DecodeF8 (0x04) = execute_LRK(0x04)

function clause __DecodeF8 (0x05) = execute_LRK(0x05)

function clause __DecodeF8 (0x06) = execute_LRK(0x06)

function clause __DecodeF8 (0x07) = execute_LRK(0x07)

function clause __DecodeF8 (0x08) = execute_PAIR(0x00)

function clause __DecodeF8 (0x09) = execute_PAIR(0x01)

function clause __DecodeF8 (0x0A) = execute_MISC(0x00)

function clause __DecodeF8 (0x0B) = execute_MISC(0x01)

function clause __DecodeF8 (0x0C) = execute_MISC(0x02)

function clause __DecodeF8 (0x0D) = execute_MISC(0x03)

function clause __DecodeF8 (0x0E) = execute_PAIR(0x02)

function clause __DecodeF8 (0x0F) = execute_PAIR(0x03)

function clause __DecodeF8 (0x10) = execute_PAIR(0x04)

function clause __DecodeF8 (0x11) = execute_PAIR(0x05)

function clause __DecodeF8 (0x12) = execute_ACC(0x00)

function clause __DecodeF8 (0x13) = execute_ACC(0x01)

function clause __DecodeF8 (0x14) = execute_ACC(0x02)

function clause __DecodeF8 (0x15) = execute_ACC(0x03)

function clause __DecodeF8 (0x16) = execute_MEM(0x00)

function clause __DecodeF8 (0x17) = execute_MISC(0x05)

function clause __DecodeF8 (0x18) = execute_ACC(0x04)

function clause __DecodeF8 (0x19) = execute_ACC(0x05)

function clause __DecodeF8 (0x1A) = execute_MISC(0x06)

function clause __DecodeF8 (0x1B) = execute_MISC(0x07)

function clause __DecodeF8 (0x1C) = execute_MISC(0x08)

function clause __DecodeF8 (0x1D) = execute_MISC(0x09)

function clause __DecodeF8 (0x1E) = execute_MISC(0x0A)

function clause __DecodeF8 (0x1F) = execute_ACC(0x06)

function clause __DecodeF8 (0x20) = execute_IMM(0x00)

function clause __DecodeF8 (0x21) = execute_IMM(0x01)

function clause __DecodeF8 (0x22) = execute_IMM(0x02)

function clause __DecodeF8 (0x23) = execute_IMM(0x03)

function clause __DecodeF8 (0x24) = execute_IMM(0x04)

function clause __DecodeF8 (0x25) = execute_IMM(0x05)

function clause __DecodeF8 (0x26) = execute_MISC(0x0B)

function clause __DecodeF8 (0x27) = execute_MISC(0x0C)

function clause __DecodeF8 (0x28) = execute_MISC(0x0D)

function clause __DecodeF8 (0x29) = execute_MISC(0x0E)

function clause __DecodeF8 (0x2A) = execute_MISC(0x0F)

function clause __DecodeF8 (0x2B) = execute_MISC(0x10)

function clause __DecodeF8 (0x2C) = execute_MISC(0x11)

function clause __DecodeF8 (0x30) = execute_SCR(0x02, 0x0)

function clause __DecodeF8 (0x31) = execute_SCR(0x02, 0x1)

function clause __DecodeF8 (0x32) = execute_SCR(0x02, 0x2)

function clause __DecodeF8 (0x33) = execute_SCR(0x02, 0x3)

function clause __DecodeF8 (0x34) = execute_SCR(0x02, 0x4)

function clause __DecodeF8 (0x35) = execute_SCR(0x02, 0x5)

function clause __DecodeF8 (0x36) = execute_SCR(0x02, 0x6)

function clause __DecodeF8 (0x37) = execute_SCR(0x02, 0x7)

function clause __DecodeF8 (0x38) = execute_SCR(0x02, 0x8)

function clause __DecodeF8 (0x39) = execute_SCR(0x02, 0x9)

function clause __DecodeF8 (0x3A) = execute_SCR(0x02, 0xA)

function clause __DecodeF8 (0x3B) = execute_SCR(0x02, 0xB)

function clause __DecodeF8 (0x3C) = execute_SCR(0x02, 0xC)

function clause __DecodeF8 (0x3D) = execute_SCR(0x02, 0xD)

function clause __DecodeF8 (0x3E) = execute_SCR(0x02, 0xE)

function clause __DecodeF8 (0x40) = execute_SCR(0x00, 0x0)

function clause __DecodeF8 (0x41) = execute_SCR(0x00, 0x1)

function clause __DecodeF8 (0x42) = execute_SCR(0x00, 0x2)

function clause __DecodeF8 (0x43) = execute_SCR(0x00, 0x3)

function clause __DecodeF8 (0x44) = execute_SCR(0x00, 0x4)

function clause __DecodeF8 (0x45) = execute_SCR(0x00, 0x5)

function clause __DecodeF8 (0x46) = execute_SCR(0x00, 0x6)

function clause __DecodeF8 (0x47) = execute_SCR(0x00, 0x7)

function clause __DecodeF8 (0x48) = execute_SCR(0x00, 0x8)

function clause __DecodeF8 (0x49) = execute_SCR(0x00, 0x9)

function clause __DecodeF8 (0x4A) = execute_SCR(0x00, 0xA)

function clause __DecodeF8 (0x4B) = execute_SCR(0x00, 0xB)

function clause __DecodeF8 (0x4C) = execute_SCR(0x00, 0xC)

function clause __DecodeF8 (0x4D) = execute_SCR(0x00, 0xD)

function clause __DecodeF8 (0x4E) = execute_SCR(0x00, 0xE)

function clause __DecodeF8 (0x50) = execute_SCR(0x01, 0x0)

function clause __DecodeF8 (0x51) = execute_SCR(0x01, 0x1)

function clause __DecodeF8 (0x52) = execute_SCR(0x01, 0x2)

function clause __DecodeF8 (0x53) = execute_SCR(0x01, 0x3)

function clause __DecodeF8 (0x54) = execute_SCR(0x01, 0x4)

function clause __DecodeF8 (0x55) = execute_SCR(0x01, 0x5)

function clause __DecodeF8 (0x56) = execute_SCR(0x01, 0x6)

function clause __DecodeF8 (0x57) = execute_SCR(0x01, 0x7)

function clause __DecodeF8 (0x58) = execute_SCR(0x01, 0x8)

function clause __DecodeF8 (0x59) = execute_SCR(0x01, 0x9)

function clause __DecodeF8 (0x5A) = execute_SCR(0x01, 0xA)

function clause __DecodeF8 (0x5B) = execute_SCR(0x01, 0xB)

function clause __DecodeF8 (0x5C) = execute_SCR(0x01, 0xC)

function clause __DecodeF8 (0x5D) = execute_SCR(0x01, 0xD)

function clause __DecodeF8 (0x5E) = execute_SCR(0x01, 0xE)

function clause __DecodeF8 (0x60) = execute_LIS(0b000, true)

function clause __DecodeF8 (0x61) = execute_LIS(0b001, true)

function clause __DecodeF8 (0x62) = execute_LIS(0b010, true)

function clause __DecodeF8 (0x63) = execute_LIS(0b011, true)

function clause __DecodeF8 (0x64) = execute_LIS(0b100, true)

function clause __DecodeF8 (0x65) = execute_LIS(0b101, true)

function clause __DecodeF8 (0x66) = execute_LIS(0b110, true)

function clause __DecodeF8 (0x67) = execute_LIS(0b111, true)

function clause __DecodeF8 (0x68) = execute_LIS(0b000, false)

function clause __DecodeF8 (0x69) = execute_LIS(0b001, false)

function clause __DecodeF8 (0x6A) = execute_LIS(0b010, false)

function clause __DecodeF8 (0x6B) = execute_LIS(0b011, false)

function clause __DecodeF8 (0x6C) = execute_LIS(0b100, false)

function clause __DecodeF8 (0x6D) = execute_LIS(0b101, false)

function clause __DecodeF8 (0x6E) = execute_LIS(0b110, false)

function clause __DecodeF8 (0x6F) = execute_LIS(0b111, false)

function clause __DecodeF8 (0x70) = execute_LI4(0x0)

function clause __DecodeF8 (0x71) = execute_LI4(0x1)

function clause __DecodeF8 (0x72) = execute_LI4(0x2)

function clause __DecodeF8 (0x73) = execute_LI4(0x3)

function clause __DecodeF8 (0x74) = execute_LI4(0x4)

function clause __DecodeF8 (0x75) = execute_LI4(0x5)

function clause __DecodeF8 (0x76) = execute_LI4(0x6)

function clause __DecodeF8 (0x77) = execute_LI4(0x7)

function clause __DecodeF8 (0x78) = execute_LI4(0x8)

function clause __DecodeF8 (0x79) = execute_LI4(0x9)

function clause __DecodeF8 (0x7A) = execute_LI4(0xA)

function clause __DecodeF8 (0x7B) = execute_LI4(0xB)

function clause __DecodeF8 (0x7C) = execute_LI4(0xC)

function clause __DecodeF8 (0x7D) = execute_LI4(0xD)

function clause __DecodeF8 (0x7E) = execute_LI4(0xE)

function clause __DecodeF8 (0x7F) = execute_LI4(0xF)

function clause __DecodeF8 (0x80) = execute_BT(0b000)

function clause __DecodeF8 (0x81) = execute_BT(0b001)

function clause __DecodeF8 (0x82) = execute_BT(0b010)

function clause __DecodeF8 (0x83) = execute_BT(0b011)

function clause __DecodeF8 (0x84) = execute_BT(0b100)

function clause __DecodeF8 (0x85) = execute_BT(0b101)

function clause __DecodeF8 (0x86) = execute_BT(0b110)

function clause __DecodeF8 (0x87) = execute_BT(0b111)

function clause __DecodeF8 (0x88) = execute_MEM(0x04)

function clause __DecodeF8 (0x89) = execute_MEM(0x06)

function clause __DecodeF8 (0x8A) = execute_MEM(0x01)

function clause __DecodeF8 (0x8B) = execute_MEM(0x02)

function clause __DecodeF8 (0x8C) = execute_MEM(0x03)

function clause __DecodeF8 (0x8D) = execute_MEM(0x05)

function clause __DecodeF8 (0x8E) = execute_MISC(0x12)

function clause __DecodeF8 (0x8F) = execute_MISC(0x13)

function clause __DecodeF8 (0x90) = execute_BF(0x0)

function clause __DecodeF8 (0x91) = execute_BF(0x1)

function clause __DecodeF8 (0x92) = execute_BF(0x2)

function clause __DecodeF8 (0x93) = execute_BF(0x3)

function clause __DecodeF8 (0x94) = execute_BF(0x4)

function clause __DecodeF8 (0x95) = execute_BF(0x5)

function clause __DecodeF8 (0x96) = execute_BF(0x6)

function clause __DecodeF8 (0x97) = execute_BF(0x7)

function clause __DecodeF8 (0x98) = execute_BF(0x8)

function clause __DecodeF8 (0x99) = execute_BF(0x9)

function clause __DecodeF8 (0x9A) = execute_BF(0xA)

function clause __DecodeF8 (0x9B) = execute_BF(0xB)

function clause __DecodeF8 (0x9C) = execute_BF(0xC)

function clause __DecodeF8 (0x9D) = execute_BF(0xD)

function clause __DecodeF8 (0x9E) = execute_BF(0xE)

function clause __DecodeF8 (0x9F) = execute_BF(0xF)

function clause __DecodeF8 (0xA0) = execute_PORTS(0x0, false)

function clause __DecodeF8 (0xA1) = execute_PORTS(0x1, false)

function clause __DecodeF8 (0xA4) = execute_PORTS(0x4, false)

function clause __DecodeF8 (0xA5) = execute_PORTS(0x5, false)

function clause __DecodeF8 (0xA6) = execute_PORTS(0x6, false)

function clause __DecodeF8 (0xA7) = execute_PORTS(0x7, false)

function clause __DecodeF8 (0xA8) = execute_PORTS(0x8, false)

function clause __DecodeF8 (0xA9) = execute_PORTS(0x9, false)

function clause __DecodeF8 (0xAA) = execute_PORTS(0xA, false)

function clause __DecodeF8 (0xAB) = execute_PORTS(0xB, false)

function clause __DecodeF8 (0xAC) = execute_PORTS(0xC, false)

function clause __DecodeF8 (0xAD) = execute_PORTS(0xD, false)

function clause __DecodeF8 (0xAE) = execute_PORTS(0xE, false)

function clause __DecodeF8 (0xAF) = execute_PORTS(0xF, false)

function clause __DecodeF8 (0xB0) = execute_PORTS(0x0, true)

function clause __DecodeF8 (0xB1) = execute_PORTS(0x1, true)

function clause __DecodeF8 (0xB4) = execute_PORTS(0x4, true)

function clause __DecodeF8 (0xB5) = execute_PORTS(0x5, true)

function clause __DecodeF8 (0xB6) = execute_PORTS(0x6, true)

function clause __DecodeF8 (0xB7) = execute_PORTS(0x7, true)

function clause __DecodeF8 (0xB8) = execute_PORTS(0x8, true)

function clause __DecodeF8 (0xB9) = execute_PORTS(0x9, true)

function clause __DecodeF8 (0xBA) = execute_PORTS(0xA, true)

function clause __DecodeF8 (0xBB) = execute_PORTS(0xB, true)

function clause __DecodeF8 (0xBC) = execute_PORTS(0xC, true)

function clause __DecodeF8 (0xBD) = execute_PORTS(0xD, true)

function clause __DecodeF8 (0xBE) = execute_PORTS(0xE, true)

function clause __DecodeF8 (0xBF) = execute_PORTS(0xF, true)

function clause __DecodeF8 (0xC0) = execute_SCR(0x03, 0x0)

function clause __DecodeF8 (0xC1) = execute_SCR(0x03, 0x1)

function clause __DecodeF8 (0xC2) = execute_SCR(0x03, 0x2)

function clause __DecodeF8 (0xC3) = execute_SCR(0x03, 0x3)

function clause __DecodeF8 (0xC4) = execute_SCR(0x03, 0x4)

function clause __DecodeF8 (0xC5) = execute_SCR(0x03, 0x5)

function clause __DecodeF8 (0xC6) = execute_SCR(0x03, 0x6)

function clause __DecodeF8 (0xC7) = execute_SCR(0x03, 0x7)

function clause __DecodeF8 (0xC8) = execute_SCR(0x03, 0x8)

function clause __DecodeF8 (0xC9) = execute_SCR(0x03, 0x9)

function clause __DecodeF8 (0xCA) = execute_SCR(0x03, 0xA)

function clause __DecodeF8 (0xCB) = execute_SCR(0x03, 0xB)

function clause __DecodeF8 (0xCC) = execute_SCR(0x03, 0xC)

function clause __DecodeF8 (0xCD) = execute_SCR(0x03, 0xD)

function clause __DecodeF8 (0xCE) = execute_SCR(0x03, 0xE)

function clause __DecodeF8 (0xD0) = execute_SCR(0x04, 0x0)

function clause __DecodeF8 (0xD1) = execute_SCR(0x04, 0x1)

function clause __DecodeF8 (0xD2) = execute_SCR(0x04, 0x2)

function clause __DecodeF8 (0xD3) = execute_SCR(0x04, 0x3)

function clause __DecodeF8 (0xD4) = execute_SCR(0x04, 0x4)

function clause __DecodeF8 (0xD5) = execute_SCR(0x04, 0x5)

function clause __DecodeF8 (0xD6) = execute_SCR(0x04, 0x6)

function clause __DecodeF8 (0xD7) = execute_SCR(0x04, 0x7)

function clause __DecodeF8 (0xD8) = execute_SCR(0x04, 0x8)

function clause __DecodeF8 (0xD9) = execute_SCR(0x04, 0x9)

function clause __DecodeF8 (0xDA) = execute_SCR(0x04, 0xA)

function clause __DecodeF8 (0xDB) = execute_SCR(0x04, 0xB)

function clause __DecodeF8 (0xDC) = execute_SCR(0x04, 0xC)

function clause __DecodeF8 (0xDD) = execute_SCR(0x04, 0xD)

function clause __DecodeF8 (0xDE) = execute_SCR(0x04, 0xE)

function clause __DecodeF8 (0xE0) = execute_SCR(0x05, 0x0)

function clause __DecodeF8 (0xE1) = execute_SCR(0x05, 0x1)

function clause __DecodeF8 (0xE2) = execute_SCR(0x05, 0x2)

function clause __DecodeF8 (0xE3) = execute_SCR(0x05, 0x3)

function clause __DecodeF8 (0xE4) = execute_SCR(0x05, 0x4)

function clause __DecodeF8 (0xE5) = execute_SCR(0x05, 0x5)

function clause __DecodeF8 (0xE6) = execute_SCR(0x05, 0x6)

function clause __DecodeF8 (0xE7) = execute_SCR(0x05, 0x7)

function clause __DecodeF8 (0xE8) = execute_SCR(0x05, 0x8)

function clause __DecodeF8 (0xE9) = execute_SCR(0x05, 0x9)

function clause __DecodeF8 (0xEA) = execute_SCR(0x05, 0xA)

function clause __DecodeF8 (0xEB) = execute_SCR(0x05, 0xB)

function clause __DecodeF8 (0xEC) = execute_SCR(0x05, 0xC)

function clause __DecodeF8 (0xED) = execute_SCR(0x05, 0xD)

function clause __DecodeF8 (0xEE) = execute_SCR(0x05, 0xE)

function clause __DecodeF8 (0xF0) = execute_SCR(0x06, 0x0)

function clause __DecodeF8 (0xF1) = execute_SCR(0x06, 0x1)

function clause __DecodeF8 (0xF2) = execute_SCR(0x06, 0x2)

function clause __DecodeF8 (0xF3) = execute_SCR(0x06, 0x3)

function clause __DecodeF8 (0xF4) = execute_SCR(0x06, 0x4)

function clause __DecodeF8 (0xF5) = execute_SCR(0x06, 0x5)

function clause __DecodeF8 (0xF6) = execute_SCR(0x06, 0x6)

function clause __DecodeF8 (0xF7) = execute_SCR(0x06, 0x7)

function clause __DecodeF8 (0xF8) = execute_SCR(0x06, 0x8)

function clause __DecodeF8 (0xF9) = execute_SCR(0x06, 0x9)

function clause __DecodeF8 (0xFA) = execute_SCR(0x06, 0xA)

function clause __DecodeF8 (0xFB) = execute_SCR(0x06, 0xB)

function clause __DecodeF8 (0xFC) = execute_SCR(0x06, 0xC)

function clause __DecodeF8 (0xFD) = execute_SCR(0x06, 0xD)

function clause __DecodeF8 (0xFE) = execute_SCR(0x06, 0xE)

end __DecodeF8

/** The interrupt entry of a 3853 SMI (or another interrupting device):
   ROMC 10, 1C, 0F (the vector's low byte, PC1 takes the return address)
   and 13 (the high byte, ICB cleared). PC is the address the interrupt
   returns to. */

val Entry : unit -> unit

function Entry () = {
    let lo = MemRead(0x00010200, 12);
    let hi = MemRead(0x00010201, 18);
    PC1 = PC;
    ICB = 0b0;
    BranchTo(hi @ lo, BranchType_CALL);
    Cycles(28)
}

val __F8_Accept : bits(2) -> unit

scattered function __F8_Accept

function clause __F8_Accept (0b00) = Entry()

end __F8_Accept

/** One instruction, as the generator runs it: Begin, then the opcode's
   clause. */

val Step : unit -> unit

function Step () = {
    Begin();
    __DecodeF8(MemFetch(PC, 0))
}
