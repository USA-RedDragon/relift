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
targets run in privileged mode).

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

The FPU. FPSCR and FPUL are registers; the floating-point banks are
physical as the general ones are: rFR and wFR are always the bank FPSCR.FR
selects (FR0 to FR15) and rXF and wXF the other (XF0 to XF15), so FRCHG and
an LDS that changes FR swap the two. DRn is FRn (high word) and FRn+1.

The mode bits SZ, PR, DN and RM change what an FPU instruction does, so
they are lift-time values (FpMode, the FPSCR the block is lifted for, which
discovery tracks as other CPUs track their mode bits), and FpuCheck, the
first step of every FPU instruction, leaves the block before any effect
when FPSCR's mode bits differ at run time (the runtime then runs the block
lifted for the mode in force) or when SR.FD is set (the FPU disabled
exception, EXPEVT 0x800, or 0x820 for an instruction in a delay slot, taken
by the runtime through the entry block). FR is not a mode: it is the bank
swap above.

Arithmetic is built on the IR's IEEE primitives, which round to nearest
even and keep denormals (F32 and F64 with 0 add, 1 sub, 2 mul, 3 div,
Fma32 and Fma64 with one rounding, Sqrt32 and Sqrt64, the conversions):
- RM = 01 (round to zero) takes the nearest result and steps it one unit
  toward zero when it is larger in magnitude than the exact result, found
  from exact error terms: the sum's error by Knuth's TwoSum, a single
  product, quotient or square root checked in double (where the products
  are exact), a double one by the fused multiply-add residual. An overflow
  to infinity of finite operands so becomes the largest finite number.
  RM = 10 and 11 are reserved; they round to nearest here.
- DN = 1 reads a denormal operand as a zero of its sign and writes a
  denormal result as a zero of its sign. DN = 0 keeps denormals as IEEE
  does (the console raises the FPU error exception on them, which is not
  modelled).
- A NaN result is the SH-4's default qNaN, 0x7FBFFFFF or 0x7FF7FFFFFFFFFFFF;
  FTRC of a NaN gives 0x80000000 and saturates out of range. No cause or
  flag bits are set and no FPU exception is raised.
- FSCA and FSRRA are approximations on the console whose exact results are
  not public: FSCA gives sine and cosine of the exact angle (FPUL's low 16
  bits times 2 pi / 65536) from a degree-18 Taylor series in double,
  rounded to single; FSRRA gives 1 / sqrt(x) in double rounded to single.
  FIPR and FTRV sum the exact double products in double, in order, and
  round once to single. These four ignore RM.
- With SZ = 1 an FMOV moves a pair: DRn, or XDn when the register field is
  odd; in memory the pair is one 64-bit access whose low word (at the
  address, little-endian) is the even register.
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

/// coverage: dreamcast/modes sh4.sr.md sh4.sr.rb sh4.sr.bl sh4.sr.fd sh4.sr.imask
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

register FPSCR : bits(32)
register FPUL : bits(32)

val rFR : bits(4) -> bits(32)

val wFR : (bits(4), bits(32)) -> unit

val rXF : bits(4) -> bits(32)

val wXF : (bits(4), bits(32)) -> unit

val MemRead64 : bits(32) -> bits(64)

val MemWrite64 : (bits(32), bits(64)) -> unit

val FpMode : unit -> bits(32)

val FpuCheck : unit -> unit

val F32 : (int, bits(32), bits(32)) -> bits(32)

val F64 : (int, bits(64), bits(64)) -> bits(64)

val Fma32 : (bits(32), bits(32), bits(32)) -> bits(32)

val Fma64 : (bits(64), bits(64), bits(64)) -> bits(64)

val Sqrt32 : bits(32) -> bits(32)

val Sqrt64 : bits(64) -> bits(64)

val F32to64 : bits(32) -> bits(64)

val F64to32 : bits(64) -> bits(32)

val I32toF32 : bits(32) -> bits(32)

val I32toF64 : bits(32) -> bits(64)

val F64toI32 : bits(64) -> bits(32)

/** The lift-time mode: SZ, PR, DN, and RM = 01. */

/// coverage: dreamcast/modes sh4.fpscr.sz0 sh4.fpscr.sz1
val ModeSZ : unit -> bool

