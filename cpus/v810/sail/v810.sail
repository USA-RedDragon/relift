/*!
The NEC V810 instruction set (uPD70732): formats I to VII, the bit-string
instructions, the single-precision floating-point instructions of format
VII, the system registers and exception processing. Part of relift, MIT
licensed.

The semantics follow the NEC V810 Family 32-bit Microprocessor
Architecture user's manual, and MAME's V810 core (src/devices/cpu/v810,
BSD-3-Clause, copyright Tomasz Slanina and Angelo Salese; see
cpus/v810/NOTICE-mame), from which the flag rules, the floating-point
exception order are ported. The clock counts are NEC's: the V810 Family
architecture user's manual (U10082EJ1V0UM00), table 5-11, which gives the
minimum clocks with a cache hit, no hazard and no wait; the rows it leaves
out come from Planet Virtual Boy's Sacred Tech Scroll (LDSR and STSR 8, the
NVC's CLI and SEI 12, XB 6, XH 1, REV 22, MPYHW 9), and the counts neither
gives keep the model's earlier ones (HALT 1, an interrupt or NMI entry 14,
the bit-string instructions MAME's 2 per word access plus a fixed part).
The floating-point instructions take the least of the table's ranges
(CVT.WS 5, CVT.SW 9, TRNC.SW 8, CMPF.S 7, ADDF.S 9, SUBF.S 12, MULF.S 8,
DIVF.S 44): what the rest depends on is not given. The table's notes give
the interlocks: a load takes 3 clocks alone, 2 after a load and 1 after an
instruction that takes many clocks and does not use the bus (read here as
a non-bus, non-transfer instruction that takes more than the 3 clocks of a
lone load: MUL, MULU, DIV, DIVU, LDSR, STSR, the floating-point
instructions and the NVC's CLI, SEI, XB, REV and MPYHW); a store or OUT
takes 1, and 2 once two or more of its kind ran just before it; a word on a
16-bit bus (WideBus) makes LD.W 5, 4 or 1, ST.W and OUT.W 1 or 4, IN.W 5
and CAXI 26 instead of 22. Where neither document gives a count, the
model takes Mednafen 1.32.1's accurate timing (vb.cpu_emulation accurate),
written from its measured behaviour and marked unverified in
cpus/v810/timing.tsv. Every instruction starts with Fetch: with the
instruction cache off (CHCW.ICE clear) the second halfword of a 32-bit
instruction takes 2 clocks to fetch and the first halfword and every
16-bit instruction take none; with the cache on the per-CPU layer looks
up, in its model of the cache (NEC's chapter 7: 1 KiB, 128 direct-mapped
blocks of 8 bytes, a valid bit per 4-byte subblock), the subblock the
instruction starts in and, for a 4-byte instruction starting mid-subblock,
the one it crosses into; a miss takes a subblock's fill, 3 clocks on a
16-bit bus and 2 on a 32-bit one. An aligned 4-byte instruction lies in
one subblock and is looked up once; every other lookup of a halfword is
made, at the start of its instruction, so the clocks (also as an
interrupt sees them) are those of a lookup per halfword. A taken branch (JMP, JR, JAL, Bcond) to a target with bit 1 set
takes 1 more with the cache on (BranchAlign). LDSR to CHCW runs the
cache's clear, dump and restore (CacheControl). The ROM and expansion
wait counts of WCR and the work RAM, VIP and VSU accesses take no
clocks. The clocks of an instruction are charged where Cycles stands,
so a device sees an access at the clock it happens on.

The template word is 32 bits: the instruction's first halfword in bits 31
to 16 and the halfword after it in bits 15 to 0. A 16-bit instruction
(opcode below 0x28) fixes only the high half; its clauses take any low
half.

State: r1 to r31 through rGPR and wGPR (r0 reads 0, a write to it is
dropped), the PSW split into Z, S, OV, CY, the six floating-point flags FPF
(FPR FUD FOV FZD FIV FRO, PSW bits 4 to 9, in that order from bit 0), ID,
AE, EP, NP and the interrupt level IL (PSW bits 16 to 19), and the system
registers EIPC, EIPSW, FEPC, FEPSW, ECR, PIR, TKCW, CHCW and ADTRE. PC holds
the address of the instruction, a lift-time value. The system registers the
manual reserves (8 to 23 and 26 to 31) hold nothing: LDSR to one is
ignored and STSR from one reads 0.

An instruction is one clause of __DecodeV810; a variant overlay (nvc.sail)
adds clauses that go before these. __EntryV810 is exception processing for
the entry blocks: its 19-bit word is the kind (bits 18 to 16) and an
argument: 0 an illegal instruction at PC, 1 a maskable interrupt (the
argument is its level), 2 the NMI, 3 a fatal exception (the argument is its
exception code), 4 the address trap.

An exception an instruction raises is taken inline (TakeException): with
NP set it is fatal, and Fatal ends the block at the fatal entry of its code
with the PC to store; the entry writes the code, PSW and PC at 0, 4 and 8
and stops the CPU. A bit-string instruction moves at most one destination
word (searches one source word) each time it runs, and branches back to
itself while bits are left (its words are read before the length is
looked at, and an arithmetic one writes its destination word back, unchanged,
even for a zero length): the registers r26 to r30 hold its state, so
interrupts are taken between words, as on the CPU.

Cut line (the functions declared with val and no body): rGPR and wGPR,
MemRead8/16/32 and MemWrite8/16/32 (program space), IoRead8/16/32 and
IoWrite8/16/32 (the I/O space of IN and OUT), Cycles, WideBus, Fetch,
CacheControl, BranchTo, V810_Halt
for HALT, V810_Fatal for the fatal entry, Fatal, EntryReturn (the address an
entry block saves), and the IEEE single and double primitives: F32 and F64
(0 add, 1 subtract, 2 multiply, 3 divide; round to nearest even),
F32to64, F64to32, I32toF32, I32toF64 and F32toI32 (1 truncates, 0 rounds
to nearest even; the operand is in range).
*/

default Order dec

$include <prelude.sail>

register Z : bits(1)
register S : bits(1)
register OV : bits(1)
register CY : bits(1)
register FPF : bits(6)
register ID : bits(1)
register AE : bits(1)
register EP : bits(1)
register NP : bits(1)
register IL : bits(4)
register EIPC : bits(32)
register EIPSW : bits(32)
register FEPC : bits(32)
register FEPSW : bits(32)
register ECR : bits(32)
register PIR : bits(32)
register TKCW : bits(32)
register CHCW : bits(32)
register ADTRE : bits(32)

/** The kind of the instruction that ran before, for the interlocks of the
   loads, stores and OUT: 0 any other, 1 a load, 2 one store, 6 the second
   or a later store in a row, 3 an IN, 4 one OUT, 7 the second or a later
   OUT in a row, 5 an instruction that takes many clocks without the bus. */
register LastOp : bits(3)

/** Lift-time values of the model. */
register PC : bits(32)

enum BranchType = {BranchType_JMP, BranchType_CALL, BranchType_RET}

val rGPR : bits(5) -> bits(32)

val wGPR : (bits(5), bits(32)) -> unit

