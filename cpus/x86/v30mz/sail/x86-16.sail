/*!
The 16-bit x86 base shared by relift's real-mode x86 CPUs (8086 and 80186
class): the registers, segmented 20-bit addressing, the ModRM forms, every
common one-byte opcode with the 80186 additions (PUSHA, POPA, BOUND, ENTER,
LEAVE, IMUL by an immediate, PUSH of an immediate, shifts by an immediate,
INS, OUTS), the string instructions with their repeat prefixes, and
interrupts. Part of relift, MIT licensed.

A CPU's model is this file plus its overlays (Model::load_overlay, in
order), generated for one variant: `variant()` is a cut function the
generator fixes to the Variant it runs for, so a base clause can test it
(Has186). An overlay gives its cycle table (the Cost lets, all 0 here), and replaces the
profile functions where the CPU departs from the base behaviour:
RegAddr (a ModRM register form where an address is needed: LEA, LES, LDS;
the base takes INT 6), IntFlags (the PSW bits an interrupt clears), LoadSeg (every segment
register write) and IntVector (the CS and IP of an interrupt vector),
PSW_read and PSW_write (bits 12 to 15), ShiftSix (field 6 of the shift
group; the base shifts left), Grp3One (field 1 of F6/F7; the base tests),
Grp4Byte (whether FE runs FF's word forms for its fields 2 to 6; the base
takes INT 6), Grp4Seven (field 7 of FE/FF; the base takes INT 6), MulFlags,
DaaV and AaaFlags (the flags the manuals leave undefined; the base keeps
them), and the decode clauses of the opcodes the 80186 has no instruction
for (0F, 63 to 67, F1: INT 6 in the base) and of the ESC opcodes D8 to DF
(the base decodes their ModRM operand and does nothing). Nothing here
knows a machine's bus: its width and wait states are the per-CPU layer's.

Much of the semantics and the flag rules were ported from the V30MZ core of
ares (component/processor/v30mz, ISC licence, Copyright (c) 2004-2025 ares
team, Near et al; see the notice at the end of this file), and follow the
8086 and 80186 manuals where ares departs from them for the V30MZ.

State: AX CX DX BX SP BP SI DI, the segment registers ES CS SS DS, the
flags CY P AC Z S BRK IE DIR V, and REP, 1 while a repeated string
instruction goes on: its next round charges no prefix clocks. PC is the
instruction's IP and CSB its code segment, both known at lift time (the
block address is CSB:PC); CS holds the same value at run time.

The prefix bytes (26 2E 36 3E segment overrides, F0 LOCK, F2 F3 repeat)
come before the opcode, and the decoder gives what they leave as lift-time
values: the segment register of the last override (SegOf), PreRep (0 none, 1 F2,
2 F3; the last wins) and PreReps (the number of repeat prefixes, each
Cost_REP_PREFIX clocks, charged before the instruction's own and kept out
of Clk, so the clock counts of every access stay lift-time constants).

Every bus access is a cut call of one byte with the clock count of the
model so far: MemRead and MemWrite take a segment register number (SR_*;
SR_ABS for no segment) and an offset, and the per-CPU side turns them into
an address (in real mode the register times 16 plus the offset, modulo
1 MiB; a word's second byte is at the offset plus 1 modulo 64 KiB);
MemFetch takes SR_CS and the IP; PortRead and PortWrite take the port. The per-CPU
layer adds the clocks of the bus itself. Cycles gives the clocks the model
counts; SpendIf charges clocks under a run-time condition outside Clk.
BranchAt is a control transfer to CS:IP (as a 32-bit value) at the clock so
far; an instruction without one goes on to the next. Decide marks a
run-time condition whose taken path has bus accesses (INTO, BOUND, a
division that faults, a repeated string instruction with CX not 0): it
lifts as two blocks. Again says a repeated string instruction runs once
more. V30_Halt is HLT, for the per-CPU layer. GetR8, SetR8, GetR16, SetR16,
GetSeg and SetSeg are the registers by their number (known at lift time),
SegOf the segment register number the override prefix names (its argument
when there is none), known at lift time.
*/

default Order dec

$include <prelude.sail>

union exception = {
    Error_Undefined : unit
}

register AX : bits(16)
register CX : bits(16)
register DX : bits(16)
register BX : bits(16)
register SP : bits(16)
register BP : bits(16)
register SI : bits(16)
register DI : bits(16)
register ES : bits(16)
register CS : bits(16)
register SS : bits(16)
register DS : bits(16)
register CY : bits(1)
register P : bits(1)
register AC : bits(1)
register Z : bits(1)
register S : bits(1)
register BRK : bits(1)
register IE : bits(1)
register DIR : bits(1)
register V : bits(1)
register REP : bits(1)
register PC : bits(16)

/** Lift-time values of the model. */
register CSB : bits(16)
register PreRep : bits(2)
register PreReps : int
register FetchAddr : bits(16)
register Clk : int
register ModF : bits(2)
register RegF : bits(3)
register Rm : bits(3)
register UseAddr : bits(1)
register EASeg : bits(3)
register EAOff : bits(16)

enum BranchType = {BranchType_JMP, BranchType_CALL, BranchType_RET}

/** The CPU a template is generated for, fixed at lift time (`variant()`).
   Later variants go at the end. */
enum Variant = {V8086, V80186, V30, V30MZ, V286, V386_16}

val variant : unit -> Variant

/** Whether the 80186 forms exist (every variant but the 8086). */

val Has186 : unit -> bool

function Has186 () = match variant() {
    V8086 => false,
    _ => true
}

val MemFetch : (bits(3), bits(16), int) -> bits(8)

val MemRead : (bits(3), bits(16), bits(1), int) -> bits(8)

val MemWrite : (bits(3), bits(16), bits(8), bits(1), int) -> unit

val PortRead : (bits(16), bits(1), int) -> bits(8)

val PortWrite : (bits(16), bits(8), bits(1), int) -> unit

val SpendIf : (bool, int, int) -> unit

val Cycles : int -> unit

val BranchAt : (bits(32), BranchType, int) -> unit

val Decide : bool -> bool

val Again : bool -> unit

val V30_Halt : unit -> unit

val GetR8 : bits(3) -> bits(8)

val SetR8 : (bits(3), bits(8)) -> unit

val GetR16 : bits(3) -> bits(16)

val SetR16 : (bits(3), bits(16)) -> unit

val GetSeg : bits(3) -> bits(16)

val SetSeg : (bits(3), bits(16)) -> unit

val SegOf : bits(3) -> bits(3)

val mult_bits = pure "mult_bits" : forall 'n. (bits('n), bits('n)) -> bits('n)

val ZeroExtend : forall 'n 'm, 'm >= 'n. (bits('n), int('m)) -> bits('m)

function ZeroExtend (x, m) = sail_zero_extend(x, m)

val SignExtend : forall 'n 'm, 'm >= 'n. (bits('n), int('m)) -> bits('m)

function SignExtend (x, m) = sail_sign_extend(x, m)

val Bit : bool -> bits(1)

function Bit (b) = if b then 0b1 else 0b0

/** 1 when x has an even number of set bits. */

val Parity8 : bits(8) -> bits(1)

function Parity8 (x) = {
    let a : bits(4) = xor_vec(x[7 .. 4], x[3 .. 0]);
    let b : bits(2) = xor_vec(a[3 .. 2], a[1 .. 0]);
    not_vec(xor_vec([b[1]], [b[0]]))
}

/** Operands of 1, 2 or 4 bytes held in a value of any width (16 bits in
   the base, 32 in a variant with 32-bit operands), zero above their size.
   The operand helpers below are generic in that width; the size is known
   at lift time, so the branches of the other sizes generate nothing. */

val Tr : forall 'n. (bits('n), int) -> bits('n)

function Tr (x, sz) = if sz == 1 then ZeroExtend(x[7 .. 0], length(x)) else if 8 * sz == length(x) then x else ZeroExtend(x[15 .. 0], length(x))

val Sx : forall 'n. (bits('n), int) -> bits('n)

function Sx (x, sz) = if sz == 1 then SignExtend(x[7 .. 0], length(x)) else if 8 * sz == length(x) then x else SignExtend(x[15 .. 0], length(x))

val Msb : forall 'n. (bits('n), int) -> bits(1)

function Msb (x, sz) = if sz == 1 then [x[7]] else if sz == 2 then [x[15]] else [x[31]]

val Msb2 : forall 'n. (bits('n), int) -> bits(1)

function Msb2 (x, sz) = if sz == 1 then [x[6]] else if sz == 2 then [x[14]] else [x[30]]

/** The cycle table: clocks the model counts at each step, by name. The
   base has none; a CPU's overlay gives its own. */