function ModeSZ () = {
    let m = FpMode();
    m[20] == bitone
}

/// coverage: dreamcast/modes sh4.fpscr.pr0 sh4.fpscr.pr1
val ModePR : unit -> bool

function ModePR () = {
    let m = FpMode();
    m[19] == bitone
}

/// coverage: dreamcast/modes sh4.fpscr.dn
val ModeDN : unit -> bool

function ModeDN () = {
    let m = FpMode();
    m[18] == bitone
}

/// coverage: dreamcast/modes sh4.fpscr.rm0 sh4.fpscr.rm1
val ModeRZ : unit -> bool

function ModeRZ () = {
    let m = FpMode();
    m[1 .. 0] == 0b01
}

/** Classes of single and double bit patterns. */

val Mag32 : bits(32) -> bits(32)

function Mag32 (x) = x & 0x7FFFFFFF

val Mag64 : bits(64) -> bits(64)

function Mag64 (x) = x & 0x7FFFFFFFFFFFFFFF

val NaN32 : bits(32) -> bool

function NaN32 (x) = unsigned(Mag32(x)) > unsigned(0x7F800000)

val NaN64 : bits(64) -> bool

function NaN64 (x) = unsigned(Mag64(x)) > unsigned(0x7FF0000000000000)

val Inf32 : bits(32) -> bool

function Inf32 (x) = Mag32(x) == 0x7F800000

val Inf64 : bits(64) -> bool

function Inf64 (x) = Mag64(x) == 0x7FF0000000000000

val Zero32 : bits(32) -> bool

function Zero32 (x) = Mag32(x) == 0x00000000

val Zero64 : bits(64) -> bool

function Zero64 (x) = Mag64(x) == 0x0000000000000000

val Den32 : bits(32) -> bool

function Den32 (x) = x[30 .. 23] == 0x00 & not_bool(Zero32(x))

val Den64 : bits(64) -> bool

function Den64 (x) = (x & 0x7FF0000000000000) == 0x0000000000000000 & not_bool(Zero64(x))

/** With DN set a denormal is a zero of its sign. */

val Flush32 : bits(32) -> bits(32)

function Flush32 (x) = if ModeDN() then (if Den32(x) then x & 0x80000000 else x) else x

val Flush64 : bits(64) -> bits(64)

function Flush64 (x) = if ModeDN() then (if Den64(x) then x & 0x8000000000000000 else x) else x

/** Whether `e`, an exact error (the exact result minus `r`), points toward
   zero from `r`: `r` is then larger in magnitude than the exact result. */

val Toward32 : (bits(32), bits(32)) -> bool

function Toward32 (e, r) = not_bool(Zero32(e)) & e[31] != r[31]

val Toward64 : (bits(64), bits(64)) -> bool

function Toward64 (e, r) = not_bool(Zero64(e)) & e[63] != r[63]

/** A result rounded to nearest finished for the mode: the default qNaN for
   a NaN, one unit toward zero under RM = 01 when `below` (the exact result
   is smaller in magnitude), and the DN flush. */

val Fin32 : (bits(32), bool) -> bits(32)

function Fin32 (r, below) =
    if NaN32(r) then 0x7FBFFFFF
    else Flush32(if ModeRZ() then (if below then r - 0x00000001 else r) else r)

val Fin64 : (bits(64), bool) -> bits(64)

function Fin64 (r, below) =
    if NaN64(r) then 0x7FF7FFFFFFFFFFFF
    else Flush64(if ModeRZ() then (if below then r - 0x0000000000000001 else r) else r)

/** `below` of a single from the exact double `e`: a single product,
   quotient check or square root check is exact in double. */

val Above64 : (bits(64), bits(64)) -> bool

function Above64 (e, r) = unsigned(Mag64(e)) < unsigned(Mag64(r))

/** `a` op `b` for k 0 to 3 (add, sub, mul, div), single. */

val Op32 : (int, bits(32), bits(32)) -> bits(32)