val MemRead8 : bits(32) -> bits(8)

val MemRead16 : bits(32) -> bits(16)

val MemRead32 : bits(32) -> bits(32)

val MemWrite8 : (bits(32), bits(8)) -> unit

val MemWrite16 : (bits(32), bits(16)) -> unit

val MemWrite32 : (bits(32), bits(32)) -> unit

val IoRead8 : bits(32) -> bits(8)

val IoRead16 : bits(32) -> bits(16)

val IoRead32 : bits(32) -> bits(32)

val IoWrite8 : (bits(32), bits(8)) -> unit

val IoWrite16 : (bits(32), bits(16)) -> unit

val IoWrite32 : (bits(32), bits(32)) -> unit

val Cycles : int -> unit

/** Whether the machine's bus takes a word at the address in one access
   (0b1) or two halfword accesses (0b0); a property of the machine, not the
   CPU. */
val WideBus : bits(32) -> bits(1)

val BranchTo : (bits(32), BranchType) -> unit

/** The instruction fetch of the instruction being run, before it runs:
   the per-CPU layer charges it from CHCW and its model of the instruction
   cache (the instruction's address and length are known when it is
   lifted). */
val Fetch : unit -> unit

/** A write of v to CHCW: the per-CPU layer runs the cache clear, dump or
   restore it asks for. */
val CacheControl : bits(32) -> unit

val V810_Halt : unit -> unit

val V810_Fatal : unit -> unit

val Fatal : (bits(16), bits(32)) -> unit

val EntryReturn : unit -> bits(32)

val F32 : (int, bits(32), bits(32)) -> bits(32)

val F64 : (int, bits(64), bits(64)) -> bits(64)

val F32to64 : bits(32) -> bits(64)

val F64to32 : bits(64) -> bits(32)

val I32toF32 : bits(32) -> bits(32)

val I32toF64 : bits(32) -> bits(64)

val F32toI32 : (bits(32), int) -> bits(32)