let Cost_AAA : int = 0
let Cost_AAD : int = 0
let Cost_AAM : int = 0
let Cost_ALU_AI : int = 0
let Cost_ALU_RM : int = 0
let Cost_BOUND : int = 0
let Cost_CALL : int = 0
let Cost_CALLF : int = 0
let Cost_CBW : int = 0
let Cost_CMC : int = 0
let Cost_CMPS : int = 0
let Cost_CWD : int = 0
let Cost_DAA : int = 0
let Cost_DAS : int = 0
let Cost_DEC_R : int = 0
let Cost_DIVI16 : int = 0
let Cost_DIVI8 : int = 0
let Cost_DIVU16 : int = 0
let Cost_DIVU8 : int = 0
let Cost_EA_PAIR : int = 0
let Cost_EA_REG : int = 0
let Cost_ENTER : int = 0
let Cost_ENTER_1 : int = 0
let Cost_ENTER_NEST : int = 0
let Cost_ENTER_ONE : int = 0
let Cost_FLAG : int = 0
let Cost_GRP1 : int = 0
let Cost_GRP3 : int = 0
let Cost_GRP3_1 : int = 0
let Cost_GRP3_2 : int = 0
let Cost_GRP3_3 : int = 0
let Cost_GRP3_4 : int = 0
let Cost_GRP3_5 : int = 0
let Cost_GRP4 : int = 0
let Cost_GRP4_1 : int = 0
let Cost_GRP4_2 : int = 0
let Cost_GRP4_3 : int = 0
let Cost_GRP4_4 : int = 0
let Cost_GRP4_5 : int = 0
let Cost_GRP4_6 : int = 0
let Cost_HLT : int = 0
let Cost_IMUL_I : int = 0
let Cost_IN : int = 0
let Cost_IN_DONE : int = 0
let Cost_INC_R : int = 0
let Cost_INT : int = 0
let Cost_INT3 : int = 0
let Cost_INTO : int = 0
let Cost_INTO_1 : int = 0
let Cost_IN_DX : int = 0
let Cost_IRET : int = 0
let Cost_IRQ : int = 0
let Cost_JCC : int = 0
let Cost_JCC_1 : int = 0
let Cost_JCXZ : int = 0
let Cost_JCXZ_1 : int = 0
let Cost_JMP : int = 0
let Cost_JMPF : int = 0
let Cost_LAHF : int = 0
let Cost_LEA : int = 0
let Cost_LEAVE : int = 0
let Cost_LOOP : int = 0
let Cost_LOOP_TAKEN : int = 0
let Cost_LOOPCC : int = 0
let Cost_LSEG : int = 0
let Cost_MOV_MS : int = 0
let Cost_MOV_RI16 : int = 0
let Cost_MOV_RI8 : int = 0
let Cost_MOV_RM : int = 0
let Cost_MOV_SM : int = 0
let Cost_NOP1 : int = 0
let Cost_ESC : int = 0
let Cost_OUT : int = 0
let Cost_OUT_DX : int = 0
let Cost_POPA : int = 0
let Cost_POPF : int = 0
let Cost_POP_M : int = 0
let Cost_POP_SEG : int = 0
let Cost_PUSHA : int = 0
let Cost_PUSHF : int = 0
let Cost_PUSH_SEG : int = 0
let Cost_REP_PREFIX : int = 0
let Cost_RET : int = 0
let Cost_RETF : int = 0
let Cost_RETF_IMM : int = 0
let Cost_SAHF : int = 0
let Cost_SALC : int = 0
let Cost_SHIFT : int = 0
let Cost_SHIFT1 : int = 0
let Cost_STOS : int = 0
let Cost_STRING : int = 0
let Cost_TEST_AI : int = 0
let Cost_TEST_RM : int = 0
let Cost_TRAP : int = 0
let Cost_WAIT : int = 0
let Cost_XCHG_A : int = 0
let Cost_XCHG_A_1 : int = 0
let Cost_XCHG_RM : int = 0
let Cost_XLAT : int = 0

/** The clock. */

val Wait : int -> unit

function Wait (n) = {
    Clk = Clk + n
}

val Done : unit -> unit

function Done () = Cycles(Clk)

val Tick : int -> unit

function Tick (n) = Wait(n)

/** The segment registers by number, as MemRead, MemWrite and MemFetch take
   them: ES CS SS DS (4 and 5 are FS and GS where a variant has them), and
   SR_ABS, no segment (base 0), for the interrupt vector table. */

let SR_ES : bits(3) = 0b000
let SR_CS : bits(3) = 0b001
let SR_SS : bits(3) = 0b010
let SR_DS : bits(3) = 0b011
let SR_ABS : bits(3) = 0b111

/** Instruction bytes. */

val Imm8 : unit -> bits(8)

function Imm8 () = {
    let v = MemFetch(SR_CS, FetchAddr, Clk);
    FetchAddr = FetchAddr + 0x0001;
    v
}

val Imm16 : unit -> bits(16)

function Imm16 () = {
    let lo = Imm8();
    let hi = Imm8();
    hi @ lo
}

val ImmSz : int -> bits(16)

function ImmSz (sz) = if sz == 1 then ZeroExtend(Imm8(), 16) else Imm16()

val NextIP : unit -> bits(16)

function NextIP () = FetchAddr

/** Memory and ports, at the clock so far. */

val RdB : (bits(3), bits(16)) -> bits(16)

function RdB (seg, off) = ZeroExtend(MemRead(seg, off, 0b0, Clk), 16)

val RdW : (bits(3), bits(16)) -> bits(16)

function RdW (seg, off) = {
    let lo = MemRead(seg, off, 0b0, Clk);
    let hi = MemRead(seg, off + 0x0001, 0b1, Clk);
    hi @ lo
}

val Rd : (bits(3), bits(16), int) -> bits(16)

function Rd (seg, off, sz) = if sz == 1 then RdB(seg, off) else RdW(seg, off)

val Wr : (bits(3), bits(16), bits(16), int) -> unit

function Wr (seg, off, v, sz) = {
    MemWrite(seg, off, v[7 .. 0], 0b0, Clk);
    if sz == 2 then MemWrite(seg, off + 0x0001, v[15 .. 8], 0b1, Clk)
}

val PIn : (bits(16), int) -> bits(16)

function PIn (port, sz) = {
    let lo = PortRead(port, 0b0, Clk);
    if sz == 1 then ZeroExtend(lo, 16) else {
        let hi = PortRead(port + 0x0001, 0b1, Clk);
        hi @ lo
    }
}

val POut : (bits(16), bits(16), int) -> unit

function POut (port, v, sz) = {
    PortWrite(port, v[7 .. 0], 0b0, Clk);
    if sz == 2 then PortWrite(port + 0x0001, v[15 .. 8], 0b1, Clk)
}

val Push : bits(16) -> unit

function Push (v) = {
    SP = SP - 0x0002;
    Wr(SR_SS, SP, v, 2)
}

val Pop : unit -> bits(16)

function Pop () = {
    let v = RdW(SR_SS, SP);
    SP = SP + 0x0002;
    v
}

/** The registers by their 3-bit numbers: AL CL DL BL AH CH DH BH, AX CX DX
   BX SP BP SI DI, and the segment registers ES CS SS DS (SR_*). */

val R8 : bits(3) -> bits(8)

function R8 (i) = GetR8(i)

val R8_write : (bits(3), bits(8)) -> unit

function R8_write (i, v) = SetR8(i, v)

val R16 : bits(3) -> bits(16)

function R16 (i) = GetR16(i)

val R16_write : (bits(3), bits(16)) -> unit

function R16_write (i, v) = SetR16(i, v)

val Rsz : (bits(3), int) -> bits(16)

function Rsz (i, sz) = if sz == 1 then ZeroExtend(R8(i), 16) else R16(i)

val Rsz_write : (bits(3), bits(16), int) -> unit

function Rsz_write (i, v, sz) = if sz == 1 then R8_write(i, v[7 .. 0]) else R16_write(i, v)

val SegR : bits(3) -> bits(16)

function SegR (i) = GetSeg(i)

/** Every write of a segment register (MOV, POP, LES and LDS, far JMP, CALL
   and RET, IRET, interrupt entry) goes through LoadSeg, a profile function:
   in real mode it only writes the register; a protected-mode variant loads
   the descriptor. */

val LoadSeg : (bits(3), bits(16)) -> unit

function LoadSeg (i, v) = SetSeg(i, v)

/** The segment register of an access whose default is d: the override
   prefix's, when there is one. */

val Seg : bits(3) -> bits(3)

function Seg (d) = SegOf(d)