function Op32 (k, a, b) = {
    let r = F32(k, a, b);
    let below : bool =
        if k <= 1 then {
            let c = if k == 1 then xor_vec(b, 0x80000000) else b;
            let bb = F32(1, r, a);
            let e = F32(0, F32(1, a, F32(1, r, bb)), F32(1, c, bb));
            if Inf32(r) then not_bool(Inf32(a) | Inf32(c)) else Toward32(e, r)
        } else if k == 2 then Above64(F64(2, F32to64(a), F32to64(b)), F32to64(r))
        else if Zero32(b) | Inf32(b) | Inf32(a) then false
        else Above64(F32to64(a), F64(2, F32to64(r), F32to64(b)));
    Fin32(r, below)
}

/** `a` op `b` for k 0 to 3, double. */

val Op64 : (int, bits(64), bits(64)) -> bits(64)

function Op64 (k, a, b) = {
    let r = F64(k, a, b);
    let below : bool =
        if Inf64(a) | Inf64(b) then false
        else if k <= 1 then {
            let c = if k == 1 then xor_vec(b, 0x8000000000000000) else b;
            let bb = F64(1, r, a);
            let e = F64(0, F64(1, a, F64(1, r, bb)), F64(1, c, bb));
            if Inf64(r) then true else Toward64(e, r)
        } else if k == 2 then {
            if Inf64(r) then true else Toward64(Fma64(a, b, xor_vec(r, 0x8000000000000000)), r)
        } else if Zero64(b) then false
        else Toward64(Fma64(xor_vec(r, 0x8000000000000000), b, a), a);
    Fin64(r, below)
}

/** The registers of an instruction. */

val rDR : bits(4) -> bits(64)

function rDR (n) = rFR(n & 0xE) @ rFR(n | 0x1)

val wDR : (bits(4), bits(64)) -> unit

function wDR (n, v) = {
    wFR(n & 0xE, v[63 .. 32]);
    wFR(n | 0x1, v[31 .. 0])
}

/** A pair of FMOV with SZ = 1, as memory holds it: the even register in
   the low word. An odd field names XD, the other bank's pair. */

val rPair : bits(4) -> bits(64)

function rPair (n) = {
    let k = n & 0xE;
    if n[0] == bitzero then rFR(k | 0x1) @ rFR(k) else rXF(k | 0x1) @ rXF(k)
}

val wPair : (bits(4), bits(64)) -> unit

function wPair (n, v) = {
    let k = n & 0xE;
    if n[0] == bitzero then {
        wFR(k, v[31 .. 0]);
        wFR(k | 0x1, v[63 .. 32])
    } else {
        wXF(k, v[31 .. 0]);
        wXF(k | 0x1, v[63 .. 32])
    }
}

val In32 : bits(4) -> bits(32)

function In32 (n) = Flush32(rFR(n))

val In64 : bits(4) -> bits(64)

function In64 (n) = Flush64(rDR(n))

/** Swaps the banks: FR0 to FR15 with XF0 to XF15. */

val SwapFP : bits(4) -> unit

function SwapFP (i) = {
    let a = rFR(i);
    wFR(i, rXF(i));
    wXF(i, a)
}

val SwapFPAll : unit -> unit

function SwapFPAll () = {
    SwapFP(0x0);
    SwapFP(0x1);
    SwapFP(0x2);
    SwapFP(0x3);
    SwapFP(0x4);
    SwapFP(0x5);
    SwapFP(0x6);
    SwapFP(0x7);
    SwapFP(0x8);
    SwapFP(0x9);
    SwapFP(0xA);
    SwapFP(0xB);
    SwapFP(0xC);
    SwapFP(0xD);
    SwapFP(0xE);
    SwapFP(0xF)
}

/** Writing FPSCR: bits 21 to 0; a change of FR swaps the banks. */

/// coverage: dreamcast/modes sh4.fpscr.fr
val SetFPSCR : bits(32) -> unit

function SetFPSCR (v) = {
    let w = v & 0x003FFFFF;
    if w[21] != FPSCR[21] then SwapFPAll();
    FPSCR = w
}

/** FMOV: SZ = 0 moves one register, SZ = 1 a pair. */

function execute_FMOV (m : bits(4), n : bits(4)) -> unit = {
    FpuCheck();
    if ModeSZ() then wPair(n, rPair(m)) else wFR(n, rFR(m));
    Cycles(1)
}

function execute_FMOV_LOAD (m : bits(4), n : bits(4)) -> unit = {
    FpuCheck();
    let a = rGPR(m);
    if ModeSZ() then wPair(n, MemRead64(a)) else wFR(n, MemRead32(a));
    Cycles(1)
}

