/*!
The Hitachi SH-4 (SH7750 family) overlay on sh2.sail: the integer and
system part. Part of relift, MIT licensed. The semantics follow the Renesas
SH-4 Software Manual (REJ09B0318); the RTE delay slot and the stored RB bit
follow SingleStepTests sh4, which comes from a Dreamcast core.

State added after the SH-2's: the SR bits MD, RB, BL and FD as registers of
their own, SSR, SPC, SGR, DBR, and the exception registers TRA, EXPEVT and
INTEVT. The banks are physical: R0 to R7 (rGPR) are always the selected
bank and rBANK and wBANK the other one, so RB holds the bank in use, MD and
RB together, and an SR write that changes it swaps the two banks.

Privileged instructions are not checked against MD (the machines relift
targets run in privileged mode), and the FPU encodings are not here yet:
they decode as illegal instructions.

Exception processing (__EntrySH) saves SR in SSR, the return address in SPC
and R15 in SGR, sets MD, RB and BL, and jumps to VBR plus 0x100 (general),
0x400 (TLB miss, EXPEVT 0x040 or 0x060) or 0x600 (an interrupt). Its vector
is the exception code divided by 32 (EXPEVT for kinds 0 and 2, INTEVT for
kind 1); the illegal kind's vectors 4 and 6 are the general and the slot
illegal instruction, codes 0x180 and 0x1A0. An interrupt leaves the mask as
it is.

Cut line added: rBANK and wBANK for the other bank's R0 to R7; SH4_Pref for
PREF, given the address and whether it is in the store queue area
(0xE0000000 to 0xE3FFFFFF), SH4_Cache for the cache operations (0 OCBI,
1 OCBP, 2 OCBWB, 3 MOVCA.L) and SH4_Ldtlb for LDTLB, which the runtime
implements.
*/

register MD : bits(1)
register RB : bits(1)
register BL : bits(1)
register FD : bits(1)
register SSR : bits(32)
register SPC : bits(32)
register SGR : bits(32)
register DBR : bits(32)
register TRA : bits(32)
register EXPEVT : bits(32)
register INTEVT : bits(32)

val rBANK : bits(3) -> bits(32)

val wBANK : (bits(3), bits(32)) -> unit

val SH4_Pref : (bits(32), bits(1)) -> unit

val SH4_Cache : (int, bits(32)) -> unit

val SH4_Ldtlb : unit -> unit

/** SR, whole: MD RB BL at bits 30 to 28, FD at 15, M Q I3-I0 at 9 to 4, S
   and T at 1 and 0. */

function GetSR () = 0b0 @ MD @ RB @ BL @ 0x000 @ FD @ 0b00000 @ M @ Q @ IMASK @ 0b00 @ S @ T

val SwapBank : bits(3) -> unit

function SwapBank (i) = {
    let a = rGPR(0b0 @ i);
    wGPR(0b0 @ i, rBANK(i));
    wBANK(i, a)
}

/** Writing SR selects bank 1 when MD and RB are both set; RB keeps that
   bank, and a change swaps R0 to R7 with the other bank. */

function SetSR (v) = {
    let old = RB;
    let rb = [v[30]] & [v[29]];
    MD = [v[30]];
    RB = rb;
    BL = [v[28]];
    FD = [v[15]];
    M = [v[9]];
    Q = [v[8]];
    IMASK = v[7 .. 4];
    S = [v[1]];
    T = [v[0]];
    if old != rb then {
        SwapBank(0b000);
        SwapBank(0b001);
        SwapBank(0b010);
        SwapBank(0b011);
        SwapBank(0b100);
        SwapBank(0b101);
        SwapBank(0b110);
        SwapBank(0b111)
    }
}

/** Exception entry: SSR, SPC and SGR, then privileged mode on bank 1 with
   exceptions blocked. */

val Enter : bits(32) -> unit

function Enter (ret) = {
    SSR = GetSR();
    SPC = ret;
    SGR = rGPR(0xF);
    SetSR(GetSR() | 0x70000000)
}

function execute_TRAPA (i : bits(8)) -> unit = {
    Cycles(7);
    TRA = sail_shiftleft(ZeroExtend(i, 32), 2);
    EXPEVT = 0x00000160;
    Enter(PC + 0x00000002);
    BranchTo(VBR + 0x00000100, BranchType_CALL)
}