/** The accumulator of 1, 2 or 4 bytes (4: DX:AX). */

val Acc : int -> bits(16)

function Acc (sz) = if sz == 1 then ZeroExtend(AX[7 .. 0], 16) else AX

val Acc_write : (bits(16), int) -> unit

function Acc_write (v, sz) = if sz == 1 then AX = AX[15 .. 8] @ v[7 .. 0] else AX = v

/** The PSW. */

val PSW_read : unit -> bits(16)

function PSW_read () = 0b1111 @ V @ DIR @ IE @ BRK @ S @ Z @ 0b0 @ AC @ 0b0 @ P @ 0b1 @ CY

val PSW_write : bits(16) -> unit

function PSW_write (v) = {
    CY = [v[0]];
    P = [v[2]];
    AC = [v[4]];
    Z = [v[6]];
    S = [v[7]];
    BRK = [v[8]];
    IE = [v[9]];
    DIR = [v[10]];
    V = [v[11]]
}

/** The ModRM byte: ModF, RegF and Rm, and for a memory operand its segment
   and offset (EASeg, EAOff). force takes the register forms as addresses,
   as ares does for LEA, LES and LDS. */

val Invalid : unit -> unit

val Shift : forall 'n. (bits(3), bits('n), bits(5), int) -> bits('n)

/** The profile functions (see the head of this file). */

val RegAddr : bits(3) -> unit

function RegAddr (r) = Invalid()

val IntFlags : unit -> unit

function IntFlags () = {
    IE = 0b0;
    BRK = 0b0
}

val ShiftSix : forall 'n. (bits('n), bits(5), int) -> bits('n)

function ShiftSix (x, n, sz) = Shift(0b100, x, n, sz)

val MulFlags : unit -> unit

function MulFlags () = ()

val DaaV : bits(1) -> unit

function DaaV (v) = ()

val AaaFlags : bool -> unit

function AaaFlags (adj) = ()

val Grp4Byte : unit -> bool

function Grp4Byte () = false

val ModRM : bool -> unit

function ModRM (force) = {
    let m = Imm8();
    ModF = m[7 .. 6];
    RegF = m[5 .. 3];
    Rm = m[2 .. 0];
    UseAddr = Bit(m[7 .. 6] != 0b11);
    if m[7 .. 6] == 0b00 & m[2 .. 0] == 0b110 then {
        EASeg = Seg(SR_DS);
        EAOff = Imm16()
    } else if m[7 .. 6] == 0b11 then {
        if force then {
            UseAddr = 0b1;
            RegAddr(m[2 .. 0])
        }
    } else {
        match m[2 .. 0] {
            0b000 => { EASeg = Seg(SR_DS); EAOff = BX + SI; Tick(Cost_EA_PAIR) },
            0b001 => { EASeg = Seg(SR_DS); EAOff = BX + DI; Tick(Cost_EA_PAIR) },
            0b010 => { EASeg = Seg(SR_SS); EAOff = BP + SI; Tick(Cost_EA_PAIR) },
            0b011 => { EASeg = Seg(SR_SS); EAOff = BP + DI; Tick(Cost_EA_PAIR) },
            0b100 => { EASeg = Seg(SR_DS); EAOff = SI },
            0b101 => { EASeg = Seg(SR_DS); EAOff = DI },
            0b110 => { EASeg = Seg(SR_SS); EAOff = BP },
            0b111 => { EASeg = Seg(SR_DS); EAOff = BX }
        };
        if m[7 .. 6] == 0b01 then EAOff = EAOff + SignExtend(Imm8(), 16)
        else if m[7 .. 6] == 0b10 then EAOff = EAOff + Imm16()
    }
}

val GetReg : int -> bits(16)

function GetReg (sz) = Rsz(RegF, sz)

val SetReg : (bits(16), int) -> unit

function SetReg (v, sz) = Rsz_write(RegF, v, sz)

val GetMem : (int, bits(16)) -> bits(16)

function GetMem (sz, off) = if UseAddr == 0b0 then Rsz(Rm, sz) else Rd(EASeg, EAOff + off, sz)

val SetMem : (bits(16), int) -> unit

function SetMem (v, sz) = if UseAddr == 0b0 then Rsz_write(Rm, v, sz) else Wr(EASeg, EAOff, v, sz)

/** Flags and the ALU. */

val SetSZP : forall 'n. (bits('n), int) -> unit

function SetSZP (r, sz) = {
    P = Parity8(r[7 .. 0]);
    Z = Bit(Tr(r, sz) == sail_zeros(length(r)));
    S = Msb(r, sz)
}

val Add : forall 'n. (bits('n), bits('n), bits(1), int) -> bits('n)

function Add (x, y, c, sz) = {
    let w : int = length(x);
    let r32 = ZeroExtend(x, 2 * w) + ZeroExtend(y, 2 * w) + ZeroExtend(c, 2 * w);
    let r = Tr(r32[w - 1 .. 0], sz);
    CY = if sz == 1 then Bit(r32[16 .. 8] != 0b000000000) else if sz == 2 then [r32[16]] else [r32[32]];
    AC = [xor_vec(xor_vec(x, y), r32[w - 1 .. 0])[4]];
    SetSZP(r, sz);
    V = Msb(xor_vec(r, x) & xor_vec(r, y), sz);
    r
}

val Sub : forall 'n. (bits('n), bits('n), bits(1), int) -> bits('n)

function Sub (x, y, c, sz) = {
    let w : int = length(x);
    let r32 = ZeroExtend(x, 2 * w) - ZeroExtend(y, 2 * w) - ZeroExtend(c, 2 * w);
    let r = Tr(r32[w - 1 .. 0], sz);
    CY = [r32[2 * w - 1]];
    AC = [xor_vec(xor_vec(x, y), r32[w - 1 .. 0])[4]];
    SetSZP(r, sz);
    V = Msb(xor_vec(x, y) & xor_vec(x, r), sz);
    r
}

val Logic : forall 'n. (bits('n), int) -> bits('n)

function Logic (r, sz) = {
    let t = Tr(r, sz);
    CY = 0b0;
    AC = 0b0;
    V = 0b0;
    SetSZP(t, sz);
    t
}

/** ADD OR ADC SBB AND SUB XOR CMP by their 3-bit number; CMP gives x
   back. */

val Alu : forall 'n. (bits(3), bits('n), bits('n), int) -> bits('n)

function Alu (op, x, y, sz) = match op {
    0b000 => Add(x, y, 0b0, sz),
    0b001 => Logic(x | y, sz),
    0b010 => Add(x, y, CY, sz),
    0b011 => Sub(x, y, CY, sz),
    0b100 => Logic(x & y, sz),
    0b101 => Sub(x, y, 0b0, sz),
    0b110 => Logic(xor_vec(x, y), sz),
    0b111 => {
        let r = Sub(x, y, 0b0, sz);
        x
    }
}

/** The sign bit of an operand of size sz, in a value of width w. */

val SignOf : forall 'w. (int('w), int) -> bits('w)

function SignOf (w, sz) = if sz == 1 then ZeroExtend(0x80, w) else if sz == 2 then ZeroExtend(0x8000, w) else ZeroExtend(0x80000000, w)

val Inc : forall 'n. (bits('n), int) -> bits('n)

function Inc (x, sz) = {
    let r = Tr(x + ZeroExtend(0b1, length(x)), sz);
    AC = Bit(x[3 .. 0] == 0xF);
    SetSZP(r, sz);
    V = Bit(r == SignOf(length(x), sz));
    r
}

val Dec : forall 'n. (bits('n), int) -> bits('n)

function Dec (x, sz) = {
    let r = Tr(x - ZeroExtend(0b1, length(x)), sz);
    AC = Bit(x[3 .. 0] == 0x0);
    SetSZP(r, sz);
    V = Bit(r == SignOf(length(x), sz) - ZeroExtend(0b1, length(x)));
    r
}

val Neg : forall 'n. (bits('n), int) -> bits('n)

function Neg (x, sz) = {
    let r = Tr(sail_zeros(length(x)) - x, sz);
    CY = Bit(x != sail_zeros(length(x)));
    AC = Bit(x[3 .. 0] != 0x0);
    SetSZP(r, sz);
    V = Bit(x == SignOf(length(x), sz));
    r
}

/** Multiplies into twice the size, with ares' flags. */

val MulU : forall 'n. (bits('n), bits('n), int) -> bits(2 * 'n)

function MulU (x, y, sz) = {
    let w : int = 2 * length(x);
    let r = mult_bits(ZeroExtend(Tr(x, sz), w), ZeroExtend(Tr(y, sz), w));
    let hi : bool = if sz == 1 then r[15 .. 8] != 0x00 else if sz == 2 then r[31 .. 16] != 0x0000 else r[63 .. 32] != 0x00000000;
    CY = Bit(hi);
    V = Bit(hi);
    MulFlags();
    r
}

