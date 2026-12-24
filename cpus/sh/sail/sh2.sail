/*!
The Hitachi SH-2 instruction set (SH7604), every encoding of the SH-1 set
plus the SH-2 additions (BSRF, BRAF, DT, DMULS.L, DMULU.L, MAC.L, MUL.L,
BF/S, BT/S). Part of relift, MIT licensed.

The semantics and the issue cycles follow the Hitachi SH-1/SH-2 Programming
Manual; MAME's SH-2 core (src/devices/cpu/sh, BSD-3-Clause) was studied for
the saturating multiply-accumulate steps, where the manual's C has typos.

State: R0 to R15 through rGPR and wGPR, the SR fields T, S, Q, M and IMASK
as registers of their own (SR is built only where an instruction reads it
whole), GBR, VBR, MACH, MACL and PR. PC holds the address of the
instruction; reading PC in a PC-relative operand gives PC + 4, as the
manual says. In a delay slot PC is the slot's address; a PC-relative data
operand reads PCData instead (see the cut line).

An instruction is one clause of __DecodeSH: the clause's bit pattern fixes
the opcode bits and binds the operand fields, and its body calls one
execute_ function, whose name is the encoding's name in the generated
table. A variant overlay (sh4.sail) adds clauses to __DecodeSH, which go
before these and win, and may replace any function by name; its registers
come after these.

__EntrySH is exception processing, for the entry blocks: its 10-bit word is
the kind (0 an exception the runtime raises, 1 an interrupt, which also
sets the mask to EntryLevel, 2 an illegal instruction, whose return address
the lifter knows) and the vector number.

Cut line (the functions declared with val and no body): rGPR and wGPR for
the general registers, MemRead8/16/32 and MemWrite8/16/32 for data
accesses of a width (values, with no byte order: the lifter picks it per
variant, big-endian on the SH-2, so an overlay never replaces them; a device
address reaches the IoMap), Cycles for the instruction's issue cycles (a
taken branch gives the taken count; bus contention is not modelled),
BranchTo for a control transfer, DelaySlot where the instruction in the
delay slot runs, given the address execution goes to after it (the lifter
lifts the slot inline there; an instruction that may not be in a slot
lifts to the slot illegal instruction exception), PCData for the PC a
PC-relative data operand reads (PC + 4, or in a delay slot that address
plus 2, as the manual's notes on MOV and MOVA say), SH_Sleep
for SLEEP, for the per-CPU layer, and EntryReturn and EntryLevel, the
return address and the interrupt level of an entry block.
*/

default Order dec

$include <prelude.sail>

register T : bits(1)
register S : bits(1)
register Q : bits(1)
register M : bits(1)
register IMASK : bits(4)
register GBR : bits(32)
register VBR : bits(32)
register MACH : bits(32)
register MACL : bits(32)
register PR : bits(32)

/** Lift-time values of the model. */
register PC : bits(32)

enum BranchType = {BranchType_JMP, BranchType_CALL, BranchType_RET}

val rGPR : bits(4) -> bits(32)

val wGPR : (bits(4), bits(32)) -> unit

val MemRead8 : bits(32) -> bits(8)

val MemRead16 : bits(32) -> bits(16)

val MemRead32 : bits(32) -> bits(32)

val MemWrite8 : (bits(32), bits(8)) -> unit

val MemWrite16 : (bits(32), bits(16)) -> unit

val MemWrite32 : (bits(32), bits(32)) -> unit

val Cycles : int -> unit

val BranchTo : (bits(32), BranchType) -> unit

val DelaySlot : bits(32) -> unit

val PCData : unit -> bits(32)

val SH_Sleep : unit -> unit

val EntryReturn : unit -> bits(32)

val EntryLevel : unit -> bits(4)