function execute_FMOV_STORE (m : bits(4), n : bits(4)) -> unit = {
    FpuCheck();
    let a = rGPR(n);
    if ModeSZ() then MemWrite64(a, rPair(m)) else MemWrite32(a, rFR(m));
    Cycles(1)
}

function execute_FMOV_POP (m : bits(4), n : bits(4)) -> unit = {
    FpuCheck();
    let a = rGPR(m);
    if ModeSZ() then {
        wPair(n, MemRead64(a));
        wGPR(m, a + 0x00000008)
    } else {
        wFR(n, MemRead32(a));
        wGPR(m, a + 0x00000004)
    };
    Cycles(1)
}

function execute_FMOV_PUSH (m : bits(4), n : bits(4)) -> unit = {
    FpuCheck();
    if ModeSZ() then {
        let a = rGPR(n) - 0x00000008;
        wGPR(n, a);
        MemWrite64(a, rPair(m))
    } else {
        let a = rGPR(n) - 0x00000004;
        wGPR(n, a);
        MemWrite32(a, rFR(m))
    };
    Cycles(1)
}

function execute_FMOV_LOAD_R0 (m : bits(4), n : bits(4)) -> unit = {
    FpuCheck();
    let a = R0() + rGPR(m);
    if ModeSZ() then wPair(n, MemRead64(a)) else wFR(n, MemRead32(a));
    Cycles(1)
}

function execute_FMOV_STORE_R0 (m : bits(4), n : bits(4)) -> unit = {
    FpuCheck();
    let a = R0() + rGPR(n);
    if ModeSZ() then MemWrite64(a, rPair(m)) else MemWrite32(a, rFR(m));
    Cycles(1)
}

/** FADD, FSUB, FMUL, FDIV: FRn = FRn op FRm, or DRn with PR = 1. */

val Arith : (int, bits(4), bits(4)) -> unit

function Arith (k, m, n) = {
    FpuCheck();
    if ModePR() then wDR(n, Op64(k, In64(n), In64(m))) else wFR(n, Op32(k, In32(n), In32(m)));
    Cycles(1)
}

function execute_FADD (m : bits(4), n : bits(4)) -> unit = Arith(0, m, n)

function execute_FSUB (m : bits(4), n : bits(4)) -> unit = Arith(1, m, n)

function execute_FMUL (m : bits(4), n : bits(4)) -> unit = Arith(2, m, n)

function execute_FDIV (m : bits(4), n : bits(4)) -> unit = Arith(3, m, n)

/** FMAC: FRn = FR0 * FRm + FRn with one rounding (single only; PR = 1 is
   undefined and runs the single form). */

function execute_FMAC (m : bits(4), n : bits(4)) -> unit = {
    FpuCheck();
    let a = In32(0x0);
    let b = In32(m);
    let c = In32(n);
    let r = Fma32(a, b, c);
    let below : bool =
        if Inf32(a) | Inf32(b) | Inf32(c) then false
        else if Inf32(r) then true
        else {
            let p = F64(2, F32to64(a), F32to64(b));
            let c64 = F32to64(c);
            let s = F64(0, p, c64);
            let bb = F64(1, s, p);
            let e = F64(0, F64(1, p, F64(1, s, bb)), F64(1, c64, bb));
            let d = F64(0, F64(1, s, F32to64(r)), e);
            not_bool(Zero64(d)) & d[63] != r[31]
        };
    wFR(n, Fin32(r, below));
    Cycles(1)
}

/** FCMP: T from FRn against FRm (DRn, DRm with PR = 1); a NaN compares
   false, zeros of either sign are equal. */

val Key32 : bits(32) -> bits(32)

function Key32 (x) =
    if Zero32(x) then 0x80000000
    else if x[31] == bitone then not_vec(x)
    else xor_vec(x, 0x80000000)

val Key64 : bits(64) -> bits(64)

function Key64 (x) =
    if Zero64(x) then 0x8000000000000000
    else if x[63] == bitone then not_vec(x)
    else xor_vec(x, 0x8000000000000000)