val MulI : forall 'n. (bits('n), bits('n), int) -> bits(2 * 'n)

function MulI (x, y, sz) = {
    let w : int = 2 * length(x);
    let r = mult_bits(SignExtend(Sx(x, sz), w), SignExtend(Sx(y, sz), w));
    let t = if sz == 1 then SignExtend(r[7 .. 0], w) else if sz == 2 then SignExtend(r[15 .. 0], w) else SignExtend(r[31 .. 0], w);
    CY = Bit(r != t);
    V = Bit(r != t);
    MulFlags();
    r
}

/** Shifts and rotates by n (mod 32): ROL ROR RCL RCR SHL SHR (6 writes 0)
   SAR by their number. */

function Shift (op, x, n, sz) = {
    let w : int = 8 * sz;
    let k : int = unsigned(n);
    let km : int = if n == 0b00000 then 0 else unsigned(n) - 1;
    let x64 : bits(64) = ZeroExtend(Tr(x, sz), 64);
    let nz : bool = n != 0b00000;
    match op {
        0b000 => {
            let m : int = if sz == 1 then unsigned(n[2 .. 0]) else if sz == 2 then unsigned(n[3 .. 0]) else k;
            let v = sail_shiftleft(x64, m) | sail_shiftright(x64, w - m);
            let r = Tr(v[length(x) - 1 .. 0], sz);
            if nz then CY = [r[0]];
            V = xor_vec(Msb(r, sz), CY);
            r
        },
        0b001 => {
            let m : int = if sz == 1 then unsigned(n[2 .. 0]) else if sz == 2 then unsigned(n[3 .. 0]) else k;
            let v = sail_shiftright(x64, m) | sail_shiftleft(x64, w - m);
            let r = Tr(v[length(x) - 1 .. 0], sz);
            if nz then CY = Msb(r, sz);
            V = xor_vec(Msb(r, sz), Msb2(r, sz));
            r
        },
        0b010 => {
            let m : int = if sz == 1 then (if k >= 27 then k - 27 else if k >= 18 then k - 18 else if k >= 9 then k - 9 else k) else if sz == 2 then (if k >= 17 then k - 17 else k) else k;
            let v = x64 | sail_shiftleft(ZeroExtend(CY, 64), w);
            let u = sail_shiftleft(v, m) | sail_shiftright(v, w + 1 - m);
            let r = Tr(u[length(x) - 1 .. 0], sz);
            let c = sail_shiftright(u, w);
            CY = [c[0]];
            V = xor_vec(Msb(r, sz), CY);
            r
        },
        0b011 => {
            let m : int = if sz == 1 then (if k >= 27 then k - 27 else if k >= 18 then k - 18 else if k >= 9 then k - 9 else k) else if sz == 2 then (if k >= 17 then k - 17 else k) else k;
            let v = x64 | sail_shiftleft(ZeroExtend(CY, 64), w);
            let u = sail_shiftright(v, m) | sail_shiftleft(v, w + 1 - m);
            let r = Tr(u[length(x) - 1 .. 0], sz);
            let c = sail_shiftright(u, w);
            CY = [c[0]];
            V = xor_vec(Msb(r, sz), Msb2(r, sz));
            r
        },
        0b100 => {
            let v = sail_shiftleft(x64, k);
            let r = Tr(v[length(x) - 1 .. 0], sz);
            let c = sail_shiftright(v, w);
            if nz then CY = [c[0]];
            AC = 0b0;
            SetSZP(r, sz);
            V = xor_vec(Msb(r, sz), CY);
            r
        },
        0b101 => {
            let r = Tr(sail_shiftright(x64, k)[length(x) - 1 .. 0], sz);
            let c = sail_shiftright(x64, km);
            if nz then CY = [c[0]];
            AC = 0b0;
            SetSZP(r, sz);
            V = xor_vec(Msb(r, sz), Msb2(r, sz));
            r
        },
        0b110 => ShiftSix(x, n, sz),
        0b111 => {
            let s64 : bits(64) = SignExtend(Sx(x, sz), 64);
            let r = Tr(sail_arith_shiftright(s64, k)[length(x) - 1 .. 0], sz);
            let c = sail_arith_shiftright(s64, km);
            if nz then CY = [c[0]];
            AC = 0b0;
            SetSZP(r, sz);
            V = xor_vec(Msb(r, sz), Msb2(r, sz));
            r
        }
    }
}

/** Control transfers. */

val Jump : (bits(16), bits(16), BranchType) -> unit

function Jump (cs, ip, k) = BranchAt(cs @ ip, k, Clk)

/** An interrupt after w clocks: the vector's IP and CS from the table at
   0:4n, the PSW, CS and ret pushed. */

/** The CS and IP an interrupt of `vector` goes to, a profile function: in
   real mode the vector table at 0:4n (IP first). */

val IntVector : bits(8) -> (bits(16), bits(16))

function IntVector (vector) = {
    let ip = RdW(SR_ABS, 0b000000 @ vector @ 0b00);
    let cs = RdW(SR_ABS, 0b000000 @ vector @ 0b10);
    (cs, ip)
}

val Interrupt : (bits(8), bits(16), int) -> unit

function Interrupt (vector, ret, w) = {
    Tick(w);
    REP = 0b0;
    let (cs, ip) = IntVector(vector);
    Push(PSW_read());
    IntFlags();
    Push(CS);
    LoadSeg(SR_CS, cs);
    Push(ret);
    Jump(cs, ip, BranchType_CALL);
    Done()
}

/** An interrupt the instruction raises (INT, INTO, BOUND, a division
   error), returning after it. */

val Trap : bits(8) -> unit

function Trap (vector) = Interrupt(vector, NextIP(), Cost_TRAP)

/** An opcode the CPU has no instruction for: INT 6, returning to it. */

function Invalid () = Interrupt(0x06, PC, Cost_TRAP)

val Grp3One : forall 'n. (bits('n), int) -> unit

function Grp3One (m, sz) = {
    let r = Logic(m & ImmSz(sz), sz);
    Done()
}

val Grp4Seven : unit -> unit

function Grp4Seven () = Invalid()

/** The start of every instruction: the prefixes' clocks. A string
   instruction going on with a repeat (REP 1) charges none. */

val Begin : unit -> unit

function Begin () = {
    Clk = 0x0000;
    FetchAddr = PC + 0x0001
}

val Prefixes : bool -> unit

function Prefixes (string) = {
    let n : int = PreReps * Cost_REP_PREFIX;
    if n != 0 then SpendIf(not_bool(string) | REP == 0b0, n, 0)
}

/** The ALU forms: r/m with reg either way, and the accumulator with an
   immediate. */

function execute_ALU_RM (op : bits(3), d : bits(1), sz : int) -> unit = {
    Prefixes(false);
    Tick(Cost_ALU_RM);
    ModRM(false);
    if d == 0b0 then {
        let r = Alu(op, GetMem(sz, 0x0000), GetReg(sz), sz);
        if op != 0b111 then SetMem(r, sz)
    } else {
        let r = Alu(op, GetReg(sz), GetMem(sz, 0x0000), sz);
        if op != 0b111 then SetReg(r, sz)
    };
    Done()
}

function execute_ALU_AI (op : bits(3), sz : int) -> unit = {
    Prefixes(false);
    Tick(Cost_ALU_AI);
    let r = Alu(op, Acc(sz), ImmSz(sz), sz);
    if op != 0b111 then Acc_write(r, sz);
    Done()
}

function execute_PUSH_SEG (s : bits(2)) -> unit = {
    Prefixes(false);
    Tick(Cost_PUSH_SEG);
    Push(SegR(0b0 @ s));
    Done()
}

function execute_POP_SEG (s : bits(2)) -> unit = {
    Prefixes(false);
    Tick(Cost_POP_SEG);
    LoadSeg(0b0 @ s, Pop());
    Done()
}

function execute_NOP1 () -> unit = {
    Prefixes(false);
    Tick(Cost_NOP1);
    Done()
}

function execute_INVALID () -> unit = {
    Prefixes(false);
    Invalid()
}

function execute_ESC () -> unit = {
    Prefixes(false);
    Tick(Cost_ESC);
    ModRM(false);
    Done()
}