/** RTE: the delay slot runs with the old SR and bank, and then SR becomes
   SSR. */

function execute_RTE () -> unit = {
    let pc = SPC;
    let sr = SSR;
    Cycles(5);
    DelaySlot(pc);
    SetSR(sr);
    BranchTo(pc, BranchType_RET)
}

function execute_ENTRY (k : bits(2), v : bits(8)) -> unit = {
    Cycles(5);
    let ret = EntryReturn();
    let code : bits(32) = if k == 0b10 then (if v == 0x06 then 0x000001A0 else 0x00000180) else sail_shiftleft(ZeroExtend(v, 32), 5);
    if k == 0b01 then INTEVT = code else EXPEVT = code;
    Enter(ret);
    let off : bits(32) = if k == 0b01 then 0x00000600 else if code == 0x00000040 | code == 0x00000060 then 0x00000400 else 0x00000100;
    BranchTo(VBR + off, BranchType_JMP)
}

/** Control registers. */

function execute_LDC_SSR (m : bits(4)) -> unit = {
    SSR = rGPR(m);
    Cycles(1)
}

function execute_LDC_SPC (m : bits(4)) -> unit = {
    SPC = rGPR(m);
    Cycles(1)
}

function execute_LDC_DBR (m : bits(4)) -> unit = {
    DBR = rGPR(m);
    Cycles(1)
}

function execute_LDC_BANK (m : bits(4), n : bits(3)) -> unit = {
    wBANK(n, rGPR(m));
    Cycles(1)
}

function execute_LDCL_SSR (m : bits(4)) -> unit = {
    SSR = PopL(m);
    Cycles(1)
}

function execute_LDCL_SPC (m : bits(4)) -> unit = {
    SPC = PopL(m);
    Cycles(1)
}

function execute_LDCL_DBR (m : bits(4)) -> unit = {
    DBR = PopL(m);
    Cycles(1)
}

function execute_LDCL_BANK (m : bits(4), n : bits(3)) -> unit = {
    wBANK(n, PopL(m));
    Cycles(1)
}

function execute_STC_SSR (n : bits(4)) -> unit = {
    wGPR(n, SSR);
    Cycles(2)
}

function execute_STC_SPC (n : bits(4)) -> unit = {
    wGPR(n, SPC);
    Cycles(2)
}

function execute_STC_SGR (n : bits(4)) -> unit = {
    wGPR(n, SGR);
    Cycles(3)
}

function execute_STC_DBR (n : bits(4)) -> unit = {
    wGPR(n, DBR);
    Cycles(2)
}

function execute_STC_BANK (m : bits(3), n : bits(4)) -> unit = {
    wGPR(n, rBANK(m));
    Cycles(2)
}

function execute_STCL_SSR (n : bits(4)) -> unit = {
    PushL(n, SSR);
    Cycles(2)
}

function execute_STCL_SPC (n : bits(4)) -> unit = {
    PushL(n, SPC);
    Cycles(2)
}

function execute_STCL_SGR (n : bits(4)) -> unit = {
    PushL(n, SGR);
    Cycles(3)
}

function execute_STCL_DBR (n : bits(4)) -> unit = {
    PushL(n, DBR);
    Cycles(2)
}

function execute_STCL_BANK (m : bits(3), n : bits(4)) -> unit = {
    PushL(n, rBANK(m));
    Cycles(2)
}

function execute_CLRS () -> unit = {
    S = 0b0;
    Cycles(1)
}

function execute_SETS () -> unit = {
    S = 0b1;
    Cycles(1)
}

/** Dynamic shifts: Rm positive shifts left by its low five bits, negative
   shifts right by 32 minus them (by 32 when they are 0). */

function execute_SHAD (m : bits(4), n : bits(4)) -> unit = {
    let s = rGPR(m);
    let v = rGPR(n);
    let k = s[4 .. 0];
    let r : bits(32) =
        if s[31] == bitzero then sail_shiftleft(v, unsigned(k))
        else if k == 0b00000 then (if v[31] == bitone then 0xFFFFFFFF else 0x00000000)
        else sail_arith_shiftright(v, 32 - unsigned(k));
    wGPR(n, r);
    Cycles(1)
}