function execute_FCMP_EQ (m : bits(4), n : bits(4)) -> unit = {
    FpuCheck();
    let t : bool =
        if ModePR() then {
            let a = In64(n);
            let b = In64(m);
            not_bool(NaN64(a) | NaN64(b)) & Key64(a) == Key64(b)
        } else {
            let a = In32(n);
            let b = In32(m);
            not_bool(NaN32(a) | NaN32(b)) & Key32(a) == Key32(b)
        };
    T = Bit(t);
    Cycles(1)
}

function execute_FCMP_GT (m : bits(4), n : bits(4)) -> unit = {
    FpuCheck();
    let t : bool =
        if ModePR() then {
            let a = In64(n);
            let b = In64(m);
            not_bool(NaN64(a) | NaN64(b)) & unsigned(Key64(a)) > unsigned(Key64(b))
        } else {
            let a = In32(n);
            let b = In32(m);
            not_bool(NaN32(a) | NaN32(b)) & unsigned(Key32(a)) > unsigned(Key32(b))
        };
    T = Bit(t);
    Cycles(1)
}

/** FSQRT: FRn = sqrt(FRn), or DRn. */

function execute_FSQRT (n : bits(4)) -> unit = {
    FpuCheck();
    if ModePR() then {
        let a = In64(n);
        let r = Sqrt64(a);
        let below : bool =
            if Inf64(a) | NaN64(r) then false
            else {
                let e = Fma64(xor_vec(r, 0x8000000000000000), r, a);
                not_bool(Zero64(e)) & e[63] == bitone
            };
        wDR(n, Fin64(r, below))
    } else {
        let a = In32(n);
        let r = Sqrt32(a);
        let below : bool =
            if Inf32(a) | NaN32(r) then false
            else Above64(F32to64(a), F64(2, F32to64(r), F32to64(r)));
        wFR(n, Fin32(r, below))
    };
    Cycles(1)
}

/** FABS and FNEG: the sign bit of FRn, or of DRn (its high word). */

function execute_FABS (n : bits(4)) -> unit = {
    FpuCheck();
    let k = if ModePR() then n & 0xE else n;
    wFR(k, rFR(k) & 0x7FFFFFFF);
    Cycles(1)
}

function execute_FNEG (n : bits(4)) -> unit = {
    FpuCheck();
    let k = if ModePR() then n & 0xE else n;
    wFR(k, xor_vec(rFR(k), 0x80000000));
    Cycles(1)
}

/** FLDI0, FLDI1, FLDS, FSTS: moves without arithmetic. */

function execute_FLDI0 (n : bits(4)) -> unit = {
    FpuCheck();
    wFR(n, 0x00000000);
    Cycles(1)
}

function execute_FLDI1 (n : bits(4)) -> unit = {
    FpuCheck();
    wFR(n, 0x3F800000);
    Cycles(1)
}

function execute_FLDS (m : bits(4)) -> unit = {
    FpuCheck();
    FPUL = rFR(m);
    Cycles(1)
}

function execute_FSTS (n : bits(4)) -> unit = {
    FpuCheck();
    wFR(n, FPUL);
    Cycles(1)
}

/** FLOAT: the integer FPUL to FRn (rounded for the mode), or to DRn
   (exact). */

function execute_FLOAT (n : bits(4)) -> unit = {
    FpuCheck();
    if ModePR() then wDR(n, I32toF64(FPUL))
    else {
        let r = I32toF32(FPUL);
        wFR(n, Fin32(r, Above64(I32toF64(FPUL), F32to64(r))))
    };
    Cycles(1)
}

/** FTRC: FRm (or DRm) to the integer FPUL, toward zero, saturating; a NaN
   gives 0x80000000. */

function execute_FTRC (m : bits(4)) -> unit = {
    FpuCheck();
    let x = if ModePR() then In64(m) else F32to64(In32(m));
    FPUL = if NaN64(x) then 0x80000000 else F64toI32(x);
    Cycles(1)
}

/** FCNVSD: the single FPUL to DRn, exact. FCNVDS: DRm to the single FPUL,
   rounded for the mode. Both are defined only with PR = 1; with PR = 0
   they do nothing, as SingleStepTests sh4 has it. */

function execute_FCNVSD (n : bits(4)) -> unit = {
    FpuCheck();
    if ModePR() then {
        let x = Flush32(FPUL);
        wDR(n, if NaN32(x) then 0x7FF7FFFFFFFFFFFF else F32to64(x))
    };
    Cycles(1)
}