function execute_DAA (neg : bits(1)) -> unit = {
    Prefixes(false);
    Tick(if neg == 0b1 then Cost_DAS else Cost_DAA);
    let al : bits(8) = AX[7 .. 0];
    var a : bits(8) = al;
    var v : bits(1) = 0b0;
    if AC == 0b1 | unsigned(al[3 .. 0]) > 9 then {
        let n : bits(8) = if neg == 0b1 then a - 0x06 else a + 0x06;
        let o : bits(8) = if neg == 0b1 then xor_vec(al, 0x06) & xor_vec(al, n) else xor_vec(n, al) & xor_vec(n, 0x06);
        v = v | [o[7]];
        a = n;
        AC = 0b1
    } else AC = 0b0;
    if CY == 0b1 | unsigned(al) > 153 then {
        let p = a;
        let n : bits(8) = if neg == 0b1 then a - 0x60 else a + 0x60;
        let o : bits(8) = if neg == 0b1 then xor_vec(p, 0x60) & xor_vec(p, n) else xor_vec(n, p) & xor_vec(n, 0x60);
        v = v | [o[7]];
        a = n;
        CY = 0b1
    } else CY = 0b0;
    AX = AX[15 .. 8] @ a;
    DaaV(v);
    S = [a[7]];
    Z = Bit(a == 0x00);
    P = Parity8(a);
    Done()
}

function execute_AAA (neg : bits(1)) -> unit = {
    Prefixes(false);
    Tick(Cost_AAA);
    if AC == 0b1 | unsigned(AX[3 .. 0]) > 9 then {
        let al : bits(8) = if neg == 0b1 then AX[7 .. 0] - 0x06 else AX[7 .. 0] + 0x06;
        let ah : bits(8) = if neg == 0b1 then AX[15 .. 8] - 0x01 else AX[15 .. 8] + 0x01;
        AX = ah @ 0x0 @ al[3 .. 0];
        AC = 0b1;
        CY = 0b1;
        AaaFlags(true)
    } else {
        AX = AX[15 .. 8] @ 0x0 @ AX[3 .. 0];
        AC = 0b0;
        CY = 0b0;
        AaaFlags(false)
    };
    Done()
}

function execute_INC_R (r : bits(3)) -> unit = {
    Prefixes(false);
    Tick(Cost_INC_R);
    R16_write(r, Inc(R16(r), 2));
    Done()
}

function execute_DEC_R (r : bits(3)) -> unit = {
    Prefixes(false);
    Tick(Cost_DEC_R);
    R16_write(r, Dec(R16(r), 2));
    Done()
}

function execute_PUSH_R (r : bits(3)) -> unit = {
    Prefixes(false);
    if r == 0b100 then Push(SP - 0x0002) else Push(R16(r));
    Done()
}

function execute_POP_R (r : bits(3)) -> unit = {
    Prefixes(false);
    let v = Pop();
    R16_write(r, v);
    Done()
}

function execute_PUSHA () -> unit = {
    Prefixes(false);
    Tick(Cost_PUSHA);
    let sp = SP;
    Push(AX);
    Push(CX);
    Push(DX);
    Push(BX);
    Push(sp);
    Push(BP);
    Push(SI);
    Push(DI);
    Done()
}

function execute_POPA () -> unit = {
    Prefixes(false);
    Tick(Cost_POPA);
    DI = Pop();
    SI = Pop();
    BP = Pop();
    let sp = Pop();
    BX = Pop();
    DX = Pop();
    CX = Pop();
    AX = Pop();
    Done()
}

function execute_BOUND () -> unit = {
    Prefixes(false);
    Tick(Cost_BOUND);
    ModRM(false);
    let lo = GetMem(2, 0x0000);
    let hi = GetMem(2, 0x0002);
    let r = GetReg(2);
    if Decide(signed(r) < signed(lo) | signed(r) > signed(hi)) then Trap(0x05)
    else Done()
}

function execute_PUSH_I (sz : int) -> unit = {
    Prefixes(false);
    let v = if sz == 1 then SignExtend(Imm8(), 16) else Imm16();
    Push(v);
    Done()
}

function execute_IMUL_I (sz : int) -> unit = {
    Prefixes(false);
    Tick(Cost_IMUL_I);
    ModRM(false);
    let m = GetMem(2, 0x0000);
    let i = if sz == 2 then Imm16() else SignExtend(Imm8(), 16);
    let r = MulI(m, i, 2);
    SetReg(r[15 .. 0], 2);
    Done()
}

/** The string instructions: kind 0 INS, 1 OUTS, 2 MOVS, 3 CMPS, 4 STOS, 5
   LODS, 6 SCAS. With a repeat prefix and CX 0 nothing moves; otherwise
   one round runs, and a repeat goes on while CX is not 0 (and for CMPS and
   SCAS while Z is what the prefix asks). */

val StrRound : (int, int) -> bool

function StrRound (kind, sz) = {
    let d : bits(16) = if DIR == 0b1 then (if sz == 2 then 0xFFFE else 0xFFFF) else (if sz == 2 then 0x0002 else 0x0001);
    var cmp : bool = false;
    if kind == 0 then {
        let v = PIn(DX, sz);
        Wr(SR_ES, DI, v, sz);
        DI = DI + d
    } else if kind == 1 then {
        let v = Rd(Seg(SR_DS), SI, sz);
        POut(DX, v, sz);
        SI = SI + d
    } else if kind == 2 then {
        let v = Rd(Seg(SR_DS), SI, sz);
        Wr(SR_ES, DI, v, sz);
        SI = SI + d;
        DI = DI + d
    } else if kind == 3 then {
        let x = Rd(Seg(SR_DS), SI, sz);
        let y = Rd(SR_ES, DI, sz);
        SI = SI + d;
        DI = DI + d;
        let r = Sub(x, y, 0b0, sz);
        cmp = true
    } else if kind == 4 then {
        Wr(SR_ES, DI, Acc(sz), sz);
        DI = DI + d
    } else if kind == 5 then {
        Acc_write(Rd(Seg(SR_DS), SI, sz), sz);
        SI = SI + d
    } else {
        let y = Rd(SR_ES, DI, sz);
        DI = DI + d;
        let r = Sub(Acc(sz), y, 0b0, sz);
        cmp = true
    };
    cmp
}

function execute_STRING (kind : int, sz : int) -> unit = {
    Prefixes(true);
    Tick(if kind == 3 then Cost_CMPS else if kind == 4 | kind == 5 then Cost_STOS else Cost_STRING);
    if PreRep == 0b00 then {
        let c = StrRound(kind, sz);
        Done()
    } else if Decide(CX != 0x0000) then {
        let c = StrRound(kind, sz);
        CX = CX - 0x0001;
        let more : bool = if c then (if PreRep == 0b01 then CX != 0x0000 & Z == 0b0 else CX != 0x0000 & Z == 0b1) else CX != 0x0000;
        REP = Bit(more);
        Again(more);
        Done()
    } else Done()
}

function execute_JCC (cc : bits(4)) -> unit = {
    Prefixes(false);
    Tick(Cost_JCC);
    let d = SignExtend(Imm8(), 16);
    let t : bool = match cc {
        0x0 => V == 0b1,
        0x1 => V == 0b0,
        0x2 => CY == 0b1,
        0x3 => CY == 0b0,
        0x4 => Z == 0b1,
        0x5 => Z == 0b0,
        0x6 => Z == 0b1 | CY == 0b1,
        0x7 => Z == 0b0 & CY == 0b0,
        0x8 => S == 0b1,
        0x9 => S == 0b0,
        0xA => P == 0b1,
        0xB => P == 0b0,
        0xC => S != V,
        0xD => S == V,
        0xE => S != V | Z == 0b1,
        0xF => S == V & Z == 0b0
    };
    if t then {
        Tick(Cost_JCC_1);
        Jump(CSB, NextIP() + d, BranchType_JMP);
        Done()
    } else Done()
}

function execute_JCXZ () -> unit = {
    Prefixes(false);
    Tick(Cost_JCXZ);
    let d = SignExtend(Imm8(), 16);
    if CX == 0x0000 then {
        Tick(Cost_JCXZ_1);
        Jump(CSB, NextIP() + d, BranchType_JMP);
        Done()
    } else Done()
}

function execute_LOOP (k : bits(2)) -> unit = {
    Prefixes(false);
    Tick(if k == 0b10 then Cost_LOOP else Cost_LOOPCC);
    let d = SignExtend(Imm8(), 16);
    let c = CX - 0x0001;
    CX = c;
    let t : bool = match k {
        0b00 => c != 0x0000 & Z == 0b0,
        0b01 => c != 0x0000 & Z == 0b1,
        _ => c != 0x0000
    };
    if t then {
        Tick(Cost_LOOP_TAKEN);
        Jump(CSB, NextIP() + d, BranchType_JMP);
        Done()
    } else Done()
}