val ZeroExtend : forall 'n 'm, 'm >= 'n. (bits('n), int('m)) -> bits('m)

function ZeroExtend (x, m) = sail_zero_extend(x, m)

val SignExtend : forall 'n 'm, 'm >= 'n. (bits('n), int('m)) -> bits('m)

function SignExtend (x, m) = sail_sign_extend(x, m)

val mult_bits : forall 'n. (bits('n), bits('n)) -> bits('n)

val Bit : bool -> bits(1)

function Bit (b) = if b then 0b1 else 0b0

/** Operands. */

val R0 : unit -> bits(32)

function R0 () = rGPR(0x0)

/** The PC a PC-relative operand reads: the instruction's address plus 4. */

val PCOp : unit -> bits(32)

function PCOp () = PC + 0x00000004

val Disp4 : (bits(4), int) -> bits(32)

function Disp4 (d, k) = sail_shiftleft(ZeroExtend(d, 32), k)

val Disp8 : (bits(8), int) -> bits(32)

function Disp8 (d, k) = sail_shiftleft(ZeroExtend(d, 32), k)

/** SR, whole: M Q I3-I0 at bits 9 to 4, S and T at bits 1 and 0. */

val GetSR : unit -> bits(32)

function GetSR () = 0b0000000000000000000000 @ M @ Q @ IMASK @ 0b00 @ S @ T

val SetSR : bits(32) -> unit

function SetSR (v) = {
    M = [v[9]];
    Q = [v[8]];
    IMASK = v[7 .. 4];
    S = [v[1]];
    T = [v[0]]
}

val Push : bits(32) -> unit

function Push (v) = {
    let sp = rGPR(0xF) - 0x00000004;
    wGPR(0xF, sp);
    MemWrite32(sp, v)
}

/** Exception processing: SR and then the return address go on the stack,
   and the handler is the longword at VBR plus four times the vector. */

val Take : (bits(8), bits(32), BranchType) -> unit

function Take (v, ret, k) = {
    Push(GetSR());
    Push(ret);
    let h = MemRead32(VBR + sail_shiftleft(ZeroExtend(v, 32), 2));
    BranchTo(h, k)
}

/** Results with T. */

val Add33 : (bits(32), bits(32), bits(1)) -> bits(33)

function Add33 (x, y, c) = ZeroExtend(x, 33) + ZeroExtend(y, 33) + ZeroExtend(c, 33)

val Sub33 : (bits(32), bits(32), bits(1)) -> bits(33)

function Sub33 (x, y, c) = ZeroExtend(x, 33) - ZeroExtend(y, 33) - ZeroExtend(c, 33)

/** System control. */

function execute_NOP () -> unit = Cycles(1)

function execute_CLRT () -> unit = {
    T = 0b0;
    Cycles(1)
}

function execute_SETT () -> unit = {
    T = 0b1;
    Cycles(1)
}

function execute_CLRMAC () -> unit = {
    MACH = 0x00000000;
    MACL = 0x00000000;
    Cycles(1)
}

function execute_SLEEP () -> unit = {
    Cycles(3);
    SH_Sleep()
}

function execute_LDC_SR (m : bits(4)) -> unit = {
    SetSR(rGPR(m));
    Cycles(1)
}

function execute_LDC_GBR (m : bits(4)) -> unit = {
    GBR = rGPR(m);
    Cycles(1)
}

function execute_LDC_VBR (m : bits(4)) -> unit = {
    VBR = rGPR(m);
    Cycles(1)
}

val PopL : bits(4) -> bits(32)

function PopL (m) = {
    let a = rGPR(m);
    let v = MemRead32(a);
    wGPR(m, a + 0x00000004);
    v
}

function execute_LDCL_SR (m : bits(4)) -> unit = {
    SetSR(PopL(m));
    Cycles(3)
}

function execute_LDCL_GBR (m : bits(4)) -> unit = {
    GBR = PopL(m);
    Cycles(3)
}

function execute_LDCL_VBR (m : bits(4)) -> unit = {
    VBR = PopL(m);
    Cycles(3)
}

function execute_LDS_MACH (m : bits(4)) -> unit = {
    MACH = rGPR(m);
    Cycles(1)
}

function execute_LDS_MACL (m : bits(4)) -> unit = {
    MACL = rGPR(m);
    Cycles(1)
}

function execute_LDS_PR (m : bits(4)) -> unit = {
    PR = rGPR(m);
    Cycles(1)
}

function execute_LDSL_MACH (m : bits(4)) -> unit = {
    MACH = PopL(m);
    Cycles(1)
}

function execute_LDSL_MACL (m : bits(4)) -> unit = {
    MACL = PopL(m);
    Cycles(1)
}

function execute_LDSL_PR (m : bits(4)) -> unit = {
    PR = PopL(m);
    Cycles(1)
}

function execute_STC_SR (n : bits(4)) -> unit = {
    wGPR(n, GetSR());
    Cycles(1)
}

function execute_STC_GBR (n : bits(4)) -> unit = {
    wGPR(n, GBR);
    Cycles(1)
}

function execute_STC_VBR (n : bits(4)) -> unit = {
    wGPR(n, VBR);
    Cycles(1)
}

val PushL : (bits(4), bits(32)) -> unit

function PushL (n, v) = {
    let a = rGPR(n) - 0x00000004;
    wGPR(n, a);
    MemWrite32(a, v)
}

function execute_STCL_SR (n : bits(4)) -> unit = {
    PushL(n, GetSR());
    Cycles(2)
}

function execute_STCL_GBR (n : bits(4)) -> unit = {
    PushL(n, GBR);
    Cycles(2)
}

function execute_STCL_VBR (n : bits(4)) -> unit = {
    PushL(n, VBR);
    Cycles(2)
}

function execute_STS_MACH (n : bits(4)) -> unit = {
    wGPR(n, MACH);
    Cycles(1)
}

function execute_STS_MACL (n : bits(4)) -> unit = {
    wGPR(n, MACL);
    Cycles(1)
}

function execute_STS_PR (n : bits(4)) -> unit = {
    wGPR(n, PR);
    Cycles(1)
}

function execute_STSL_MACH (n : bits(4)) -> unit = {
    PushL(n, MACH);
    Cycles(1)
}

function execute_STSL_MACL (n : bits(4)) -> unit = {
    PushL(n, MACL);
    Cycles(1)
}

function execute_STSL_PR (n : bits(4)) -> unit = {
    PushL(n, PR);
    Cycles(1)
}

function execute_TRAPA (i : bits(8)) -> unit = {
    Cycles(8);
    Take(i, PC + 0x00000002, BranchType_CALL)
}

/** RTE pops PC and then SR before its delay slot runs. */

function execute_RTE () -> unit = {
    let sp = rGPR(0xF);
    let pc = MemRead32(sp);
    let sr = MemRead32(sp + 0x00000004);
    wGPR(0xF, sp + 0x00000008);
    SetSR(sr);
    Cycles(4);
    DelaySlot(pc);
    BranchTo(pc, BranchType_RET)
}

/** Data transfer. */

function execute_MOV (m : bits(4), n : bits(4)) -> unit = {
    wGPR(n, rGPR(m));
    Cycles(1)
}

function execute_MOV_imm (i : bits(8), n : bits(4)) -> unit = {
    wGPR(n, SignExtend(i, 32));
    Cycles(1)
}

function execute_MOVW_pc (d : bits(8), n : bits(4)) -> unit = {
    wGPR(n, SignExtend(MemRead16(PCData() + Disp8(d, 1)), 32));
    Cycles(1)
}

function execute_MOVL_pc (d : bits(8), n : bits(4)) -> unit = {
    let base = PCData() & 0xFFFFFFFC;
    wGPR(n, MemRead32(base + Disp8(d, 2)));
    Cycles(1)
}

function execute_MOVA (d : bits(8)) -> unit = {
    let base = PCData() & 0xFFFFFFFC;
    wGPR(0x0, base + Disp8(d, 2));
    Cycles(1)
}

function execute_MOVT (n : bits(4)) -> unit = {
    wGPR(n, ZeroExtend(T, 32));
    Cycles(1)
}

val Load : (bits(32), int) -> bits(32)

function Load (a, size) =
    if size == 1 then SignExtend(MemRead8(a), 32)
    else if size == 2 then SignExtend(MemRead16(a), 32)
    else MemRead32(a)

val Store : (bits(32), bits(32), int) -> unit

function Store (a, v, size) =
    if size == 1 then MemWrite8(a, v[7 .. 0])
    else if size == 2 then MemWrite16(a, v[15 .. 0])
    else MemWrite32(a, v)

val Size : bits(2) -> int

function Size (s) = if s == 0b00 then 1 else if s == 0b01 then 2 else 4

function execute_MOV_store (s : bits(2), m : bits(4), n : bits(4)) -> unit = {
    Store(rGPR(n), rGPR(m), Size(s));
    Cycles(1)
}

function execute_MOV_load (s : bits(2), m : bits(4), n : bits(4)) -> unit = {
    wGPR(n, Load(rGPR(m), Size(s)));
    Cycles(1)
}

/** @-Rn: Rm is read before Rn is decremented, as the manual's C has it,
   so MOV.L Rn,@-Rn stores the old Rn. */

function execute_MOV_predec (s : bits(2), m : bits(4), n : bits(4)) -> unit = {
    let k = Size(s);
    let v = rGPR(m);
    let a = rGPR(n) - get_slice_int(32, k, 0);
    wGPR(n, a);
    Store(a, v, k);
    Cycles(1)
}

/** @Rm+: the loaded value wins when m is n. */

function execute_MOV_postinc (s : bits(2), m : bits(4), n : bits(4)) -> unit = {
    let k = Size(s);
    let a = rGPR(m);
    let v = Load(a, k);
    if m != n then wGPR(m, a + get_slice_int(32, k, 0));
    wGPR(n, v);
    Cycles(1)
}

function execute_MOV_store_r0 (s : bits(2), m : bits(4), n : bits(4)) -> unit = {
    Store(rGPR(n) + R0(), rGPR(m), Size(s));
    Cycles(1)
}

function execute_MOV_load_r0 (s : bits(2), m : bits(4), n : bits(4)) -> unit = {
    wGPR(n, Load(rGPR(m) + R0(), Size(s)));
    Cycles(1)
}

function execute_MOVL_store_disp (d : bits(4), m : bits(4), n : bits(4)) -> unit = {
    MemWrite32(rGPR(n) + Disp4(d, 2), rGPR(m));
    Cycles(1)
}

function execute_MOVL_load_disp (d : bits(4), m : bits(4), n : bits(4)) -> unit = {
    wGPR(n, MemRead32(rGPR(m) + Disp4(d, 2)));
    Cycles(1)
}

function execute_MOVB_store_disp (d : bits(4), n : bits(4)) -> unit = {
    MemWrite8(rGPR(n) + Disp4(d, 0), R0()[7 .. 0]);
    Cycles(1)
}

function execute_MOVW_store_disp (d : bits(4), n : bits(4)) -> unit = {
    MemWrite16(rGPR(n) + Disp4(d, 1), R0()[15 .. 0]);
    Cycles(1)
}

function execute_MOVB_load_disp (d : bits(4), m : bits(4)) -> unit = {
    wGPR(0x0, SignExtend(MemRead8(rGPR(m) + Disp4(d, 0)), 32));
    Cycles(1)
}

function execute_MOVW_load_disp (d : bits(4), m : bits(4)) -> unit = {
    wGPR(0x0, SignExtend(MemRead16(rGPR(m) + Disp4(d, 1)), 32));
    Cycles(1)
}

function execute_MOV_store_gbr (s : bits(2), d : bits(8)) -> unit = {
    let k = Size(s);
    let sh : int = if k == 1 then 0 else if k == 2 then 1 else 2;
    Store(GBR + Disp8(d, sh), R0(), k);
    Cycles(1)
}

function execute_MOV_load_gbr (s : bits(2), d : bits(8)) -> unit = {
    let k = Size(s);
    let sh : int = if k == 1 then 0 else if k == 2 then 1 else 2;
    wGPR(0x0, Load(GBR + Disp8(d, sh), k));
    Cycles(1)
}

function execute_SWAPB (m : bits(4), n : bits(4)) -> unit = {
    let v = rGPR(m);
    wGPR(n, v[31 .. 16] @ v[7 .. 0] @ v[15 .. 8]);
    Cycles(1)
}

function execute_SWAPW (m : bits(4), n : bits(4)) -> unit = {
    let v = rGPR(m);
    wGPR(n, v[15 .. 0] @ v[31 .. 16]);
    Cycles(1)
}

function execute_XTRCT (m : bits(4), n : bits(4)) -> unit = {
    wGPR(n, rGPR(m)[15 .. 0] @ rGPR(n)[31 .. 16]);
    Cycles(1)
}

/** Arithmetic. */

function execute_ADD (m : bits(4), n : bits(4)) -> unit = {
    wGPR(n, rGPR(n) + rGPR(m));
    Cycles(1)
}

function execute_ADD_imm (i : bits(8), n : bits(4)) -> unit = {
    wGPR(n, rGPR(n) + SignExtend(i, 32));
    Cycles(1)
}

function execute_ADDC (m : bits(4), n : bits(4)) -> unit = {
    let r = Add33(rGPR(n), rGPR(m), T);
    wGPR(n, r[31 .. 0]);
    T = [r[32]];
    Cycles(1)
}

function execute_ADDV (m : bits(4), n : bits(4)) -> unit = {
    let x = rGPR(n);
    let y = rGPR(m);
    let r = x + y;
    wGPR(n, r);
    T = [(not_vec(xor_vec(x, y)) & xor_vec(x, r))[31]];
    Cycles(1)
}

function execute_SUB (m : bits(4), n : bits(4)) -> unit = {
    wGPR(n, rGPR(n) - rGPR(m));
    Cycles(1)
}

function execute_SUBC (m : bits(4), n : bits(4)) -> unit = {
    let r = Sub33(rGPR(n), rGPR(m), T);
    wGPR(n, r[31 .. 0]);
    T = [r[32]];
    Cycles(1)
}

function execute_SUBV (m : bits(4), n : bits(4)) -> unit = {
    let x = rGPR(n);
    let y = rGPR(m);
    let r = x - y;
    wGPR(n, r);
    T = [(xor_vec(x, y) & xor_vec(x, r))[31]];
    Cycles(1)
}

function execute_NEG (m : bits(4), n : bits(4)) -> unit = {
    wGPR(n, 0x00000000 - rGPR(m));
    Cycles(1)
}

function execute_NEGC (m : bits(4), n : bits(4)) -> unit = {
    let r = Sub33(0x00000000, rGPR(m), T);
    wGPR(n, r[31 .. 0]);
    T = [r[32]];
    Cycles(1)
}

function execute_CMP_EQ_imm (i : bits(8)) -> unit = {
    T = Bit(R0() == SignExtend(i, 32));
    Cycles(1)
}

function execute_CMP_EQ (m : bits(4), n : bits(4)) -> unit = {
    T = Bit(rGPR(n) == rGPR(m));
    Cycles(1)
}

function execute_CMP_HS (m : bits(4), n : bits(4)) -> unit = {
    T = Bit(unsigned(rGPR(n)) >= unsigned(rGPR(m)));
    Cycles(1)
}

function execute_CMP_GE (m : bits(4), n : bits(4)) -> unit = {
    T = Bit(signed(rGPR(n)) >= signed(rGPR(m)));
    Cycles(1)
}

function execute_CMP_HI (m : bits(4), n : bits(4)) -> unit = {
    T = Bit(unsigned(rGPR(n)) > unsigned(rGPR(m)));
    Cycles(1)
}

function execute_CMP_GT (m : bits(4), n : bits(4)) -> unit = {
    T = Bit(signed(rGPR(n)) > signed(rGPR(m)));
    Cycles(1)
}

function execute_CMP_PZ (n : bits(4)) -> unit = {
    T = Bit(rGPR(n)[31] == bitzero);
    Cycles(1)
}

function execute_CMP_PL (n : bits(4)) -> unit = {
    let v = rGPR(n);
    T = Bit(v[31] == bitzero & v != 0x00000000);
    Cycles(1)
}

/** T is 1 when some byte of Rn equals the same byte of Rm. */

function execute_CMP_STR (m : bits(4), n : bits(4)) -> unit = {
    let x = xor_vec(rGPR(n), rGPR(m));
    T = Bit(x[31 .. 24] == 0x00 | x[23 .. 16] == 0x00 | x[15 .. 8] == 0x00 | x[7 .. 0] == 0x00);
    Cycles(1)
}

function execute_DT (n : bits(4)) -> unit = {
    let v = rGPR(n) - 0x00000001;
    wGPR(n, v);
    T = Bit(v == 0x00000000);
    Cycles(1)
}

function execute_EXTSB (m : bits(4), n : bits(4)) -> unit = {
    wGPR(n, SignExtend(rGPR(m)[7 .. 0], 32));
    Cycles(1)
}

function execute_EXTSW (m : bits(4), n : bits(4)) -> unit = {
    wGPR(n, SignExtend(rGPR(m)[15 .. 0], 32));
    Cycles(1)
}

function execute_EXTUB (m : bits(4), n : bits(4)) -> unit = {
    wGPR(n, ZeroExtend(rGPR(m)[7 .. 0], 32));
    Cycles(1)
}

function execute_EXTUW (m : bits(4), n : bits(4)) -> unit = {
    wGPR(n, ZeroExtend(rGPR(m)[15 .. 0], 32));
    Cycles(1)
}

/** Division steps. */

function execute_DIV0U () -> unit = {
    M = 0b0;
    Q = 0b0;
    T = 0b0;
    Cycles(1)
}

function execute_DIV0S (m : bits(4), n : bits(4)) -> unit = {
    let q = [rGPR(n)[31]];
    let mm = [rGPR(m)[31]];
    Q = q;
    M = mm;
    T = xor_vec(q, mm);
    Cycles(1)
}

/** One step: Rn shifts left through T; the divisor is subtracted when the
   old Q equals M and added otherwise; Q becomes the old Rn bit 31 xor the
   step's carry or borrow xor M, and T is Q == M. With m equal to n the
   divisor is the shifted Rn, as the manual's C reads it. */

function execute_DIV1 (m : bits(4), n : bits(4)) -> unit = {
    let oq = Q;
    let x = rGPR(n);
    let hi = [x[31]];
    let r = x[30 .. 0] @ T;
    let y = if m == n then r else rGPR(m);
    let sub = oq == M;
    let s : bits(33) = if sub then Sub33(r, y, 0b0) else Add33(r, y, 0b0);
    wGPR(n, s[31 .. 0]);
    let q = xor_vec(xor_vec(hi, [s[32]]), M);
    Q = q;
    T = Bit(q == M);
    Cycles(1)
}

/** Multiplies. */

function execute_MULL (m : bits(4), n : bits(4)) -> unit = {
    MACL = mult_bits(rGPR(n), rGPR(m));
    Cycles(2)
}

function execute_MULSW (m : bits(4), n : bits(4)) -> unit = {
    MACL = mult_bits(SignExtend(rGPR(n)[15 .. 0], 32), SignExtend(rGPR(m)[15 .. 0], 32));
    Cycles(1)
}

function execute_MULUW (m : bits(4), n : bits(4)) -> unit = {
    MACL = mult_bits(ZeroExtend(rGPR(n)[15 .. 0], 32), ZeroExtend(rGPR(m)[15 .. 0], 32));
    Cycles(1)
}

function execute_DMULSL (m : bits(4), n : bits(4)) -> unit = {
    let p : bits(64) = mult_bits(SignExtend(rGPR(n), 64), SignExtend(rGPR(m), 64));
    MACH = p[63 .. 32];
    MACL = p[31 .. 0];
    Cycles(2)
}

function execute_DMULUL (m : bits(4), n : bits(4)) -> unit = {
    let p : bits(64) = mult_bits(ZeroExtend(rGPR(n), 64), ZeroExtend(rGPR(m), 64));
    MACH = p[63 .. 32];
    MACL = p[31 .. 0];
    Cycles(2)
}

/** MAC.W: with S clear the 32-bit product is added to the 64-bit MAC; with
   S set it is added to MACL saturating at 32 bits, and an overflow sets
   MACH bit 0. */

function execute_MACW (m : bits(4), n : bits(4)) -> unit = {
    let an = rGPR(n);
    let x = MemRead16(an);
    wGPR(n, an + 0x00000002);
    let am = rGPR(m);
    let y = MemRead16(am);
    wGPR(m, am + 0x00000002);
    let p : bits(32) = mult_bits(SignExtend(x, 32), SignExtend(y, 32));
    if S == 0b1 then {
        let l = MACL;
        let r = l + p;
        let ov = (not_vec(xor_vec(l, p)) & xor_vec(l, r))[31] == bitone;
        if ov then {
            MACL = if p[31] == bitone then 0x80000000 else 0x7FFFFFFF;
            MACH = MACH | 0x00000001
        } else MACL = r
    } else {
        let r : bits(64) = (MACH @ MACL) + SignExtend(p, 64);
        MACH = r[63 .. 32];
        MACL = r[31 .. 0]
    };
    Cycles(3)
}

/** MAC.L: the 64-bit product is added to MAC; with S set the sum saturates
   to the 48-bit range, toward the product's sign. */

function execute_MACL (m : bits(4), n : bits(4)) -> unit = {
    let an = rGPR(n);
    let x = MemRead32(an);
    wGPR(n, an + 0x00000004);
    let am = rGPR(m);
    let y = MemRead32(am);
    wGPR(m, am + 0x00000004);
    let p : bits(64) = mult_bits(SignExtend(x, 64), SignExtend(y, 64));
    let r : bits(64) = (MACH @ MACL) + p;
    let neg = xor_vec([x[31]], [y[31]]) == 0b1;
    let top = r[63 .. 47];
    let out = top != sail_zeros(17) & top != sail_ones(17);
    let v : bits(64) = if S == 0b1 & out then (if neg then 0xFFFF800000000000 else 0x00007FFFFFFFFFFF) else r;
    MACH = v[63 .. 32];
    MACL = v[31 .. 0];
    Cycles(3)
}

/** Logic. */

function execute_AND (m : bits(4), n : bits(4)) -> unit = {
    wGPR(n, rGPR(n) & rGPR(m));
    Cycles(1)
}

function execute_AND_imm (i : bits(8)) -> unit = {
    wGPR(0x0, R0() & ZeroExtend(i, 32));
    Cycles(1)
}

function execute_OR (m : bits(4), n : bits(4)) -> unit = {
    wGPR(n, rGPR(n) | rGPR(m));
    Cycles(1)
}

function execute_OR_imm (i : bits(8)) -> unit = {
    wGPR(0x0, R0() | ZeroExtend(i, 32));
    Cycles(1)
}

function execute_XOR (m : bits(4), n : bits(4)) -> unit = {
    wGPR(n, xor_vec(rGPR(n), rGPR(m)));
    Cycles(1)
}

function execute_XOR_imm (i : bits(8)) -> unit = {
    wGPR(0x0, xor_vec(R0(), ZeroExtend(i, 32)));
    Cycles(1)
}

function execute_NOT (m : bits(4), n : bits(4)) -> unit = {
    wGPR(n, not_vec(rGPR(m)));
    Cycles(1)
}

function execute_TST (m : bits(4), n : bits(4)) -> unit = {
    T = Bit((rGPR(n) & rGPR(m)) == 0x00000000);
    Cycles(1)
}

function execute_TST_imm (i : bits(8)) -> unit = {
    T = Bit((R0() & ZeroExtend(i, 32)) == 0x00000000);
    Cycles(1)
}

function execute_TSTB_gbr (i : bits(8)) -> unit = {
    T = Bit((MemRead8(GBR + R0()) & i) == 0x00);
    Cycles(3)
}

function execute_ANDB_gbr (i : bits(8)) -> unit = {
    let a = GBR + R0();
    MemWrite8(a, MemRead8(a) & i);
    Cycles(3)
}

function execute_ORB_gbr (i : bits(8)) -> unit = {
    let a = GBR + R0();
    MemWrite8(a, MemRead8(a) | i);
    Cycles(3)
}

function execute_XORB_gbr (i : bits(8)) -> unit = {
    let a = GBR + R0();
    MemWrite8(a, xor_vec(MemRead8(a), i));
    Cycles(3)
}

function execute_TASB (n : bits(4)) -> unit = {
    let a = rGPR(n);
    let v = MemRead8(a);
    T = Bit(v == 0x00);
    MemWrite8(a, v | 0x80);
    Cycles(4)
}

/** Shifts. */

function execute_SHLL (n : bits(4)) -> unit = {
    let v = rGPR(n);
    T = [v[31]];
    wGPR(n, v[30 .. 0] @ 0b0);
    Cycles(1)
}

function execute_SHAL (n : bits(4)) -> unit = {
    let v = rGPR(n);
    T = [v[31]];
    wGPR(n, v[30 .. 0] @ 0b0);
    Cycles(1)
}

function execute_SHLR (n : bits(4)) -> unit = {
    let v = rGPR(n);
    T = [v[0]];
    wGPR(n, 0b0 @ v[31 .. 1]);
    Cycles(1)
}

function execute_SHAR (n : bits(4)) -> unit = {
    let v = rGPR(n);
    T = [v[0]];
    wGPR(n, [v[31]] @ v[31 .. 1]);
    Cycles(1)
}

function execute_ROTL (n : bits(4)) -> unit = {
    let v = rGPR(n);
    T = [v[31]];
    wGPR(n, v[30 .. 0] @ [v[31]]);
    Cycles(1)
}

function execute_ROTR (n : bits(4)) -> unit = {
    let v = rGPR(n);
    T = [v[0]];
    wGPR(n, [v[0]] @ v[31 .. 1]);
    Cycles(1)
}

function execute_ROTCL (n : bits(4)) -> unit = {
    let v = rGPR(n);
    let t = T;
    T = [v[31]];
    wGPR(n, v[30 .. 0] @ t);
    Cycles(1)
}

function execute_ROTCR (n : bits(4)) -> unit = {
    let v = rGPR(n);
    let t = T;
    T = [v[0]];
    wGPR(n, t @ v[31 .. 1]);
    Cycles(1)
}

function execute_SHLL2 (n : bits(4)) -> unit = {
    wGPR(n, rGPR(n)[29 .. 0] @ 0b00);
    Cycles(1)
}

function execute_SHLL8 (n : bits(4)) -> unit = {
    wGPR(n, rGPR(n)[23 .. 0] @ 0x00);
    Cycles(1)
}

function execute_SHLL16 (n : bits(4)) -> unit = {
    wGPR(n, rGPR(n)[15 .. 0] @ 0x0000);
    Cycles(1)
}

function execute_SHLR2 (n : bits(4)) -> unit = {
    wGPR(n, 0b00 @ rGPR(n)[31 .. 2]);
    Cycles(1)
}

function execute_SHLR8 (n : bits(4)) -> unit = {
    wGPR(n, 0x00 @ rGPR(n)[31 .. 8]);
    Cycles(1)
}

function execute_SHLR16 (n : bits(4)) -> unit = {
    wGPR(n, 0x0000 @ rGPR(n)[31 .. 16]);
    Cycles(1)
}

/** Branches. A delayed branch takes its target and writes PR before its
   slot runs. */

val Disp12 : bits(12) -> bits(32)

function Disp12 (d) = PCOp() + sail_shiftleft(SignExtend(d, 32), 1)

val DispB : bits(8) -> bits(32)

function DispB (d) = PCOp() + sail_shiftleft(SignExtend(d, 32), 1)

function execute_BT (d : bits(8)) -> unit =
    if T == 0b1 then {
        BranchTo(DispB(d), BranchType_JMP);
        Cycles(3)
    } else Cycles(1)

function execute_BF (d : bits(8)) -> unit =
    if T == 0b0 then {
        BranchTo(DispB(d), BranchType_JMP);
        Cycles(3)
    } else Cycles(1)

function execute_BTS (d : bits(8)) -> unit = {
    let c = T == 0b1;
    let t = DispB(d);
    DelaySlot(if c then t else PC + 0x00000004);
    if c then {
        BranchTo(t, BranchType_JMP);
        Cycles(2)
    } else Cycles(1)
}

function execute_BFS (d : bits(8)) -> unit = {
    let c = T == 0b0;
    let t = DispB(d);
    DelaySlot(if c then t else PC + 0x00000004);
    if c then {
        BranchTo(t, BranchType_JMP);
        Cycles(2)
    } else Cycles(1)
}

function execute_BRA (d : bits(12)) -> unit = {
    let t = Disp12(d);
    Cycles(2);
    DelaySlot(t);
    BranchTo(t, BranchType_JMP)
}

function execute_BSR (d : bits(12)) -> unit = {
    let t = Disp12(d);
    PR = PCOp();
    Cycles(2);
    DelaySlot(t);
    BranchTo(t, BranchType_CALL)
}

function execute_BRAF (m : bits(4)) -> unit = {
    let t = PCOp() + rGPR(m);
    Cycles(2);
    DelaySlot(t);
    BranchTo(t, BranchType_JMP)
}

function execute_BSRF (m : bits(4)) -> unit = {
    let t = PCOp() + rGPR(m);
    PR = PCOp();
    Cycles(2);
    DelaySlot(t);
    BranchTo(t, BranchType_CALL)
}

function execute_JMP (m : bits(4)) -> unit = {
    let t = rGPR(m);
    Cycles(2);
    DelaySlot(t);
    BranchTo(t, BranchType_JMP)
}

function execute_JSR (m : bits(4)) -> unit = {
    let t = rGPR(m);
    PR = PCOp();
    Cycles(2);
    DelaySlot(t);
    BranchTo(t, BranchType_CALL)
}

function execute_RTS () -> unit = {
    let t = PR;
    Cycles(2);
    DelaySlot(t);
    BranchTo(t, BranchType_RET)
}

/** Exception processing for an entry block: kind 0 an exception the
   runtime raises, 1 an interrupt (the mask becomes the interrupt's level
   after SR is stacked), 2 an illegal instruction. */

function execute_ENTRY (k : bits(2), v : bits(8)) -> unit = {
    Cycles(if k == 0b10 then 7 else 8);
    let ret = EntryReturn();
    Push(GetSR());
    Push(ret);
    if k == 0b01 then IMASK = EntryLevel();
    let h = MemRead32(VBR + sail_shiftleft(ZeroExtend(v, 32), 2));
    BranchTo(h, BranchType_JMP)
}

val __DecodeSH : bits(16) -> unit

scattered function __DecodeSH

function clause __DecodeSH (0x0008) = execute_CLRT()
function clause __DecodeSH (0x0009) = execute_NOP()
function clause __DecodeSH (0x000B) = execute_RTS()
function clause __DecodeSH (0x0018) = execute_SETT()
function clause __DecodeSH (0x0019) = execute_DIV0U()
function clause __DecodeSH (0x001B) = execute_SLEEP()
function clause __DecodeSH (0x0028) = execute_CLRMAC()
function clause __DecodeSH (0x002B) = execute_RTE()
function clause __DecodeSH (0b0000 @ n : bits(4) @ 0x02) = execute_STC_SR(n)
function clause __DecodeSH (0b0000 @ n : bits(4) @ 0x12) = execute_STC_GBR(n)
function clause __DecodeSH (0b0000 @ n : bits(4) @ 0x22) = execute_STC_VBR(n)
function clause __DecodeSH (0b0000 @ m : bits(4) @ 0x03) = execute_BSRF(m)
function clause __DecodeSH (0b0000 @ m : bits(4) @ 0x23) = execute_BRAF(m)
function clause __DecodeSH (0b0000 @ n : bits(4) @ m : bits(4) @ 0x4) = execute_MOV_store_r0(0b00, m, n)
function clause __DecodeSH (0b0000 @ n : bits(4) @ m : bits(4) @ 0x5) = execute_MOV_store_r0(0b01, m, n)
function clause __DecodeSH (0b0000 @ n : bits(4) @ m : bits(4) @ 0x6) = execute_MOV_store_r0(0b10, m, n)
function clause __DecodeSH (0b0000 @ n : bits(4) @ m : bits(4) @ 0x7) = execute_MULL(m, n)
function clause __DecodeSH (0b0000 @ n : bits(4) @ 0x0A) = execute_STS_MACH(n)
function clause __DecodeSH (0b0000 @ n : bits(4) @ 0x1A) = execute_STS_MACL(n)
function clause __DecodeSH (0b0000 @ n : bits(4) @ 0x2A) = execute_STS_PR(n)
function clause __DecodeSH (0b0000 @ n : bits(4) @ 0x29) = execute_MOVT(n)
function clause __DecodeSH (0b0000 @ n : bits(4) @ m : bits(4) @ 0xC) = execute_MOV_load_r0(0b00, m, n)
function clause __DecodeSH (0b0000 @ n : bits(4) @ m : bits(4) @ 0xD) = execute_MOV_load_r0(0b01, m, n)
function clause __DecodeSH (0b0000 @ n : bits(4) @ m : bits(4) @ 0xE) = execute_MOV_load_r0(0b10, m, n)
function clause __DecodeSH (0b0001 @ n : bits(4) @ m : bits(4) @ d : bits(4)) = execute_MOVL_store_disp(d, m, n)
function clause __DecodeSH (0b0010 @ n : bits(4) @ m : bits(4) @ 0x0) = execute_MOV_store(0b00, m, n)
function clause __DecodeSH (0b0010 @ n : bits(4) @ m : bits(4) @ 0x1) = execute_MOV_store(0b01, m, n)
function clause __DecodeSH (0b0010 @ n : bits(4) @ m : bits(4) @ 0x2) = execute_MOV_store(0b10, m, n)
function clause __DecodeSH (0b0010 @ n : bits(4) @ m : bits(4) @ 0x4) = execute_MOV_predec(0b00, m, n)
function clause __DecodeSH (0b0010 @ n : bits(4) @ m : bits(4) @ 0x5) = execute_MOV_predec(0b01, m, n)
function clause __DecodeSH (0b0010 @ n : bits(4) @ m : bits(4) @ 0x6) = execute_MOV_predec(0b10, m, n)
function clause __DecodeSH (0b0010 @ n : bits(4) @ m : bits(4) @ 0x7) = execute_DIV0S(m, n)
function clause __DecodeSH (0b0010 @ n : bits(4) @ m : bits(4) @ 0x8) = execute_TST(m, n)
function clause __DecodeSH (0b0010 @ n : bits(4) @ m : bits(4) @ 0x9) = execute_AND(m, n)
function clause __DecodeSH (0b0010 @ n : bits(4) @ m : bits(4) @ 0xA) = execute_XOR(m, n)
function clause __DecodeSH (0b0010 @ n : bits(4) @ m : bits(4) @ 0xB) = execute_OR(m, n)
function clause __DecodeSH (0b0010 @ n : bits(4) @ m : bits(4) @ 0xC) = execute_CMP_STR(m, n)
function clause __DecodeSH (0b0010 @ n : bits(4) @ m : bits(4) @ 0xD) = execute_XTRCT(m, n)
function clause __DecodeSH (0b0010 @ n : bits(4) @ m : bits(4) @ 0xE) = execute_MULUW(m, n)
function clause __DecodeSH (0b0010 @ n : bits(4) @ m : bits(4) @ 0xF) = execute_MULSW(m, n)
function clause __DecodeSH (0b0011 @ n : bits(4) @ m : bits(4) @ 0x0) = execute_CMP_EQ(m, n)
function clause __DecodeSH (0b0011 @ n : bits(4) @ m : bits(4) @ 0x2) = execute_CMP_HS(m, n)
function clause __DecodeSH (0b0011 @ n : bits(4) @ m : bits(4) @ 0x3) = execute_CMP_GE(m, n)
function clause __DecodeSH (0b0011 @ n : bits(4) @ m : bits(4) @ 0x4) = execute_DIV1(m, n)
function clause __DecodeSH (0b0011 @ n : bits(4) @ m : bits(4) @ 0x5) = execute_DMULUL(m, n)
function clause __DecodeSH (0b0011 @ n : bits(4) @ m : bits(4) @ 0x6) = execute_CMP_HI(m, n)
function clause __DecodeSH (0b0011 @ n : bits(4) @ m : bits(4) @ 0x7) = execute_CMP_GT(m, n)
function clause __DecodeSH (0b0011 @ n : bits(4) @ m : bits(4) @ 0x8) = execute_SUB(m, n)
function clause __DecodeSH (0b0011 @ n : bits(4) @ m : bits(4) @ 0xA) = execute_SUBC(m, n)
function clause __DecodeSH (0b0011 @ n : bits(4) @ m : bits(4) @ 0xB) = execute_SUBV(m, n)
function clause __DecodeSH (0b0011 @ n : bits(4) @ m : bits(4) @ 0xC) = execute_ADD(m, n)
function clause __DecodeSH (0b0011 @ n : bits(4) @ m : bits(4) @ 0xD) = execute_DMULSL(m, n)
function clause __DecodeSH (0b0011 @ n : bits(4) @ m : bits(4) @ 0xE) = execute_ADDC(m, n)
function clause __DecodeSH (0b0011 @ n : bits(4) @ m : bits(4) @ 0xF) = execute_ADDV(m, n)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0x00) = execute_SHLL(n)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0x01) = execute_SHLR(n)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0x02) = execute_STSL_MACH(n)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0x03) = execute_STCL_SR(n)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0x04) = execute_ROTL(n)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0x05) = execute_ROTR(n)
function clause __DecodeSH (0b0100 @ m : bits(4) @ 0x06) = execute_LDSL_MACH(m)
function clause __DecodeSH (0b0100 @ m : bits(4) @ 0x07) = execute_LDCL_SR(m)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0x08) = execute_SHLL2(n)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0x09) = execute_SHLR2(n)
function clause __DecodeSH (0b0100 @ m : bits(4) @ 0x0A) = execute_LDS_MACH(m)
function clause __DecodeSH (0b0100 @ m : bits(4) @ 0x0B) = execute_JSR(m)
function clause __DecodeSH (0b0100 @ m : bits(4) @ 0x0E) = execute_LDC_SR(m)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0x10) = execute_DT(n)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0x11) = execute_CMP_PZ(n)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0x12) = execute_STSL_MACL(n)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0x13) = execute_STCL_GBR(n)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0x15) = execute_CMP_PL(n)
function clause __DecodeSH (0b0100 @ m : bits(4) @ 0x16) = execute_LDSL_MACL(m)
function clause __DecodeSH (0b0100 @ m : bits(4) @ 0x17) = execute_LDCL_GBR(m)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0x18) = execute_SHLL8(n)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0x19) = execute_SHLR8(n)
function clause __DecodeSH (0b0100 @ m : bits(4) @ 0x1A) = execute_LDS_MACL(m)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0x1B) = execute_TASB(n)
function clause __DecodeSH (0b0100 @ m : bits(4) @ 0x1E) = execute_LDC_GBR(m)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0x20) = execute_SHAL(n)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0x21) = execute_SHAR(n)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0x22) = execute_STSL_PR(n)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0x23) = execute_STCL_VBR(n)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0x24) = execute_ROTCL(n)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0x25) = execute_ROTCR(n)
function clause __DecodeSH (0b0100 @ m : bits(4) @ 0x26) = execute_LDSL_PR(m)
function clause __DecodeSH (0b0100 @ m : bits(4) @ 0x27) = execute_LDCL_VBR(m)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0x28) = execute_SHLL16(n)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0x29) = execute_SHLR16(n)
function clause __DecodeSH (0b0100 @ m : bits(4) @ 0x2A) = execute_LDS_PR(m)
function clause __DecodeSH (0b0100 @ m : bits(4) @ 0x2B) = execute_JMP(m)
function clause __DecodeSH (0b0100 @ m : bits(4) @ 0x2E) = execute_LDC_VBR(m)
function clause __DecodeSH (0b0100 @ n : bits(4) @ m : bits(4) @ 0xF) = execute_MACW(m, n)
function clause __DecodeSH (0b0000 @ n : bits(4) @ m : bits(4) @ 0xF) = execute_MACL(m, n)
function clause __DecodeSH (0b0101 @ n : bits(4) @ m : bits(4) @ d : bits(4)) = execute_MOVL_load_disp(d, m, n)
function clause __DecodeSH (0b0110 @ n : bits(4) @ m : bits(4) @ 0x0) = execute_MOV_load(0b00, m, n)
function clause __DecodeSH (0b0110 @ n : bits(4) @ m : bits(4) @ 0x1) = execute_MOV_load(0b01, m, n)
function clause __DecodeSH (0b0110 @ n : bits(4) @ m : bits(4) @ 0x2) = execute_MOV_load(0b10, m, n)
function clause __DecodeSH (0b0110 @ n : bits(4) @ m : bits(4) @ 0x3) = execute_MOV(m, n)
function clause __DecodeSH (0b0110 @ n : bits(4) @ m : bits(4) @ 0x4) = execute_MOV_postinc(0b00, m, n)
function clause __DecodeSH (0b0110 @ n : bits(4) @ m : bits(4) @ 0x5) = execute_MOV_postinc(0b01, m, n)
function clause __DecodeSH (0b0110 @ n : bits(4) @ m : bits(4) @ 0x6) = execute_MOV_postinc(0b10, m, n)
function clause __DecodeSH (0b0110 @ n : bits(4) @ m : bits(4) @ 0x7) = execute_NOT(m, n)
function clause __DecodeSH (0b0110 @ n : bits(4) @ m : bits(4) @ 0x8) = execute_SWAPB(m, n)
function clause __DecodeSH (0b0110 @ n : bits(4) @ m : bits(4) @ 0x9) = execute_SWAPW(m, n)
function clause __DecodeSH (0b0110 @ n : bits(4) @ m : bits(4) @ 0xA) = execute_NEGC(m, n)
function clause __DecodeSH (0b0110 @ n : bits(4) @ m : bits(4) @ 0xB) = execute_NEG(m, n)
function clause __DecodeSH (0b0110 @ n : bits(4) @ m : bits(4) @ 0xC) = execute_EXTUB(m, n)
function clause __DecodeSH (0b0110 @ n : bits(4) @ m : bits(4) @ 0xD) = execute_EXTUW(m, n)
function clause __DecodeSH (0b0110 @ n : bits(4) @ m : bits(4) @ 0xE) = execute_EXTSB(m, n)
function clause __DecodeSH (0b0110 @ n : bits(4) @ m : bits(4) @ 0xF) = execute_EXTSW(m, n)
function clause __DecodeSH (0b0111 @ n : bits(4) @ i : bits(8)) = execute_ADD_imm(i, n)
function clause __DecodeSH (0x80 @ n : bits(4) @ d : bits(4)) = execute_MOVB_store_disp(d, n)
function clause __DecodeSH (0x81 @ n : bits(4) @ d : bits(4)) = execute_MOVW_store_disp(d, n)
function clause __DecodeSH (0x84 @ m : bits(4) @ d : bits(4)) = execute_MOVB_load_disp(d, m)
function clause __DecodeSH (0x85 @ m : bits(4) @ d : bits(4)) = execute_MOVW_load_disp(d, m)
function clause __DecodeSH (0x88 @ i : bits(8)) = execute_CMP_EQ_imm(i)
function clause __DecodeSH (0x89 @ d : bits(8)) = execute_BT(d)
function clause __DecodeSH (0x8B @ d : bits(8)) = execute_BF(d)
function clause __DecodeSH (0x8D @ d : bits(8)) = execute_BTS(d)
function clause __DecodeSH (0x8F @ d : bits(8)) = execute_BFS(d)
function clause __DecodeSH (0b1001 @ n : bits(4) @ d : bits(8)) = execute_MOVW_pc(d, n)
function clause __DecodeSH (0b1010 @ d : bits(12)) = execute_BRA(d)
function clause __DecodeSH (0b1011 @ d : bits(12)) = execute_BSR(d)
function clause __DecodeSH (0xC0 @ d : bits(8)) = execute_MOV_store_gbr(0b00, d)
function clause __DecodeSH (0xC1 @ d : bits(8)) = execute_MOV_store_gbr(0b01, d)
function clause __DecodeSH (0xC2 @ d : bits(8)) = execute_MOV_store_gbr(0b10, d)
function clause __DecodeSH (0xC3 @ i : bits(8)) = execute_TRAPA(i)
function clause __DecodeSH (0xC4 @ d : bits(8)) = execute_MOV_load_gbr(0b00, d)
function clause __DecodeSH (0xC5 @ d : bits(8)) = execute_MOV_load_gbr(0b01, d)
function clause __DecodeSH (0xC6 @ d : bits(8)) = execute_MOV_load_gbr(0b10, d)
function clause __DecodeSH (0xC7 @ d : bits(8)) = execute_MOVA(d)
function clause __DecodeSH (0xC8 @ i : bits(8)) = execute_TST_imm(i)
function clause __DecodeSH (0xC9 @ i : bits(8)) = execute_AND_imm(i)
function clause __DecodeSH (0xCA @ i : bits(8)) = execute_XOR_imm(i)
function clause __DecodeSH (0xCB @ i : bits(8)) = execute_OR_imm(i)
function clause __DecodeSH (0xCC @ i : bits(8)) = execute_TSTB_gbr(i)
function clause __DecodeSH (0xCD @ i : bits(8)) = execute_ANDB_gbr(i)
function clause __DecodeSH (0xCE @ i : bits(8)) = execute_XORB_gbr(i)
function clause __DecodeSH (0xCF @ i : bits(8)) = execute_ORB_gbr(i)
function clause __DecodeSH (0b1101 @ n : bits(4) @ d : bits(8)) = execute_MOVL_pc(d, n)
function clause __DecodeSH (0b1110 @ n : bits(4) @ i : bits(8)) = execute_MOV_imm(i, n)

val __EntrySH : bits(10) -> unit

scattered function __EntrySH

function clause __EntrySH (0b00 @ v : bits(8)) = execute_ENTRY(0b00, v)
function clause __EntrySH (0b01 @ v : bits(8)) = execute_ENTRY(0b01, v)
function clause __EntrySH (0b10 @ v : bits(8)) = execute_ENTRY(0b10, v)