function execute_FCNVDS (m : bits(4)) -> unit = {
    FpuCheck();
    if ModePR() then {
        let d = In64(m);
        let r = F64to32(d);
        FPUL = Fin32(r, Above64(d, F32to64(r)))
    };
    Cycles(1)
}

/** FIPR: FR(4n+3) = the inner product of FVm and FVn. */

val Prod : (bits(32), bits(32)) -> bits(64)

function Prod (a, b) = F64(2, F32to64(Flush32(a)), F32to64(Flush32(b)))

val Sum4 : (bits(64), bits(64), bits(64), bits(64)) -> bits(32)

function Sum4 (p0, p1, p2, p3) = {
    let s = F64(0, F64(0, F64(0, p0, p1), p2), p3);
    let r = F64to32(s);
    if NaN64(s) then 0x7FBFFFFF else Flush32(r)
}

/// coverage: dreamcast/modes sh4.fpu.fipr
function execute_FIPR (m : bits(2), n : bits(2)) -> unit = {
    FpuCheck();
    let a = n @ 0b00;
    let b = m @ 0b00;
    let r = Sum4(
        Prod(rFR(a), rFR(b)),
        Prod(rFR(a | 0x1), rFR(b | 0x1)),
        Prod(rFR(a | 0x2), rFR(b | 0x2)),
        Prod(rFR(a | 0x3), rFR(b | 0x3)));
    wFR(a | 0x3, r);
    Cycles(1)
}

/** FTRV: FVn = XMTRX times FVn, XMTRX column-major in XF0 to XF15. */

val Row : (bits(4), bits(32), bits(32), bits(32), bits(32)) -> bits(32)

function Row (i, v0, v1, v2, v3) =
    Sum4(Prod(rXF(i), v0), Prod(rXF(i + 0x4), v1), Prod(rXF(i + 0x8), v2), Prod(rXF(i + 0xC), v3))

/// coverage: dreamcast/modes sh4.fpu.ftrv
function execute_FTRV (n : bits(2)) -> unit = {
    FpuCheck();
    let a = n @ 0b00;
    let v0 = rFR(a);
    let v1 = rFR(a | 0x1);
    let v2 = rFR(a | 0x2);
    let v3 = rFR(a | 0x3);
    let r0 = Row(0x0, v0, v1, v2, v3);
    let r1 = Row(0x1, v0, v1, v2, v3);
    let r2 = Row(0x2, v0, v1, v2, v3);
    let r3 = Row(0x3, v0, v1, v2, v3);
    wFR(a, r0);
    wFR(a | 0x1, r1);
    wFR(a | 0x2, r2);
    wFR(a | 0x3, r3);
    Cycles(1)
}

/** FSCA: FRn = sin and FRn+1 = cos of FPUL's low 16 bits times 2 pi /
   65536. The quadrant comes from the top two bits; the angle in it,
   x = r pi / 32768 with r below 16384, goes through Taylor series to
   x^17 and x^18 (truncation below 1e-14), in double. */

val SinX : bits(64) -> bits(64)

function SinX (x) = {
    let z = F64(2, x, x);
    let p1 = F64(0, 0xBD6AE7F3E733B81F, F64(2, z, 0x3CE952C77030AD4A));
    let p2 = F64(0, 0x3DE6124613A86D09, F64(2, z, p1));
    let p3 = F64(0, 0xBE5AE64567F544E4, F64(2, z, p2));
    let p4 = F64(0, 0x3EC71DE3A556C734, F64(2, z, p3));
    let p5 = F64(0, 0xBF2A01A01A01A01A, F64(2, z, p4));
    let p6 = F64(0, 0x3F81111111111111, F64(2, z, p5));
    let p7 = F64(0, 0xBFC5555555555555, F64(2, z, p6));
    let p8 = F64(0, 0x3FF0000000000000, F64(2, z, p7));
    F64(2, x, p8)
}

val CosX : bits(64) -> bits(64)