function execute_GRP1 (sz : int, sx : bits(1)) -> unit = {
    Prefixes(false);
    Tick(Cost_GRP1);
    ModRM(false);
    let m = GetMem(sz, 0x0000);
    let i : bits(16) = if sx == 0b1 then SignExtend(Imm8(), 16) else ImmSz(sz);
    let r = Alu(RegF, m, i, sz);
    if RegF != 0b111 then SetMem(r, sz);
    Done()
}

function execute_TEST_RM (sz : int) -> unit = {
    Prefixes(false);
    Tick(Cost_TEST_RM);
    ModRM(false);
    let r = Logic(GetMem(sz, 0x0000) & GetReg(sz), sz);
    Done()
}

function execute_XCHG_RM (sz : int) -> unit = {
    Prefixes(false);
    Tick(Cost_XCHG_RM);
    ModRM(false);
    let m = GetMem(sz, 0x0000);
    let r = GetReg(sz);
    SetMem(r, sz);
    SetReg(m, sz);
    Done()
}

function execute_MOV_RM (d : bits(1), sz : int) -> unit = {
    Prefixes(false);
    ModRM(false);
    if ModF == 0b11 then Tick(Cost_MOV_RM);
    if d == 0b0 then SetMem(GetReg(sz), sz) else SetReg(GetMem(sz, 0x0000), sz);
    Done()
}

function execute_MOV_MS () -> unit = {
    Prefixes(false);
    Tick(Cost_MOV_MS);
    ModRM(false);
    SetMem(SegR(0b0 @ RegF[1 .. 0]), 2);
    Done()
}

function execute_LEA () -> unit = {
    Prefixes(false);
    Tick(Cost_LEA);
    ModRM(true);
    SetReg(EAOff, 2);
    Done()
}

function execute_MOV_SM () -> unit = {
    Prefixes(false);
    Tick(Cost_MOV_SM);
    ModRM(false);
    let v = GetMem(2, 0x0000);
    LoadSeg(0b0 @ RegF[1 .. 0], v);
    if RegF[1 .. 0] == 0b01 then Jump(v, NextIP(), BranchType_JMP);
    Done()
}

function execute_POP_M () -> unit = {
    Prefixes(false);
    Tick(Cost_POP_M);
    ModRM(false);
    let v = Pop();
    SetMem(v, 2);
    Done()
}

function execute_XCHG_A (r : bits(3)) -> unit = {
    Prefixes(false);
    if r == 0b000 then Tick(Cost_XCHG_A) else {
        Tick(Cost_XCHG_A_1);
        let x = AX;
        AX = R16(r);
        R16_write(r, x)
    };
    Done()
}

function execute_CBW () -> unit = {
    Prefixes(false);
    Tick(Cost_CBW);
    AX = SignExtend(AX[7 .. 0], 16);
    Done()
}

function execute_CWD () -> unit = {
    Prefixes(false);
    Tick(Cost_CWD);
    DX = if [AX[15]] == 0b1 then 0xFFFF else 0x0000;
    Done()
}

function execute_CALLF () -> unit = {
    Prefixes(false);
    Tick(Cost_CALLF);
    let ip = Imm16();
    let cs = Imm16();
    Push(CS);
    Push(NextIP());
    LoadSeg(SR_CS, cs);
    Jump(cs, ip, BranchType_CALL);
    Done()
}

function execute_WAIT () -> unit = {
    Prefixes(false);
    Tick(Cost_WAIT);
    Done()
}

function execute_PUSHF () -> unit = {
    Prefixes(false);
    Tick(Cost_PUSHF);
    Push(PSW_read());
    Done()
}

function execute_POPF () -> unit = {
    Prefixes(false);
    Tick(Cost_POPF);
    PSW_write(Pop());
    Done()
}

function execute_SAHF () -> unit = {
    Prefixes(false);
    Tick(Cost_SAHF);
    PSW_write(PSW_read()[15 .. 8] @ AX[15 .. 8]);
    Done()
}

function execute_LAHF () -> unit = {
    Prefixes(false);
    Tick(Cost_LAHF);
    AX = PSW_read()[7 .. 0] @ AX[7 .. 0];
    Done()
}

function execute_MOV_AM (d : bits(1), sz : int) -> unit = {
    Prefixes(false);
    let a = Imm16();
    if d == 0b0 then Acc_write(Rd(Seg(SR_DS), a, sz), sz) else Wr(Seg(SR_DS), a, Acc(sz), sz);
    Done()
}

function execute_TEST_AI (sz : int) -> unit = {
    Prefixes(false);
    Tick(Cost_TEST_AI);
    let r = Logic(Acc(sz) & ImmSz(sz), sz);
    Done()
}

function execute_MOV_RI8 (r : bits(3)) -> unit = {
    Prefixes(false);
    Tick(Cost_MOV_RI8);
    R8_write(r, Imm8());
    Done()
}

function execute_MOV_RI16 (r : bits(3)) -> unit = {
    Prefixes(false);
    Tick(Cost_MOV_RI16);
    R16_write(r, Imm16());
    Done()
}

function execute_GRP2 (sz : int, w : int, cnt : int) -> unit = {
    Prefixes(false);
    Tick(w);
    ModRM(false);
    let m = GetMem(sz, 0x0000);
    let n : bits(5) = if cnt == 0 then Imm8()[4 .. 0] else if cnt == 1 then 0b00001 else CX[4 .. 0];
    SetMem(Shift(RegF, m, n, sz), sz);
    Done()
}

function execute_RET (imm : bits(1)) -> unit = {
    Prefixes(false);
    Tick(Cost_RET);
    let n = if imm == 0b1 then Imm16() else 0x0000;
    let ip = Pop();
    SP = SP + n;
    Jump(CS, ip, BranchType_RET);
    Done()
}

function execute_LSEG (s : bits(2)) -> unit = {
    Prefixes(false);
    Tick(Cost_LSEG);
    ModRM(true);
    SetReg(GetMem(2, 0x0000), 2);
    LoadSeg(0b0 @ s, GetMem(2, 0x0002));
    Done()
}

function execute_MOV_MI (sz : int) -> unit = {
    Prefixes(false);
    ModRM(false);
    SetMem(ImmSz(sz), sz);
    Done()
}

function execute_ENTER () -> unit = {
    Prefixes(false);
    Tick(Cost_ENTER);
    let n = Imm16();
    let l : bits(8) = Imm8();
    let length : int = unsigned(l[4 .. 0]);
    Push(BP);
    let bp = SP;
    if length > 0 then {
        Tick(if length > 1 then Cost_ENTER_NEST else Cost_ENTER_ONE);
        foreach (i from 1 to 31) {
            if i < length then {
                Tick(Cost_ENTER_1);
                let d = RdW(Seg(SR_SS), BP - get_slice_int(16, 2 * i, 0));
                Push(d)
            }
        };
        Push(bp)
    };
    BP = bp;
    SP = SP - n;
    Done()
}

function execute_LEAVE () -> unit = {
    Prefixes(false);
    Tick(Cost_LEAVE);
    SP = BP;
    BP = Pop();
    Done()
}

function execute_RETF (imm : bits(1)) -> unit = {
    Prefixes(false);
    Tick(if imm == 0b1 then Cost_RETF_IMM else Cost_RETF);
    let n = if imm == 0b1 then Imm16() else 0x0000;
    let ip = Pop();
    let cs = Pop();
    LoadSeg(SR_CS, cs);
    SP = SP + n;
    Jump(cs, ip, BranchType_RET);
    Done()
}

function execute_INT3 () -> unit = {
    Prefixes(false);
    Tick(Cost_INT3);
    Trap(0x03)
}

function execute_INT () -> unit = {
    Prefixes(false);
    Tick(Cost_INT);
    let v = Imm8();
    Trap(v)
}

function execute_INTO () -> unit = {
    Prefixes(false);
    Tick(Cost_INTO);
    if Decide(V == 0b1) then {
        Tick(Cost_INTO_1);
        Trap(0x04)
    } else Done()
}

function execute_IRET () -> unit = {
    Prefixes(false);
    Tick(Cost_IRET);
    let ip = Pop();
    let cs = Pop();
    LoadSeg(SR_CS, cs);
    PSW_write(Pop());
    Jump(cs, ip, BranchType_RET);
    Done()
}

function execute_AAM () -> unit = {
    Prefixes(false);
    Tick(Cost_AAM);
    let i = Imm8();
    if i == 0x00 then Trap(0x00) else {
        let al : int = unsigned(AX[7 .. 0]);
        let q : int = tdiv_int(al, unsigned(i));
        let r : int = tmod_int(al, unsigned(i));
        let qb : bits(8) = get_slice_int(8, q, 0);
        let rb : bits(8) = get_slice_int(8, r, 0);
        AX = qb @ rb;
        P = Parity8(rb);
        S = [qb[7]];
        Z = Bit(qb @ rb == 0x0000);
        Done()
    }
}