function execute_SHLD (m : bits(4), n : bits(4)) -> unit = {
    let s = rGPR(m);
    let v = rGPR(n);
    let k = s[4 .. 0];
    let r : bits(32) =
        if s[31] == bitzero then sail_shiftleft(v, unsigned(k))
        else if k == 0b00000 then 0x00000000
        else sail_shiftright(v, 32 - unsigned(k));
    wGPR(n, r);
    Cycles(1)
}

/** Cache and TLB operations. MOVCA.L stores R0 like MOV.L and tells the
   runtime about the line. */

function execute_PREF (n : bits(4)) -> unit = {
    let a = rGPR(n);
    SH4_Pref(a, Bit((a & 0xFC000000) == 0xE0000000));
    Cycles(1)
}

function execute_OCBI (n : bits(4)) -> unit = {
    SH4_Cache(0, rGPR(n));
    Cycles(1)
}

function execute_OCBP (n : bits(4)) -> unit = {
    SH4_Cache(1, rGPR(n));
    Cycles(1)
}

function execute_OCBWB (n : bits(4)) -> unit = {
    SH4_Cache(2, rGPR(n));
    Cycles(1)
}

function execute_MOVCAL (n : bits(4)) -> unit = {
    let a = rGPR(n);
    MemWrite32(a, R0());
    SH4_Cache(3, a);
    Cycles(1)
}

function execute_LDTLB () -> unit = {
    SH4_Ldtlb();
    Cycles(1)
}

function clause __DecodeSH (0x0038) = execute_LDTLB()
function clause __DecodeSH (0x0048) = execute_CLRS()
function clause __DecodeSH (0x0058) = execute_SETS()
function clause __DecodeSH (0b0000 @ n : bits(4) @ 0x32) = execute_STC_SSR(n)
function clause __DecodeSH (0b0000 @ n : bits(4) @ 0x42) = execute_STC_SPC(n)
function clause __DecodeSH (0b0000 @ n : bits(4) @ 0x3A) = execute_STC_SGR(n)
function clause __DecodeSH (0b0000 @ n : bits(4) @ 0xFA) = execute_STC_DBR(n)
function clause __DecodeSH (0b0000 @ n : bits(4) @ 0b1 @ m : bits(3) @ 0x2) = execute_STC_BANK(m, n)
function clause __DecodeSH (0b0000 @ n : bits(4) @ 0x83) = execute_PREF(n)
function clause __DecodeSH (0b0000 @ n : bits(4) @ 0x93) = execute_OCBI(n)
function clause __DecodeSH (0b0000 @ n : bits(4) @ 0xA3) = execute_OCBP(n)
function clause __DecodeSH (0b0000 @ n : bits(4) @ 0xB3) = execute_OCBWB(n)
function clause __DecodeSH (0b0000 @ n : bits(4) @ 0xC3) = execute_MOVCAL(n)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0x33) = execute_STCL_SSR(n)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0x43) = execute_STCL_SPC(n)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0x32) = execute_STCL_SGR(n)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0xF2) = execute_STCL_DBR(n)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0b1 @ m : bits(3) @ 0x3) = execute_STCL_BANK(m, n)
function clause __DecodeSH (0b0100 @ m : bits(4) @ 0x3E) = execute_LDC_SSR(m)
function clause __DecodeSH (0b0100 @ m : bits(4) @ 0x4E) = execute_LDC_SPC(m)
function clause __DecodeSH (0b0100 @ m : bits(4) @ 0xFA) = execute_LDC_DBR(m)
function clause __DecodeSH (0b0100 @ m : bits(4) @ 0b1 @ n : bits(3) @ 0xE) = execute_LDC_BANK(m, n)
function clause __DecodeSH (0b0100 @ m : bits(4) @ 0x37) = execute_LDCL_SSR(m)
function clause __DecodeSH (0b0100 @ m : bits(4) @ 0x47) = execute_LDCL_SPC(m)
function clause __DecodeSH (0b0100 @ m : bits(4) @ 0xF6) = execute_LDCL_DBR(m)
function clause __DecodeSH (0b0100 @ m : bits(4) @ 0b1 @ n : bits(3) @ 0x7) = execute_LDCL_BANK(m, n)
function clause __DecodeSH (0b0100 @ n : bits(4) @ m : bits(4) @ 0xC) = execute_SHAD(m, n)
function clause __DecodeSH (0b0100 @ n : bits(4) @ m : bits(4) @ 0xD) = execute_SHLD(m, n)