function CosX (x) = {
    let z = F64(2, x, x);
    let p1 = F64(0, 0x3D2AE7F3E733B81F, F64(2, z, 0xBCA6827863B97D97));
    let p2 = F64(0, 0xBDA93974A8C07C9D, F64(2, z, p1));
    let p3 = F64(0, 0x3E21EED8EFF8D898, F64(2, z, p2));
    let p4 = F64(0, 0xBE927E4FB7789F5C, F64(2, z, p3));
    let p5 = F64(0, 0x3EFA01A01A01A01A, F64(2, z, p4));
    let p6 = F64(0, 0xBF56C16C16C16C17, F64(2, z, p5));
    let p7 = F64(0, 0x3FA5555555555555, F64(2, z, p6));
    let p8 = F64(0, 0xBFE0000000000000, F64(2, z, p7));
    F64(0, 0x3FF0000000000000, F64(2, z, p8))
}

/// coverage: dreamcast/modes sh4.fpu.fsca
function execute_FSCA (n : bits(4)) -> unit = {
    FpuCheck();
    let i = FPUL;
    let x = F64(2, I32toF64(i & 0x00003FFF), 0x3F1921FB54442D18);
    let s = F64to32(SinX(x));
    let c = F64to32(CosX(x));
    let q = i[15 .. 14];
    let sn = if q == 0b00 then s else if q == 0b01 then c else if q == 0b10 then xor_vec(s, 0x80000000) else xor_vec(c, 0x80000000);
    let cs = if q == 0b00 then c else if q == 0b01 then xor_vec(s, 0x80000000) else if q == 0b10 then xor_vec(c, 0x80000000) else s;
    let k = n & 0xE;
    wFR(k, sn);
    wFR(k | 0x1, cs);
    Cycles(1)
}

/** FSRRA: FRn = 1 / sqrt(FRn), in double rounded to single. */

/// coverage: dreamcast/modes sh4.fpu.fsrra
function execute_FSRRA (n : bits(4)) -> unit = {
    FpuCheck();
    let a = F32to64(In32(n));
    let r = F64to32(F64(3, 0x3FF0000000000000, Sqrt64(a)));
    wFR(n, if NaN32(r) then 0x7FBFFFFF else Flush32(r));
    Cycles(1)
}

/** FRCHG and FSCHG: FR (with the bank swap) and SZ toggle. */

function execute_FRCHG () -> unit = {
    FpuCheck();
    SwapFPAll();
    FPSCR = xor_vec(FPSCR, 0x00200000);
    Cycles(1)
}

function execute_FSCHG () -> unit = {
    FpuCheck();
    FPSCR = xor_vec(FPSCR, 0x00100000);
    Cycles(1)
}

/** LDS, LDS.L, STS and STS.L of FPSCR and FPUL. */

function execute_LDS_FPSCR (m : bits(4)) -> unit = {
    FpuCheck();
    SetFPSCR(rGPR(m));
    Cycles(1)
}

function execute_LDS_FPUL (m : bits(4)) -> unit = {
    FpuCheck();
    FPUL = rGPR(m);
    Cycles(1)
}

function execute_LDSL_FPSCR (m : bits(4)) -> unit = {
    FpuCheck();
    SetFPSCR(PopL(m));
    Cycles(1)
}

function execute_LDSL_FPUL (m : bits(4)) -> unit = {
    FpuCheck();
    FPUL = PopL(m);
    Cycles(1)
}

function execute_STS_FPSCR (n : bits(4)) -> unit = {
    FpuCheck();
    wGPR(n, FPSCR);
    Cycles(1)
}

function execute_STS_FPUL (n : bits(4)) -> unit = {
    FpuCheck();
    wGPR(n, FPUL);
    Cycles(1)
}

function execute_STSL_FPSCR (n : bits(4)) -> unit = {
    FpuCheck();
    PushL(n, FPSCR);
    Cycles(1)
}