function execute_AAD () -> unit = {
    Prefixes(false);
    Tick(Cost_AAD);
    let i = Imm8();
    let m = MulU(ZeroExtend(AX[15 .. 8], 16), ZeroExtend(i, 16), 1);
    let r = Add(ZeroExtend(AX[7 .. 0], 16), ZeroExtend(m[7 .. 0], 16), 0b0, 1);
    AX = 0x00 @ r[7 .. 0];
    Done()
}

function execute_SALC () -> unit = {
    Prefixes(false);
    Tick(Cost_SALC);
    AX = AX[15 .. 8] @ (if CY == 0b1 then 0xFF else 0x00);
    Done()
}

function execute_XLAT () -> unit = {
    Prefixes(false);
    Tick(Cost_XLAT);
    let v = RdB(Seg(SR_DS), BX + ZeroExtend(AX[7 .. 0], 16));
    AX = AX[15 .. 8] @ v[7 .. 0];
    Done()
}

function execute_IN (dx : bits(1), sz : int) -> unit = {
    Prefixes(false);
    Tick(if dx == 0b1 then Cost_IN_DX else Cost_IN);
    let port = if dx == 0b1 then DX else ZeroExtend(Imm8(), 16);
    Acc_write(PIn(port, sz), sz);
    Tick(Cost_IN_DONE);
    Done()
}

function execute_OUT (dx : bits(1), sz : int) -> unit = {
    Prefixes(false);
    Tick(if dx == 0b1 then Cost_OUT_DX else Cost_OUT);
    let port = if dx == 0b1 then DX else ZeroExtend(Imm8(), 16);
    POut(port, Acc(sz), sz);
    Done()
}

function execute_CALL () -> unit = {
    Prefixes(false);
    Tick(Cost_CALL);
    let d = Imm16();
    Push(NextIP());
    Jump(CSB, NextIP() + d, BranchType_CALL);
    Done()
}

function execute_JMP (short : bits(1)) -> unit = {
    Prefixes(false);
    Tick(Cost_JMP);
    let d = if short == 0b1 then SignExtend(Imm8(), 16) else Imm16();
    Jump(CSB, NextIP() + d, BranchType_JMP);
    Done()
}

function execute_JMPF () -> unit = {
    Prefixes(false);
    Tick(Cost_JMPF);
    let ip = Imm16();
    let cs = Imm16();
    LoadSeg(SR_CS, cs);
    Jump(cs, ip, BranchType_JMP);
    Done()
}

function execute_HLT () -> unit = {
    Prefixes(false);
    Tick(Cost_HLT);
    Done();
    V30_Halt()
}

function execute_CMC () -> unit = {
    Prefixes(false);
    Tick(Cost_CMC);
    CY = not_vec(CY);
    Done()
}

/** CLC STC CLI STI CLD STD. */

function execute_FLAG (f : bits(2), v : bits(1)) -> unit = {
    Prefixes(false);
    Tick(Cost_FLAG);
    match f {
        0b00 => CY = v,
        0b01 => IE = v,
        _ => DIR = v
    };
    Done()
}

/** F6 and F7: TEST NOT NEG MUL IMUL DIV IDIV by the reg field (1 waits). */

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
            Grp3One(m, sz)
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
            if Decide(zero | big) then Trap(0x00) else {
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
            let qb : bits(64) = get_slice_int(64, q, 0);
            let rb : bits(64) = get_slice_int(64, r, 0);
            let fits : bool = if sz == 1 then SignExtend(qb[7 .. 0], 64) == qb else SignExtend(qb[15 .. 0], 64) == qb;
            if Decide(zero | not_bool(fits)) then Trap(0x00) else {
                if sz == 1 then AX = rb[7 .. 0] @ qb[7 .. 0] else {
                    AX = qb[15 .. 0];
                    DX = rb[15 .. 0]
                };
                Done()
            }
        }
    }
}

/** FE and FF: INC DEC (by the size), then CALL CALLF JMP JMPF PUSH of a
   word for both, and 7 waits. */

function execute_GRP4 (sz : int) -> unit = {
    Prefixes(false);
    ModRM(false);
    if sz == 1 & RegF != 0b000 & RegF != 0b001 & RegF != 0b111 & not_bool(Grp4Byte()) then Invalid()
    else match RegF {
        0b000 => {
            Tick(Cost_GRP4);
            SetMem(Inc(GetMem(sz, 0x0000), sz), sz);
            Done()
        },
        0b001 => {
            Tick(Cost_GRP4_1);
            SetMem(Dec(GetMem(sz, 0x0000), sz), sz);
            Done()
        },
        0b010 => {
            Tick(Cost_GRP4_2);
            Push(NextIP());
            let ip = GetMem(2, 0x0000);
            Jump(CSB, ip, BranchType_CALL);
            Done()
        },
        0b011 => {
            Tick(Cost_GRP4_3);
            Push(CS);
            Push(NextIP());
            let ip = GetMem(2, 0x0000);
            let cs = GetMem(2, 0x0002);
            LoadSeg(SR_CS, cs);
            Jump(cs, ip, BranchType_CALL);
            Done()
        },
        0b100 => {
            Tick(Cost_GRP4_4);
            let ip = GetMem(2, 0x0000);
            Jump(CSB, ip, BranchType_JMP);
            Done()
        },
        0b101 => {
            Tick(Cost_GRP4_5);
            let ip = GetMem(2, 0x0000);
            let cs = GetMem(2, 0x0002);
            LoadSeg(SR_CS, cs);
            Jump(cs, ip, BranchType_JMP);
            Done()
        },
        0b110 => {
            Push(GetMem(2, 0x0000));
            Done()
        },
        0b111 => Grp4Seven()
    }
}

/** The decode functions: one-byte opcodes (the prefix bytes have none:
   the decoder takes them first). */

val __DecodeBase : bits(8) -> unit

scattered function __DecodeBase

function clause __DecodeBase (0b00 @ op : bits(3) @ 0b0 @ d : bits(1) @ w : bits(1)) = execute_ALU_RM(op, d, if w == 0b1 then 2 else 1)

function clause __DecodeBase (0b00 @ op : bits(3) @ 0b10 @ w : bits(1)) = execute_ALU_AI(op, if w == 0b1 then 2 else 1)

function clause __DecodeBase (0b000 @ s : bits(2) @ 0b110) = execute_PUSH_SEG(s)

function clause __DecodeBase (0x07) = execute_POP_SEG(0b00)

function clause __DecodeBase (0x0F) = execute_INVALID()

function clause __DecodeBase (0x17) = execute_POP_SEG(0b10)

function clause __DecodeBase (0x1F) = execute_POP_SEG(0b11)

function clause __DecodeBase (0x27) = execute_DAA(0b0)

function clause __DecodeBase (0x2F) = execute_DAA(0b1)

function clause __DecodeBase (0x37) = execute_AAA(0b0)

function clause __DecodeBase (0x3F) = execute_AAA(0b1)

function clause __DecodeBase (0b01000 @ r : bits(3)) = execute_INC_R(r)

function clause __DecodeBase (0b01001 @ r : bits(3)) = execute_DEC_R(r)

function clause __DecodeBase (0b01010 @ r : bits(3)) = execute_PUSH_R(r)

function clause __DecodeBase (0b01011 @ r : bits(3)) = execute_POP_R(r)

function clause __DecodeBase (0x60) = if Has186() then execute_PUSHA() else execute_INVALID()

function clause __DecodeBase (0x61) = if Has186() then execute_POPA() else execute_INVALID()

function clause __DecodeBase (0x62) = if Has186() then execute_BOUND() else execute_INVALID()

function clause __DecodeBase (0x63) = execute_INVALID()

function clause __DecodeBase (0x64) = execute_INVALID()

function clause __DecodeBase (0x65) = execute_INVALID()

function clause __DecodeBase (0x66) = execute_INVALID()

function clause __DecodeBase (0x67) = execute_INVALID()

function clause __DecodeBase (0x68) = if Has186() then execute_PUSH_I(2) else execute_INVALID()

function clause __DecodeBase (0x69) = if Has186() then execute_IMUL_I(2) else execute_INVALID()

function clause __DecodeBase (0x6A) = if Has186() then execute_PUSH_I(1) else execute_INVALID()

function clause __DecodeBase (0x6B) = if Has186() then execute_IMUL_I(1) else execute_INVALID()

function clause __DecodeBase (0x6C) = if Has186() then execute_STRING(0, 1) else execute_INVALID()