val ZeroExtend : forall 'n 'm, 'm >= 'n. (bits('n), int('m)) -> bits('m)

function ZeroExtend (x, m) = sail_zero_extend(x, m)

val SignExtend : forall 'n 'm, 'm >= 'n. (bits('n), int('m)) -> bits('m)

function SignExtend (x, m) = sail_sign_extend(x, m)

val mult_bits : forall 'n. (bits('n), bits('n)) -> bits('n)

val Bit : bool -> bits(1)

function Bit (b) = if b then 0b1 else 0b0

/** The PSW, whole. */

val GetPSW : unit -> bits(32)

function GetPSW () = 0x000 @ IL @ NP @ EP @ AE @ ID @ 0b00 @ FPF @ CY @ OV @ S @ Z

val SetPSW : bits(32) -> unit

function SetPSW (v) = {
    IL = v[19 .. 16];
    NP = [v[15]];
    EP = [v[14]];
    AE = [v[13]];
    ID = [v[12]];
    FPF = v[9 .. 4];
    CY = [v[3]];
    OV = [v[2]];
    S = [v[1]];
    Z = [v[0]]
}

/** Z and S of a result. */

val SetZS : bits(32) -> unit

function SetZS (v) = {
    Z = Bit(v == 0x00000000);
    S = [v[31]]
}

/** The ten conditions of Bcond and SETF. */

val Cond : bits(4) -> bool

function Cond (c) = {
    let z = Z == 0b1;
    let s = S == 0b1;
    let ov = OV == 0b1;
    let cy = CY == 0b1;
    let lt = s != ov;
    let t : bool = match c[2 .. 0] {
        0b000 => ov,
        0b001 => cy,
        0b010 => z,
        0b011 => z | cy,
        0b100 => s,
        0b101 => true,
        0b110 => lt,
        _ => z | lt
    };
    if c[3] == bitone then not_bool(t) else t
}

/** Exception processing (TakeException): with NP set the exception is
   fatal; with EP set it is a duplexed exception, saved in FEPC and FEPSW,
   whose handler is at 0xFFFFFFD0; otherwise it is saved in EIPC and EIPSW
   and goes to its handler. `ret` is the address saved: the instruction's
   for one that restarts it, the next one's for TRAP. */

val TakeException : (bits(32), bits(16), bits(32)) -> unit

function TakeException (h, code, ret) =
    if NP == 0b1 then Fatal(code, ret)
    else if EP == 0b1 then {
        FEPC = ret;
        FEPSW = GetPSW();
        ECR = code @ ECR[15 .. 0];
        NP = 0b1;
        ID = 0b1;
        AE = 0b0;
        BranchTo(0xFFFFFFD0, BranchType_JMP)
    } else {
        EIPC = ret;
        EIPSW = GetPSW();
        ECR = ECR[31 .. 16] @ code;
        EP = 0b1;
        ID = 0b1;
        AE = 0b0;
        BranchTo(h, BranchType_JMP)
    }

/** The illegal instruction exception, which restarts the instruction. */

val Illegal : unit -> unit

function Illegal () = {
    Cycles(1);
    TakeException(0xFFFFFF90, 0xFF90, PC)
}

/** Operands. */

val Imm16S : bits(16) -> bits(32)

function Imm16S (i) = SignExtend(i, 32)

val Imm16U : bits(16) -> bits(32)

function Imm16U (i) = ZeroExtend(i, 32)

val Addr : (bits(5), bits(16)) -> bits(32)

function Addr (r1, d) = rGPR(r1) + SignExtend(d, 32)

/** Arithmetic. */

val AddF : (bits(32), bits(32)) -> bits(32)

function AddF (a, b) = {
    let r : bits(33) = ZeroExtend(a, 33) + ZeroExtend(b, 33);
    let v = r[31 .. 0];
    CY = [r[32]];
    OV = Bit((not_vec(xor_vec(a, b)) & xor_vec(a, v))[31] == bitone);
    SetZS(v);
    v
}

val SubF : (bits(32), bits(32)) -> bits(32)

function SubF (a, b) = {
    let r : bits(33) = ZeroExtend(a, 33) - ZeroExtend(b, 33);
    let v = r[31 .. 0];
    CY = [r[32]];
    OV = Bit((xor_vec(a, b) & xor_vec(a, v))[31] == bitone);
    SetZS(v);
    v
}

val Logic : bits(32) -> bits(32)

function Logic (v) = {
    OV = 0b0;
    SetZS(v);
    v
}

function execute_MOV (r1 : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b000;
    wGPR(r2, rGPR(r1));
    Cycles(1)
}

function execute_ADD (r1 : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b000;
    wGPR(r2, AddF(rGPR(r2), rGPR(r1)));
    Cycles(1)
}

function execute_SUB (r1 : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b000;
    wGPR(r2, SubF(rGPR(r2), rGPR(r1)));
    Cycles(1)
}

function execute_CMP (r1 : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b000;
    let _ = SubF(rGPR(r2), rGPR(r1));
    Cycles(1)
}

function execute_OR (r1 : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b000;
    wGPR(r2, Logic(rGPR(r2) | rGPR(r1)));
    Cycles(1)
}

function execute_AND (r1 : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b000;
    wGPR(r2, Logic(rGPR(r2) & rGPR(r1)));
    Cycles(1)
}

function execute_XOR (r1 : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b000;
    wGPR(r2, Logic(xor_vec(rGPR(r2), rGPR(r1))));
    Cycles(1)
}

function execute_NOT (r1 : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b000;
    wGPR(r2, Logic(not_vec(rGPR(r1))));
    Cycles(1)
}

function execute_MOV_imm (i : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b000;
    wGPR(r2, SignExtend(i, 32));
    Cycles(1)
}

function execute_ADD_imm (i : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b000;
    wGPR(r2, AddF(rGPR(r2), SignExtend(i, 32)));
    Cycles(1)
}

function execute_CMP_imm (i : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b000;
    let _ = SubF(rGPR(r2), SignExtend(i, 32));
    Cycles(1)
}

function execute_SETF (i : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b000;
    wGPR(r2, if Cond(i[3 .. 0]) then 0x00000001 else 0x00000000);
    Cycles(1)
}

function execute_MOVEA (r1 : bits(5), r2 : bits(5), i : bits(16)) -> unit = {
    Fetch();
    LastOp = 0b000;
    wGPR(r2, rGPR(r1) + Imm16S(i));
    Cycles(1)
}

function execute_ADDI (r1 : bits(5), r2 : bits(5), i : bits(16)) -> unit = {
    Fetch();
    LastOp = 0b000;
    wGPR(r2, AddF(rGPR(r1), Imm16S(i)));
    Cycles(1)
}

function execute_MOVHI (r1 : bits(5), r2 : bits(5), i : bits(16)) -> unit = {
    Fetch();
    LastOp = 0b000;
    wGPR(r2, rGPR(r1) + (i @ 0x0000));
    Cycles(1)
}

function execute_ORI (r1 : bits(5), r2 : bits(5), i : bits(16)) -> unit = {
    Fetch();
    LastOp = 0b000;
    wGPR(r2, Logic(rGPR(r1) | Imm16U(i)));
    Cycles(1)
}

function execute_ANDI (r1 : bits(5), r2 : bits(5), i : bits(16)) -> unit = {
    Fetch();
    LastOp = 0b000;
    wGPR(r2, Logic(rGPR(r1) & Imm16U(i)));
    Cycles(1)
}

function execute_XORI (r1 : bits(5), r2 : bits(5), i : bits(16)) -> unit = {
    Fetch();
    LastOp = 0b000;
    wGPR(r2, Logic(xor_vec(rGPR(r1), Imm16U(i))));
    Cycles(1)
}

/** Shifts by the low five bits of the count: OV is cleared, CY is the last
   bit shifted out (0 for a count of 0), and Z and S follow reg2. */

val Shift : (bits(2), bits(32), bits(5)) -> bits(32)

function Shift (k, v, n) = {
    let c = unsigned(n);
    let w : bits(33) = if k == 0b00 then sail_shiftleft(ZeroExtend(v, 33), c)
        else if k == 0b01 then sail_shiftright(v @ 0b0, c)
        else sail_arith_shiftright(v @ 0b0, c);
    let r : bits(32) = if k == 0b00 then w[31 .. 0] else w[32 .. 1];
    CY = if n == 0b00000 then 0b0 else (if k == 0b00 then [w[32]] else [w[0]]);
    OV = 0b0;
    SetZS(r);
    r
}

function execute_SHL (r1 : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b000;
    wGPR(r2, Shift(0b00, rGPR(r2), rGPR(r1)[4 .. 0]));
    Cycles(1)
}

function execute_SHR (r1 : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b000;
    wGPR(r2, Shift(0b01, rGPR(r2), rGPR(r1)[4 .. 0]));
    Cycles(1)
}

function execute_SAR (r1 : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b000;
    wGPR(r2, Shift(0b10, rGPR(r2), rGPR(r1)[4 .. 0]));
    Cycles(1)
}

function execute_SHL_imm (i : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b000;
    wGPR(r2, Shift(0b00, rGPR(r2), i));
    Cycles(1)
}

function execute_SHR_imm (i : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b000;
    wGPR(r2, Shift(0b01, rGPR(r2), i));
    Cycles(1)
}

function execute_SAR_imm (i : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b000;
    wGPR(r2, Shift(0b10, rGPR(r2), i));
    Cycles(1)
}

/** Multiplies: r30 gets the high word first, then reg2 the low one (so
   reg2 r30 ends with the low word); OV is set when the product does not
   fit 32 bits, Z and S follow the low word, CY is kept. */

function execute_MUL (r1 : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b101;
    let p : bits(64) = mult_bits(SignExtend(rGPR(r1), 64), SignExtend(rGPR(r2), 64));
    let lo = p[31 .. 0];
    wGPR(0b11110, p[63 .. 32]);
    wGPR(r2, lo);
    OV = Bit(p != SignExtend(lo, 64));
    SetZS(lo);
    Cycles(13)
}

function execute_MULU (r1 : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b101;
    let p : bits(64) = mult_bits(ZeroExtend(rGPR(r1), 64), ZeroExtend(rGPR(r2), 64));
    let lo = p[31 .. 0];
    wGPR(0b11110, p[63 .. 32]);
    wGPR(r2, lo);
    OV = Bit(p[63 .. 32] != 0x00000000);
    SetZS(lo);
    Cycles(13)
}

/** Divides reg2 by reg1: a zero divisor raises the zero division exception
   (code 0xFF80), which restarts the instruction with the registers and
   flags unchanged. r30 gets the remainder first, then reg2 the quotient;
   0x80000000 / -1 gives 0x80000000 remainder 0 and sets OV. */

function execute_DIV (r1 : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b101;
    let d = rGPR(r1);
    let n = rGPR(r2);
    Cycles(38);
    if d == 0x00000000 then TakeException(0xFFFFFF80, 0xFF80, PC)
    else {
        let ov = n == 0x80000000 & d == 0xFFFFFFFF;
        let dd = if ov then 0x00000001 else d;
        let q : bits(32) = get_slice_int(32, tdiv_int(signed(n), signed(dd)), 0);
        let r : bits(32) = if ov then 0x00000000 else get_slice_int(32, tmod_int(signed(n), signed(dd)), 0);
        wGPR(0b11110, r);
        wGPR(r2, q);
        OV = Bit(ov);
        SetZS(q)
    }
}

function execute_DIVU (r1 : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b101;
    let d = rGPR(r1);
    let n = rGPR(r2);
    Cycles(36);
    if d == 0x00000000 then TakeException(0xFFFFFF80, 0xFF80, PC)
    else {
        let q : bits(32) = get_slice_int(32, tdiv_int(unsigned(n), unsigned(d)), 0);
        wGPR(0b11110, get_slice_int(32, tmod_int(unsigned(n), unsigned(d)), 0));
        wGPR(r2, q);
        OV = 0b0;
        SetZS(q)
    }
}

/** Control. */

function execute_JMP (r1 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b000;
    let t = rGPR(r1) & 0xFFFFFFFE;
    Cycles(3);
    BranchAlign(t);
    if r1 == 0b11111 then BranchTo(t, BranchType_RET) else BranchTo(t, BranchType_JMP)
}

function execute_JR (d : bits(26)) -> unit = {
    Fetch();
    LastOp = 0b000;
    Cycles(3);
    let t = PC + (SignExtend(d, 32) & 0xFFFFFFFE);
    BranchAlign(t);
    BranchTo(t, BranchType_JMP)
}

function execute_JAL (d : bits(26)) -> unit = {
    Fetch();
    LastOp = 0b000;
    wGPR(0b11111, PC + 0x00000004);
    Cycles(3);
    let t = (PC + SignExtend(d, 32)) & 0xFFFFFFFE;
    BranchAlign(t);
    BranchTo(t, BranchType_CALL)
}

function execute_BCOND (c : bits(4), d : bits(9)) -> unit = {
    Fetch();
    LastOp = 0b000;
    if Cond(c) then {
        let t = PC + (SignExtend(d, 32) & 0xFFFFFFFE);
        BranchTo(t, BranchType_JMP);
        Cycles(3);
        BranchAlign(t)
    } else Cycles(1)
}

/** TRAP: a software exception, codes 0xFFA0 to 0xFFBF, vectors 0 to 15 at
   0xFFFFFFA0 and 16 to 31 at 0xFFFFFFB0; it returns to the next
   instruction. */

function execute_TRAP (v : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b000;
    Cycles(15);
    TakeException(0xFFFFFF @ 0b101 @ [v[4]] @ 0x0, 0xFF @ 0b101 @ v, PC + 0x00000002)
}

/** RETI: from FEPC and FEPSW when NP is set, else from EIPC and EIPSW. */

function execute_RETI () -> unit = {
    Fetch();
    LastOp = 0b000;
    let np = NP == 0b1;
    let pc = if np then FEPC else EIPC;
    let psw = if np then FEPSW else EIPSW;
    SetPSW(psw);
    Cycles(10);
    BranchTo(pc, BranchType_RET)
}

function execute_HALT () -> unit = {
    Fetch();
    LastOp = 0b000;
    Cycles(1);
    V810_Halt()
}

/** System registers: ECR, PIR and TKCW are read only; the PSW and its
   copies keep bits 19 to 12 and 9 to 0, EIPC, FEPC and ADTRE drop bit 0,
   and CHCW keeps only ICE (its other fields are cache commands, which only
   change timing). */

function execute_LDSR (id : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b101;
    let v = rGPR(r2);
    let p = v & 0x000FF3FF;
    let e = v & 0xFFFFFFFE;
    match id {
        0b00000 => EIPC = e,
        0b00001 => EIPSW = p,
        0b00010 => FEPC = e,
        0b00011 => FEPSW = p,
        0b00101 => SetPSW(p),
        0b11000 => {
            CHCW = v & 0x00000002;
            CacheControl(v)
        },
        0b11001 => ADTRE = e,
        _ => ()
    };
    Cycles(8)
}

function execute_STSR (id : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b101;
    let v : bits(32) = match id {
        0b00000 => EIPC,
        0b00001 => EIPSW,
        0b00010 => FEPC,
        0b00011 => FEPSW,
        0b00100 => ECR,
        0b00101 => GetPSW(),
        0b00110 => PIR,
        0b00111 => TKCW,
        0b11000 => CHCW,
        0b11001 => ADTRE,
        _ => 0x00000000
    };
    wGPR(r2, v);
    Cycles(8)
}

/** The clocks a load takes after its access: 1 after a load, 2 after
   anything but an instruction of many clocks, 2 more for a word in two
   halves (table 5-11, notes 1 and 2). */

val LoadInterlock : (bits(3), bool) -> unit

function LoadInterlock (prev, halves) =
    if prev == 0b001 then {
        if halves then Cycles(3) else Cycles(1)
    } else if prev != 0b101 then {
        if halves then Cycles(4) else Cycles(2)
    }

/** The clocks a store or OUT takes after its access: 1 more once two or
   more of its kind ran just before it (`again`), 3 for a word in two halves
   (table 5-11, note 3). */

val RepeatInterlock : (bits(3), bits(3), bool) -> unit

function RepeatInterlock (prev, again, halves) =
    if prev == again then {
        if halves then Cycles(3) else Cycles(1)
    }

/** The kind a store (`one` 2, `again` 6) or OUT (4, 7) leaves after `prev`. */

val RepeatKind : (bits(3), bits(3), bits(3)) -> bits(3)

function RepeatKind (prev, one, again) =
    if prev == one | prev == again then again else one

/** The clock a taken branch to a target with bit 1 set takes with the
   instruction cache on (Mednafen 1.32.1's accurate timing; no document
   gives it). */

val BranchAlign : bits(32) -> unit

function BranchAlign (t) =
    if CHCW[1 .. 1] == 0b1 & t[1 .. 1] == 0b1 then Cycles(1)

/** Loads, stores and the I/O space: the address is reg1 plus the signed
   displacement, with its low bits cleared for a halfword or word. A load
   sign-extends, IN zero-extends. */

function execute_LD_B (r1 : bits(5), r2 : bits(5), d : bits(16)) -> unit = {
    Fetch();
    let prev = LastOp;
    let a = Addr(r1, d);
    Cycles(1);
    wGPR(r2, SignExtend(MemRead8(a), 32));
    LoadInterlock(prev, false);
    LastOp = 0b001
}

function execute_LD_H (r1 : bits(5), r2 : bits(5), d : bits(16)) -> unit = {
    Fetch();
    let prev = LastOp;
    let a = Addr(r1, d) & 0xFFFFFFFE;
    Cycles(1);
    wGPR(r2, SignExtend(MemRead16(a), 32));
    LoadInterlock(prev, false);
    LastOp = 0b001
}

function execute_LD_W (r1 : bits(5), r2 : bits(5), d : bits(16)) -> unit = {
    Fetch();
    let prev = LastOp;
    let a = Addr(r1, d) & 0xFFFFFFFC;
    Cycles(1);
    wGPR(r2, MemRead32(a));
    LoadInterlock(prev, WideBus(a) == 0b0);
    LastOp = 0b001
}

function execute_IN_B (r1 : bits(5), r2 : bits(5), d : bits(16)) -> unit = {
    Fetch();
    let a = Addr(r1, d);
    Cycles(3);
    wGPR(r2, ZeroExtend(IoRead8(a), 32));
    LastOp = 0b011
}

function execute_IN_H (r1 : bits(5), r2 : bits(5), d : bits(16)) -> unit = {
    Fetch();
    let a = Addr(r1, d) & 0xFFFFFFFE;
    Cycles(3);
    wGPR(r2, ZeroExtend(IoRead16(a), 32));
    LastOp = 0b011
}

function execute_IN_W (r1 : bits(5), r2 : bits(5), d : bits(16)) -> unit = {
    Fetch();
    let a = Addr(r1, d) & 0xFFFFFFFC;
    if WideBus(a) == 0b1 then Cycles(3) else Cycles(5);
    wGPR(r2, IoRead32(a));
    LastOp = 0b011
}

function execute_ST_B (r1 : bits(5), r2 : bits(5), d : bits(16)) -> unit = {
    Fetch();
    let prev = LastOp;
    let a = Addr(r1, d);
    Cycles(1);
    MemWrite8(a, rGPR(r2)[7 .. 0]);
    RepeatInterlock(prev, 0b110, false);
    LastOp = RepeatKind(prev, 0b010, 0b110)
}

function execute_ST_H (r1 : bits(5), r2 : bits(5), d : bits(16)) -> unit = {
    Fetch();
    let prev = LastOp;
    let a = Addr(r1, d) & 0xFFFFFFFE;
    Cycles(1);
    MemWrite16(a, rGPR(r2)[15 .. 0]);
    RepeatInterlock(prev, 0b110, false);
    LastOp = RepeatKind(prev, 0b010, 0b110)
}

function execute_ST_W (r1 : bits(5), r2 : bits(5), d : bits(16)) -> unit = {
    Fetch();
    let prev = LastOp;
    let a = Addr(r1, d) & 0xFFFFFFFC;
    Cycles(1);
    MemWrite32(a, rGPR(r2));
    RepeatInterlock(prev, 0b110, WideBus(a) == 0b0);
    LastOp = RepeatKind(prev, 0b010, 0b110)
}

function execute_OUT_B (r1 : bits(5), r2 : bits(5), d : bits(16)) -> unit = {
    Fetch();
    let prev = LastOp;
    let a = Addr(r1, d);
    Cycles(1);
    IoWrite8(a, rGPR(r2)[7 .. 0]);
    RepeatInterlock(prev, 0b111, false);
    LastOp = RepeatKind(prev, 0b100, 0b111)
}

function execute_OUT_H (r1 : bits(5), r2 : bits(5), d : bits(16)) -> unit = {
    Fetch();
    let prev = LastOp;
    let a = Addr(r1, d) & 0xFFFFFFFE;
    Cycles(1);
    IoWrite16(a, rGPR(r2)[15 .. 0]);
    RepeatInterlock(prev, 0b111, false);
    LastOp = RepeatKind(prev, 0b100, 0b111)
}

function execute_OUT_W (r1 : bits(5), r2 : bits(5), d : bits(16)) -> unit = {
    Fetch();
    let prev = LastOp;
    let a = Addr(r1, d) & 0xFFFFFFFC;
    Cycles(1);
    IoWrite32(a, rGPR(r2));
    RepeatInterlock(prev, 0b111, WideBus(a) == 0b0);
    LastOp = RepeatKind(prev, 0b100, 0b111)
}

/** CAXI: the flags of reg2 minus the lock word; the lock word becomes r30
   when they are equal and is written back unchanged otherwise, and reg2
   gets the lock word. */

function execute_CAXI (r1 : bits(5), r2 : bits(5), d : bits(16)) -> unit = {
    Fetch();
    LastOp = 0b000;
    let a = Addr(r1, d) & 0xFFFFFFFC;
    if WideBus(a) == 0b1 then Cycles(22) else Cycles(26);
    let lock = MemRead32(a);
    let v = rGPR(r2);
    let r = SubF(v, lock);
    MemWrite32(a, if r == 0x00000000 then rGPR(0b11110) else lock);
    wGPR(r2, lock)
}

/** Bit strings. A search (sub-opcodes 0 to 3: bit 1 the bit looked for,
   bit 0 downward) reads the word at r30 and looks from bit r27 for at most
   r28 bits, counting the skipped bits in r29: found, r30 and r27 point to
   the bit before it (in the search direction) and Z is cleared; at the end
   of the string Z is set; otherwise the instruction goes on with the next
   word. A zero length sets Z only. */

val BitAt : (bits(32), bits(32)) -> bits(32)

function BitAt (x, n) = sail_shiftright(x, unsigned(n[4 .. 0])) & 0x00000001

val Min32 : (bits(32), bits(32)) -> bits(32)

function Min32 (a, b) = if unsigned(a) < unsigned(b) then a else b

function execute_SEARCH (one : bits(1), down : bits(1)) -> unit = {
    Fetch();
    LastOp = 0b000;
    let len = rGPR(0b11100);
    let b = ZeroExtend(rGPR(0b11011)[4 .. 0], 32);
    let src = rGPR(0b11110) & 0xFFFFFFFC;
    let data = MemRead32(src);
    if len == 0x00000000 then {
        Z = 0b1;
        if down == 0b1 then Cycles(15) else Cycles(13)
    } else {
        let x = if one == 0b1 then data else not_vec(data);
        let m = if down == 0b1 then x & sail_shiftright(0xFFFFFFFF, 31 - unsigned(b))
            else x & sail_shiftleft(0xFFFFFFFF, unsigned(b));
        let lowest = if down == 0b1 then m else m & (0x00000000 - m);
        let p : bits(32) = get_slice_int(32, 31 - count_leading_zeros(lowest), 0);
        let sk = if down == 0b1 then b - p else p - b;
        let found = m != 0x00000000 & unsigned(sk) < unsigned(len);
        let avail = if down == 0b1 then b + 0x00000001 else 0x00000020 - b;
        let k = if found then sk else Min32(len, avail);
        let left = len - k;
        wGPR(0b11100, left);
        wGPR(0b11101, rGPR(0b11101) + k);
        let wrap = if found then (if down == 0b1 then p == 0x0000001F else p == 0x00000000) else k == avail;
        let nb = if found then (if down == 0b1 then p + 0x00000001 else p - 0x00000001)
            else (if down == 0b1 then b - k else b + k);
        let up = if found then down == 0b1 else down == 0b0;
        wGPR(0b11011, nb & 0x0000001F);
        wGPR(0b11110, if wrap then (if up then src + 0x00000004 else src - 0x00000004) else src);
        if found then {
            Z = 0b0;
            if down == 0b1 then Cycles(26) else Cycles(29)
        } else if left == 0x00000000 then {
            Z = 0b1;
            if down == 0b1 then Cycles(28) else Cycles(29)
        } else {
            Cycles(3);
            BranchTo(PC, BranchType_JMP)
        }
    }
}

/** The arithmetic bit-string instructions (sub-opcodes 8 to 15: bits 1 and
   0 OR, AND, XOR, MOV; bit 2 the NOT source forms) combine r28 bits of the
   source at r30 bit r27 into the destination at r29 bit r26, upward, one
   destination word each time they run: the source word, the destination
   word and the next source word are read, the destination word written,
   and the source seen bit by bit is the destination word when they are
   the same word. A zero length only masks the offsets and addresses. */

function execute_BITOP (inv : bits(1), op : bits(2)) -> unit = {
    Fetch();
    LastOp = 0b000;
    let len = rGPR(0b11100);
    let db = ZeroExtend(rGPR(0b11010)[4 .. 0], 32);
    let sb = ZeroExtend(rGPR(0b11011)[4 .. 0], 32);
    let dst = rGPR(0b11101) & 0xFFFFFFFC;
    let src = rGPR(0b11110) & 0xFFFFFFFC;
    let s0 = MemRead32(src);
    let d0 = MemRead32(dst);
    let s1 = MemRead32(src + 0x00000004);
    let n = Min32(len, 0x00000020 - db);
    let a0 = src == dst;
    let a1 = src + 0x00000004 == dst;
    var d : bits(32) = d0;
    foreach (i from 0 to 31) {
        let iv : bits(32) = get_slice_int(32, i, 0);
        if unsigned(iv) < unsigned(n) then {
            let sp = sb + iv;
            let hi = unsigned(sp) >= 32;
            let w = if hi then (if a1 then d else s1) else (if a0 then d else s0);
            let s = xor_vec(BitAt(w, sp), ZeroExtend(inv, 32));
            let mk = sail_shiftleft(0x00000001, unsigned((db + iv)[4 .. 0]));
            let sv = sail_shiftleft(s, unsigned((db + iv)[4 .. 0]));
            d = if op == 0b00 then d | sv
                else if op == 0b01 then (if s == 0x00000000 then d & not_vec(mk) else d)
                else if op == 0b10 then xor_vec(d, sv)
                else (d & not_vec(mk)) | sv
        }
    };
    MemWrite32(dst, d);
    if len == 0x00000000 then {
        wGPR(0b11010, db);
        wGPR(0b11011, sb);
        wGPR(0b11101, dst);
        wGPR(0b11110, src);
        Cycles(14)
    } else {
        let left = len - n;
        let se = sb + n;
        let de = db + n;
        wGPR(0b11100, left);
        wGPR(0b11010, de & 0x0000001F);
        wGPR(0b11011, se & 0x0000001F);
        wGPR(0b11101, if de == 0x00000020 then dst + 0x00000004 else dst);
        wGPR(0b11110, if unsigned(se) >= 32 then src + 0x00000004 else src);
        let two = unsigned(se) > 32;
        if left == 0x00000000 then {
            if two then Cycles(34) else Cycles(32)
        } else {
            if two then Cycles(8) else Cycles(6);
            BranchTo(PC, BranchType_JMP)
        }
    }
}

/** Floating point, single precision in the general registers. A
   denormal, NaN or infinite operand raises the reserved operand exception;
   an exception sets its PSW flag first and restarts the instruction. */

val FpExp : bits(32) -> bits(8)

function FpExp (x) = x[30 .. 23]

val FpZero : bits(32) -> bool

function FpZero (x) = (x & 0x7FFFFFFF) == 0x00000000

val Reserved : bits(32) -> bool

function Reserved (x) = not_bool(FpZero(x)) & (FpExp(x) == 0x00 | FpExp(x) == 0xFF)

val FpExc : (bits(6), bits(16)) -> unit

function FpExc (f, code) = {
    FPF = FPF | f;
    TakeException(0xFFFFFF60, code, PC)
}

val FpFlags : bits(32) -> unit

function FpFlags (r) = {
    let neg = not_bool(FpZero(r)) & r[31] == bitone;
    OV = 0b0;
    Z = Bit(FpZero(r));
    S = Bit(neg);
    CY = Bit(neg)
}

/** Whether `r`, `a` op `b` rounded to single, is inexact: a sum is exact in
   double when the exponents are at most 24 apart (further apart, with
   neither operand zero, the single is inexact), a product always is, and a
   quotient is exact when `r` times the divisor is the dividend. */

val Inexact : (int, bits(32), bits(32), bits(32)) -> bool

function Inexact (k, a, b, r) = {
    let a64 = F32to64(a);
    let b64 = F32to64(b);
    let r64 = F32to64(r);
    if k == 3 then F64(2, r64, b64) != a64
    else if k == 2 then F64(2, a64, b64) != r64
    else {
        let ea = FpExp(a);
        let eb = FpExp(b);
        let gap = if unsigned(ea) >= unsigned(eb) then ea - eb else eb - ea;
        let far = not_bool(FpZero(a)) & not_bool(FpZero(b)) & unsigned(gap) > 24;
        far | F64(k, a64, b64) != r64
    }
}

/** Whether `r`, rounded to the smallest normal, is tiny before rounding
   with an unbounded exponent (SoftFloat's tininess after rounding): the
   exact product or quotient, which double holds close enough, is below
   2^-126. A sum of singles is a multiple of 2^-149, never in that gap. */

val Tiny : (int, bits(32), bits(32), bits(32)) -> bool

function Tiny (k, a, b, r) =
    if k < 2 | (r & 0x7FFFFFFF) != 0x00800000 then false
    else unsigned(F64(k, F32to64(a), F32to64(b)) & 0x7FFFFFFFFFFFFFFF) < unsigned(0x3810000000000000)

/** ADDF.S, SUBF.S, MULF.S, DIVF.S: reg2 = reg2 op reg1, rounded to
   nearest. A divisor of zero raises the zero division exception (0 / 0 the
   invalid operation one). An overflow stores the result scaled by 2^-192
   (the exact value in double, scaled, rounded to single) and raises the
   overflow exception; an underflow stores a zero of the result's sign and
   sets FUD and FPR. */

val FpArith : (int, bits(5), bits(5)) -> unit

function FpArith (k, r1, r2) = {
    let b = rGPR(r1);
    let a = rGPR(r2);
    if Reserved(a) | Reserved(b) then FpExc(0b100000, 0xFF60)
    else if k == 3 & FpZero(b) then {
        if FpZero(a) then FpExc(0b010000, 0xFF70) else FpExc(0b001000, 0xFF68)
    } else {
        let r = F32(k, a, b);
        let ix = Inexact(k, a, b, r);
        if FpExp(r) == 0xFF then {
            let e = F64to32(F64(2, F64(k, F32to64(a), F32to64(b)), 0x33F0000000000000));
            wGPR(r2, e);
            FpFlags(e);
            FpExc(0b000101, 0xFF64)
        } else if (FpExp(r) == 0x00 & (not_bool(FpZero(r)) | ix)) | Tiny(k, a, b, r) then {
            let z = r & 0x80000000;
            FPF = FPF | 0b000011;
            wGPR(r2, z);
            FpFlags(z)
        } else {
            if ix then FPF = FPF | 0b000001;
            wGPR(r2, r);
            FpFlags(r)
        }
    }
}

function execute_ADDF (r1 : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b101;
    Cycles(9);
    FpArith(0, r1, r2)
}

function execute_SUBF (r1 : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b101;
    Cycles(12);
    FpArith(1, r1, r2)
}

function execute_MULF (r1 : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b101;
    Cycles(8);
    FpArith(2, r1, r2)
}

function execute_DIVF (r1 : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b101;
    Cycles(44);
    FpArith(3, r1, r2)
}

/** CMPF.S: the flags of reg2 against reg1, as numbers (+0 equals -0). */

val FpKey : bits(32) -> bits(32)

function FpKey (x) =
    if FpZero(x) then 0x80000000
    else if x[31] == bitone then not_vec(x)
    else xor_vec(x, 0x80000000)

function execute_CMPF (r1 : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b101;
    let b = rGPR(r1);
    let a = rGPR(r2);
    Cycles(7);
    if Reserved(a) | Reserved(b) then FpExc(0b100000, 0xFF60)
    else {
        let ka = FpKey(a);
        let kb = FpKey(b);
        let lt = unsigned(ka) < unsigned(kb);
        OV = 0b0;
        Z = Bit(ka == kb);
        S = Bit(lt);
        CY = Bit(lt)
    }
}

/** CVT.WS: the integer reg1 as a single, rounded to nearest. */

function execute_CVTWS (r1 : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b101;
    let v = rGPR(r1);
    let r = I32toF32(v);
    if I32toF64(v) != F32to64(r) then FPF = FPF | 0b000001;
    wGPR(r2, r);
    FpFlags(r);
    Cycles(5)
}

/** CVT.SW (rounded to nearest) and TRNC.SW (truncated): a value out of
   the 32-bit range raises the invalid operation exception and leaves reg2;
   CY is kept, Z and S follow the integer. */

val FpToInt : (int, bits(5), bits(5)) -> unit

function FpToInt (t, r1, r2) = {
    let a = rGPR(r1);
    if t == 1 then Cycles(8) else Cycles(9);
    if Reserved(a) then FpExc(0b100000, 0xFF60)
    else if unsigned(FpExp(a)) >= 158 & a != 0xCF000000 then FpExc(0b010000, 0xFF70)
    else {
        let i = F32toI32(a, t);
        if not_bool(FpZero(a)) & I32toF64(i) != F32to64(a) then FPF = FPF | 0b000001;
        wGPR(r2, i);
        OV = 0b0;
        SetZS(i)
    }
}

function execute_CVTSW (r1 : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b101;
    FpToInt(0, r1, r2)
}

function execute_TRNCSW (r1 : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b101;
    FpToInt(1, r1, r2)
}

/** Exception processing for the entry blocks. */

function execute_ENTRY_ILLEGAL () -> unit = {
    LastOp = 0b000;
    Illegal()
}

/** A maskable interrupt of level `l`: saved in EIPC and EIPSW, ECR's low
   half becomes 0xFE00 plus 16 times the level, the level in the PSW one
   above it (15 at most), and the handler is at 0xFFFFFE00 plus 16 times
   the level. */

function execute_ENTRY_INT (l : bits(4)) -> unit = {
    LastOp = 0b000;
    let code = 0xFE @ l @ 0x0;
    EIPC = EntryReturn();
    EIPSW = GetPSW();
    ECR = ECR[31 .. 16] @ code;
    IL = if l == 0xF then 0xF else l + 0x1;
    EP = 0b1;
    ID = 0b1;
    AE = 0b0;
    Cycles(14);
    BranchTo(0xFFFF @ code, BranchType_JMP)
}

/** The NMI: saved in FEPC and FEPSW, ECR's high half 0xFFD0. */

function execute_ENTRY_NMI () -> unit = {
    LastOp = 0b000;
    FEPC = EntryReturn();
    FEPSW = GetPSW();
    ECR = 0xFFD0 @ ECR[15 .. 0];
    NP = 0b1;
    ID = 0b1;
    AE = 0b0;
    Cycles(14);
    BranchTo(0xFFFFFFD0, BranchType_JMP)
}

/** A fatal exception: the code, the PSW and the PC go to 0, 4 and 8, and
   the CPU stops until reset. */

function execute_ENTRY_FATAL (code : bits(16)) -> unit = {
    LastOp = 0b000;
    MemWrite32(0x00000000, 0xFFFF @ code);
    MemWrite32(0x00000004, GetPSW());
    MemWrite32(0x00000008, EntryReturn());
    V810_Fatal()
}

/** The address trap, before the instruction at ADTRE, which it restarts. */

function execute_ENTRY_TRAP () -> unit = {
    LastOp = 0b000;
    Cycles(14);
    TakeException(0xFFFFFFC0, 0xFFC0, EntryReturn())
}

val __DecodeV810 : bits(32) -> unit

scattered function __DecodeV810

function clause __DecodeV810 (0b000000 @ r2 : bits(5) @ r1 : bits(5) @ _ : bits(16)) = execute_MOV(r1, r2)
function clause __DecodeV810 (0b000001 @ r2 : bits(5) @ r1 : bits(5) @ _ : bits(16)) = execute_ADD(r1, r2)
function clause __DecodeV810 (0b000010 @ r2 : bits(5) @ r1 : bits(5) @ _ : bits(16)) = execute_SUB(r1, r2)
function clause __DecodeV810 (0b000011 @ r2 : bits(5) @ r1 : bits(5) @ _ : bits(16)) = execute_CMP(r1, r2)
function clause __DecodeV810 (0b000100 @ r2 : bits(5) @ r1 : bits(5) @ _ : bits(16)) = execute_SHL(r1, r2)
function clause __DecodeV810 (0b000101 @ r2 : bits(5) @ r1 : bits(5) @ _ : bits(16)) = execute_SHR(r1, r2)
function clause __DecodeV810 (0b000110 @ _ : bits(5) @ r1 : bits(5) @ _ : bits(16)) = execute_JMP(r1)
function clause __DecodeV810 (0b000111 @ r2 : bits(5) @ r1 : bits(5) @ _ : bits(16)) = execute_SAR(r1, r2)
function clause __DecodeV810 (0b001000 @ r2 : bits(5) @ r1 : bits(5) @ _ : bits(16)) = execute_MUL(r1, r2)
function clause __DecodeV810 (0b001001 @ r2 : bits(5) @ r1 : bits(5) @ _ : bits(16)) = execute_DIV(r1, r2)
function clause __DecodeV810 (0b001010 @ r2 : bits(5) @ r1 : bits(5) @ _ : bits(16)) = execute_MULU(r1, r2)
function clause __DecodeV810 (0b001011 @ r2 : bits(5) @ r1 : bits(5) @ _ : bits(16)) = execute_DIVU(r1, r2)
function clause __DecodeV810 (0b001100 @ r2 : bits(5) @ r1 : bits(5) @ _ : bits(16)) = execute_OR(r1, r2)
function clause __DecodeV810 (0b001101 @ r2 : bits(5) @ r1 : bits(5) @ _ : bits(16)) = execute_AND(r1, r2)
function clause __DecodeV810 (0b001110 @ r2 : bits(5) @ r1 : bits(5) @ _ : bits(16)) = execute_XOR(r1, r2)
function clause __DecodeV810 (0b001111 @ r2 : bits(5) @ r1 : bits(5) @ _ : bits(16)) = execute_NOT(r1, r2)
function clause __DecodeV810 (0b010000 @ r2 : bits(5) @ i : bits(5) @ _ : bits(16)) = execute_MOV_imm(i, r2)
function clause __DecodeV810 (0b010001 @ r2 : bits(5) @ i : bits(5) @ _ : bits(16)) = execute_ADD_imm(i, r2)
function clause __DecodeV810 (0b010010 @ r2 : bits(5) @ i : bits(5) @ _ : bits(16)) = execute_SETF(i, r2)
function clause __DecodeV810 (0b010011 @ r2 : bits(5) @ i : bits(5) @ _ : bits(16)) = execute_CMP_imm(i, r2)
function clause __DecodeV810 (0b010100 @ r2 : bits(5) @ i : bits(5) @ _ : bits(16)) = execute_SHL_imm(i, r2)
function clause __DecodeV810 (0b010101 @ r2 : bits(5) @ i : bits(5) @ _ : bits(16)) = execute_SHR_imm(i, r2)
function clause __DecodeV810 (0b010111 @ r2 : bits(5) @ i : bits(5) @ _ : bits(16)) = execute_SAR_imm(i, r2)
function clause __DecodeV810 (0b011000 @ _ : bits(5) @ v : bits(5) @ _ : bits(16)) = execute_TRAP(v)
function clause __DecodeV810 (0b011001 @ _ : bits(26)) = execute_RETI()
function clause __DecodeV810 (0b011010 @ _ : bits(26)) = execute_HALT()
function clause __DecodeV810 (0b011100 @ r2 : bits(5) @ id : bits(5) @ _ : bits(16)) = execute_LDSR(id, r2)
function clause __DecodeV810 (0b011101 @ r2 : bits(5) @ id : bits(5) @ _ : bits(16)) = execute_STSR(id, r2)
function clause __DecodeV810 (0b011111 @ _ : bits(5) @ 0b000 @ one : bits(1) @ down : bits(1) @ _ : bits(16)) = execute_SEARCH(one, down)
function clause __DecodeV810 (0b011111 @ _ : bits(5) @ 0b01 @ inv : bits(1) @ op : bits(2) @ _ : bits(16)) = execute_BITOP(inv, op)
function clause __DecodeV810 (0b100 @ c : bits(4) @ d : bits(9) @ _ : bits(16)) = execute_BCOND(c, d)
function clause __DecodeV810 (0b101000 @ r2 : bits(5) @ r1 : bits(5) @ i : bits(16)) = execute_MOVEA(r1, r2, i)
function clause __DecodeV810 (0b101001 @ r2 : bits(5) @ r1 : bits(5) @ i : bits(16)) = execute_ADDI(r1, r2, i)
function clause __DecodeV810 (0b101010 @ d : bits(26)) = execute_JR(d)
function clause __DecodeV810 (0b101011 @ d : bits(26)) = execute_JAL(d)
function clause __DecodeV810 (0b101100 @ r2 : bits(5) @ r1 : bits(5) @ i : bits(16)) = execute_ORI(r1, r2, i)
function clause __DecodeV810 (0b101101 @ r2 : bits(5) @ r1 : bits(5) @ i : bits(16)) = execute_ANDI(r1, r2, i)
function clause __DecodeV810 (0b101110 @ r2 : bits(5) @ r1 : bits(5) @ i : bits(16)) = execute_XORI(r1, r2, i)
function clause __DecodeV810 (0b101111 @ r2 : bits(5) @ r1 : bits(5) @ i : bits(16)) = execute_MOVHI(r1, r2, i)
function clause __DecodeV810 (0b110000 @ r2 : bits(5) @ r1 : bits(5) @ d : bits(16)) = execute_LD_B(r1, r2, d)
function clause __DecodeV810 (0b110001 @ r2 : bits(5) @ r1 : bits(5) @ d : bits(16)) = execute_LD_H(r1, r2, d)
function clause __DecodeV810 (0b110011 @ r2 : bits(5) @ r1 : bits(5) @ d : bits(16)) = execute_LD_W(r1, r2, d)
function clause __DecodeV810 (0b110100 @ r2 : bits(5) @ r1 : bits(5) @ d : bits(16)) = execute_ST_B(r1, r2, d)
function clause __DecodeV810 (0b110101 @ r2 : bits(5) @ r1 : bits(5) @ d : bits(16)) = execute_ST_H(r1, r2, d)
function clause __DecodeV810 (0b110111 @ r2 : bits(5) @ r1 : bits(5) @ d : bits(16)) = execute_ST_W(r1, r2, d)
function clause __DecodeV810 (0b111000 @ r2 : bits(5) @ r1 : bits(5) @ d : bits(16)) = execute_IN_B(r1, r2, d)
function clause __DecodeV810 (0b111001 @ r2 : bits(5) @ r1 : bits(5) @ d : bits(16)) = execute_IN_H(r1, r2, d)
function clause __DecodeV810 (0b111010 @ r2 : bits(5) @ r1 : bits(5) @ d : bits(16)) = execute_CAXI(r1, r2, d)
function clause __DecodeV810 (0b111011 @ r2 : bits(5) @ r1 : bits(5) @ d : bits(16)) = execute_IN_W(r1, r2, d)
function clause __DecodeV810 (0b111100 @ r2 : bits(5) @ r1 : bits(5) @ d : bits(16)) = execute_OUT_B(r1, r2, d)
function clause __DecodeV810 (0b111101 @ r2 : bits(5) @ r1 : bits(5) @ d : bits(16)) = execute_OUT_H(r1, r2, d)
function clause __DecodeV810 (0b111111 @ r2 : bits(5) @ r1 : bits(5) @ d : bits(16)) = execute_OUT_W(r1, r2, d)
function clause __DecodeV810 (0b111110 @ r2 : bits(5) @ r1 : bits(5) @ 0b000000 @ _ : bits(10)) = execute_CMPF(r1, r2)
function clause __DecodeV810 (0b111110 @ r2 : bits(5) @ r1 : bits(5) @ 0b000010 @ _ : bits(10)) = execute_CVTWS(r1, r2)
function clause __DecodeV810 (0b111110 @ r2 : bits(5) @ r1 : bits(5) @ 0b000011 @ _ : bits(10)) = execute_CVTSW(r1, r2)
function clause __DecodeV810 (0b111110 @ r2 : bits(5) @ r1 : bits(5) @ 0b000100 @ _ : bits(10)) = execute_ADDF(r1, r2)
function clause __DecodeV810 (0b111110 @ r2 : bits(5) @ r1 : bits(5) @ 0b000101 @ _ : bits(10)) = execute_SUBF(r1, r2)
function clause __DecodeV810 (0b111110 @ r2 : bits(5) @ r1 : bits(5) @ 0b000110 @ _ : bits(10)) = execute_MULF(r1, r2)
function clause __DecodeV810 (0b111110 @ r2 : bits(5) @ r1 : bits(5) @ 0b000111 @ _ : bits(10)) = execute_DIVF(r1, r2)
function clause __DecodeV810 (0b111110 @ r2 : bits(5) @ r1 : bits(5) @ 0b001011 @ _ : bits(10)) = execute_TRNCSW(r1, r2)

val __EntryV810 : bits(19) -> unit

scattered function __EntryV810

function clause __EntryV810 (0b000 @ _ : bits(16)) = execute_ENTRY_ILLEGAL()
function clause __EntryV810 (0b001 @ _ : bits(12) @ l : bits(4)) = execute_ENTRY_INT(l)
function clause __EntryV810 (0b010 @ _ : bits(16)) = execute_ENTRY_NMI()
function clause __EntryV810 (0b011 @ code : bits(16)) = execute_ENTRY_FATAL(code)
function clause __EntryV810 (0b100 @ _ : bits(16)) = execute_ENTRY_TRAP()