function execute_STSL_FPUL (n : bits(4)) -> unit = {
    FpuCheck();
    PushL(n, FPUL);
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
function clause __DecodeSH (0b0000 @ n : bits(4) @ 0x5A) = execute_STS_FPUL(n)
function clause __DecodeSH (0b0000 @ n : bits(4) @ 0x6A) = execute_STS_FPSCR(n)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0x52) = execute_STSL_FPUL(n)
function clause __DecodeSH (0b0100 @ n : bits(4) @ 0x62) = execute_STSL_FPSCR(n)
function clause __DecodeSH (0b0100 @ m : bits(4) @ 0x5A) = execute_LDS_FPUL(m)
function clause __DecodeSH (0b0100 @ m : bits(4) @ 0x6A) = execute_LDS_FPSCR(m)
function clause __DecodeSH (0b0100 @ m : bits(4) @ 0x56) = execute_LDSL_FPUL(m)
function clause __DecodeSH (0b0100 @ m : bits(4) @ 0x66) = execute_LDSL_FPSCR(m)
function clause __DecodeSH (0xFBFD) = execute_FRCHG()
function clause __DecodeSH (0xF3FD) = execute_FSCHG()
function clause __DecodeSH (0xF @ n : bits(2) @ 0b01 @ 0xFD) = execute_FTRV(n)
function clause __DecodeSH (0xF @ n : bits(3) @ 0b0 @ 0xFD) = execute_FSCA(n @ 0b0)
function clause __DecodeSH (0xF @ n : bits(2) @ m : bits(2) @ 0xED) = execute_FIPR(m, n)
function clause __DecodeSH (0xF @ n : bits(3) @ 0b0 @ 0xAD) = execute_FCNVSD(n @ 0b0)
function clause __DecodeSH (0xF @ m : bits(3) @ 0b0 @ 0xBD) = execute_FCNVDS(m @ 0b0)
function clause __DecodeSH (0xF @ n : bits(4) @ 0x0D) = execute_FSTS(n)
function clause __DecodeSH (0xF @ m : bits(4) @ 0x1D) = execute_FLDS(m)
function clause __DecodeSH (0xF @ n : bits(4) @ 0x2D) = execute_FLOAT(n)
function clause __DecodeSH (0xF @ m : bits(4) @ 0x3D) = execute_FTRC(m)
function clause __DecodeSH (0xF @ n : bits(4) @ 0x4D) = execute_FNEG(n)
function clause __DecodeSH (0xF @ n : bits(4) @ 0x5D) = execute_FABS(n)
function clause __DecodeSH (0xF @ n : bits(4) @ 0x6D) = execute_FSQRT(n)
function clause __DecodeSH (0xF @ n : bits(4) @ 0x7D) = execute_FSRRA(n)
function clause __DecodeSH (0xF @ n : bits(4) @ 0x8D) = execute_FLDI0(n)
function clause __DecodeSH (0xF @ n : bits(4) @ 0x9D) = execute_FLDI1(n)
function clause __DecodeSH (0xF @ n : bits(4) @ m : bits(4) @ 0x0) = execute_FADD(m, n)
function clause __DecodeSH (0xF @ n : bits(4) @ m : bits(4) @ 0x1) = execute_FSUB(m, n)
function clause __DecodeSH (0xF @ n : bits(4) @ m : bits(4) @ 0x2) = execute_FMUL(m, n)
function clause __DecodeSH (0xF @ n : bits(4) @ m : bits(4) @ 0x3) = execute_FDIV(m, n)
function clause __DecodeSH (0xF @ n : bits(4) @ m : bits(4) @ 0x4) = execute_FCMP_EQ(m, n)
function clause __DecodeSH (0xF @ n : bits(4) @ m : bits(4) @ 0x5) = execute_FCMP_GT(m, n)
function clause __DecodeSH (0xF @ n : bits(4) @ m : bits(4) @ 0x6) = execute_FMOV_LOAD_R0(m, n)
function clause __DecodeSH (0xF @ n : bits(4) @ m : bits(4) @ 0x7) = execute_FMOV_STORE_R0(m, n)
function clause __DecodeSH (0xF @ n : bits(4) @ m : bits(4) @ 0x8) = execute_FMOV_LOAD(m, n)
function clause __DecodeSH (0xF @ n : bits(4) @ m : bits(4) @ 0x9) = execute_FMOV_POP(m, n)
function clause __DecodeSH (0xF @ n : bits(4) @ m : bits(4) @ 0xA) = execute_FMOV_STORE(m, n)
function clause __DecodeSH (0xF @ n : bits(4) @ m : bits(4) @ 0xB) = execute_FMOV_PUSH(m, n)
function clause __DecodeSH (0xF @ n : bits(4) @ m : bits(4) @ 0xC) = execute_FMOV(m, n)
function clause __DecodeSH (0xF @ n : bits(4) @ m : bits(4) @ 0xE) = execute_FMAC(m, n)