function clause __DecodeBase (0x6D) = if Has186() then execute_STRING(0, 2) else execute_INVALID()

function clause __DecodeBase (0x6E) = if Has186() then execute_STRING(1, 1) else execute_INVALID()

function clause __DecodeBase (0x6F) = if Has186() then execute_STRING(1, 2) else execute_INVALID()

function clause __DecodeBase (0b0111 @ cc : bits(4)) = execute_JCC(cc)

function clause __DecodeBase (0x80) = execute_GRP1(1, 0b0)

function clause __DecodeBase (0x81) = execute_GRP1(2, 0b0)

function clause __DecodeBase (0x82) = execute_GRP1(1, 0b1)

function clause __DecodeBase (0x83) = execute_GRP1(2, 0b1)

function clause __DecodeBase (0x84) = execute_TEST_RM(1)

function clause __DecodeBase (0x85) = execute_TEST_RM(2)

function clause __DecodeBase (0x86) = execute_XCHG_RM(1)

function clause __DecodeBase (0x87) = execute_XCHG_RM(2)

function clause __DecodeBase (0b100010 @ d : bits(1) @ w : bits(1)) = execute_MOV_RM(d, if w == 0b1 then 2 else 1)

function clause __DecodeBase (0x8C) = execute_MOV_MS()

function clause __DecodeBase (0x8D) = execute_LEA()

function clause __DecodeBase (0x8E) = execute_MOV_SM()

function clause __DecodeBase (0x8F) = execute_POP_M()

function clause __DecodeBase (0b10010 @ r : bits(3)) = execute_XCHG_A(r)

function clause __DecodeBase (0x98) = execute_CBW()

function clause __DecodeBase (0x99) = execute_CWD()

function clause __DecodeBase (0x9A) = execute_CALLF()

function clause __DecodeBase (0x9B) = execute_WAIT()

function clause __DecodeBase (0x9C) = execute_PUSHF()

function clause __DecodeBase (0x9D) = execute_POPF()

function clause __DecodeBase (0x9E) = execute_SAHF()

function clause __DecodeBase (0x9F) = execute_LAHF()

function clause __DecodeBase (0b101000 @ d : bits(1) @ w : bits(1)) = execute_MOV_AM(d, if w == 0b1 then 2 else 1)

function clause __DecodeBase (0xA4) = execute_STRING(2, 1)

function clause __DecodeBase (0xA5) = execute_STRING(2, 2)

function clause __DecodeBase (0xA6) = execute_STRING(3, 1)

function clause __DecodeBase (0xA7) = execute_STRING(3, 2)

function clause __DecodeBase (0xA8) = execute_TEST_AI(1)

function clause __DecodeBase (0xA9) = execute_TEST_AI(2)

function clause __DecodeBase (0xAA) = execute_STRING(4, 1)

function clause __DecodeBase (0xAB) = execute_STRING(4, 2)

function clause __DecodeBase (0xAC) = execute_STRING(5, 1)

function clause __DecodeBase (0xAD) = execute_STRING(5, 2)

function clause __DecodeBase (0xAE) = execute_STRING(6, 1)

function clause __DecodeBase (0xAF) = execute_STRING(6, 2)

function clause __DecodeBase (0b10110 @ r : bits(3)) = execute_MOV_RI8(r)

function clause __DecodeBase (0b10111 @ r : bits(3)) = execute_MOV_RI16(r)

function clause __DecodeBase (0xC0) = if Has186() then execute_GRP2(1, Cost_SHIFT, 0) else execute_INVALID()

function clause __DecodeBase (0xC1) = if Has186() then execute_GRP2(2, Cost_SHIFT, 0) else execute_INVALID()

function clause __DecodeBase (0xC2) = execute_RET(0b1)

function clause __DecodeBase (0xC3) = execute_RET(0b0)

function clause __DecodeBase (0xC4) = execute_LSEG(0b00)

function clause __DecodeBase (0xC5) = execute_LSEG(0b11)

function clause __DecodeBase (0xC6) = execute_MOV_MI(1)

function clause __DecodeBase (0xC7) = execute_MOV_MI(2)

function clause __DecodeBase (0xC8) = if Has186() then execute_ENTER() else execute_INVALID()

function clause __DecodeBase (0xC9) = if Has186() then execute_LEAVE() else execute_INVALID()

function clause __DecodeBase (0xCA) = execute_RETF(0b1)

function clause __DecodeBase (0xCB) = execute_RETF(0b0)

function clause __DecodeBase (0xCC) = execute_INT3()

function clause __DecodeBase (0xCD) = execute_INT()

function clause __DecodeBase (0xCE) = execute_INTO()

function clause __DecodeBase (0xCF) = execute_IRET()

function clause __DecodeBase (0xD0) = execute_GRP2(1, Cost_SHIFT1, 1)

function clause __DecodeBase (0xD1) = execute_GRP2(2, Cost_SHIFT1, 1)

function clause __DecodeBase (0xD2) = execute_GRP2(1, Cost_SHIFT, 2)

function clause __DecodeBase (0xD3) = execute_GRP2(2, Cost_SHIFT, 2)

function clause __DecodeBase (0xD4) = execute_AAM()

function clause __DecodeBase (0xD5) = execute_AAD()

function clause __DecodeBase (0xD6) = execute_SALC()

function clause __DecodeBase (0xD7) = execute_XLAT()

function clause __DecodeBase (0b11011 @ x : bits(3)) = execute_ESC()

function clause __DecodeBase (0xE0) = execute_LOOP(0b00)

function clause __DecodeBase (0xE1) = execute_LOOP(0b01)

function clause __DecodeBase (0xE2) = execute_LOOP(0b10)

function clause __DecodeBase (0xE3) = execute_JCXZ()

function clause __DecodeBase (0xE4) = execute_IN(0b0, 1)

function clause __DecodeBase (0xE5) = execute_IN(0b0, 2)

function clause __DecodeBase (0xE6) = execute_OUT(0b0, 1)

function clause __DecodeBase (0xE7) = execute_OUT(0b0, 2)

function clause __DecodeBase (0xE8) = execute_CALL()

function clause __DecodeBase (0xE9) = execute_JMP(0b0)

function clause __DecodeBase (0xEA) = execute_JMPF()

function clause __DecodeBase (0xEB) = execute_JMP(0b1)

function clause __DecodeBase (0xEC) = execute_IN(0b1, 1)

function clause __DecodeBase (0xED) = execute_IN(0b1, 2)

function clause __DecodeBase (0xEE) = execute_OUT(0b1, 1)

function clause __DecodeBase (0xEF) = execute_OUT(0b1, 2)

function clause __DecodeBase (0xF1) = execute_INVALID()

function clause __DecodeBase (0xF4) = execute_HLT()

function clause __DecodeBase (0xF5) = execute_CMC()

function clause __DecodeBase (0xF6) = execute_GRP3(1)

function clause __DecodeBase (0xF7) = execute_GRP3(2)

function clause __DecodeBase (0xF8) = execute_FLAG(0b00, 0b0)

function clause __DecodeBase (0xF9) = execute_FLAG(0b00, 0b1)

function clause __DecodeBase (0xFA) = execute_FLAG(0b01, 0b0)

function clause __DecodeBase (0xFB) = execute_FLAG(0b01, 0b1)

function clause __DecodeBase (0xFC) = execute_FLAG(0b10, 0b0)

function clause __DecodeBase (0xFD) = execute_FLAG(0b10, 0b1)

function clause __DecodeBase (0xFE) = execute_GRP4(1)

function clause __DecodeBase (0xFF) = execute_GRP4(2)

end __DecodeBase

/** Interrupt entry n (a maskable interrupt the per-CPU layer takes),
   returning to CS:PC, PC the IP the runtime stores first. */

val __Accept : bits(8) -> unit

scattered function __Accept

function clause __Accept (0b0 @ n : bits(7)) = {
    Clk = 0x0000;
    Interrupt(0b0 @ n, PC, Cost_IRQ)
}

function clause __Accept (0b1 @ n : bits(7)) = {
    Clk = 0x0000;
    Interrupt(0b1 @ n, PC, Cost_IRQ)
}

end __Accept

/** One instruction. */

val Step : unit -> unit

function Step () = {
    Begin();
    __DecodeBase(MemFetch(PC, 0))
}

/*!
Notice for the parts ported from ares (component/processor/v30mz):

Copyright (c) 2004-2025 ares team, Near et al

Permission to use, copy, modify, and/or distribute this software for any
purpose with or without fee is hereby granted, provided that the above
copyright notice and this permission notice appear in all copies.

THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR
IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
*/
