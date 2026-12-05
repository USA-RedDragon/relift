/*!
The floating-point facility (Power ISA 2.02 Book I, chapter 4), which the
Sail POWER model does not have, written by relift in the model's style.
Part of relift, MIT licensed.

The model says everything the ISA says above IEEE arithmetic: operand
classes, NaN propagation (the first NaN of FRA, FRB, FRC, quieted; the
default QNaN 0x7FF8000000000000), the invalid-operation cases and their
VX bits, zero divide, FPSCR (FX, FEX, VX, the sticky exception bits, FR,
FI, FPRF), CR1, single-precision rounding of results and NaNs, the
conversions and moves, and what an enabled invalid or zero-divide
exception leaves unwritten. The IEEE arithmetic of finite operands, rounded
once in FPSCR's rounding mode, is the cut `FpCore` (`cpus/ppc/src/fpcore.rs`).

Enabled overflow and underflow (OE, UE) give the ISA's exponent-adjusted
results and non-IEEE mode (NI) flushes tiny results to zero, in the core
(`FpCtl` passes the bits; `cpus/ppc/src/fpcore.rs` says what each does).
NI is the 750's (Dolphin's hardware test `cputest/ni.cpp`); on Xenon an
arithmetic instruction under NI leaves through `FpUnknown` (`FpXenonNi`). The program interrupt of an
enabled exception is not modeled (MSR FE0 and FE1 are 0 in user code).
`fres` and `frsqrte` take their estimates from each CPU's tables in the
core; where no source gives a CPU's value (`FpCore` bit 68) the
instruction leaves through `FpUnknown`. Results the ISA leaves undefined
come from the profile through `Impl64` (the high word of `fctiw` and
`mffs`).

On the 750 every FPR is a pair (ps0, ps1, `paired.sail`): a
single-precision result and `lfs` write both halves, everything else ps0
only (Dolphin's interpreter), and a single-precision multiply rounds its C
operand first (`FpRoundC`).

Bit 11 of FPSCR is reserved and reads 0: the FPSCR moves never set it
(Dolphin's FPSCR mask, from its hardware tests; QEMU does the same).

FPSCR bits in `dec` order: FX 31, FEX 30, VX 29, OX 28, UX 27, ZX 26, XX
25, VXSNAN 24, VXISI 23, VXIDI 22, VXZDZ 21, VXIMZ 20, VXVC 19, FR 18, FI
17, FPRF 16 to 12 (C, FL, FG, FE, FU), VXSOFT 10, VXSQRT 9, VXCVI 8, VE 7,
OE 6, UE 5, ZE 4, XE 3, NI 2, RN 1 to 0.
*/

let FPSCR_OX     : bits(32) = 0x10000000
let FPSCR_UX     : bits(32) = 0x08000000
let FPSCR_ZX     : bits(32) = 0x04000000
let FPSCR_XX     : bits(32) = 0x02000000
let FPSCR_VXSNAN : bits(32) = 0x01000000
let FPSCR_VXISI  : bits(32) = 0x00800000
let FPSCR_VXIDI  : bits(32) = 0x00400000
let FPSCR_VXZDZ  : bits(32) = 0x00200000
let FPSCR_VXIMZ  : bits(32) = 0x00100000
let FPSCR_VXVC   : bits(32) = 0x00080000
let FPSCR_VXSQRT : bits(32) = 0x00000200
let FPSCR_VXCVI  : bits(32) = 0x00000100

/* The sticky exception bits, and the invalid-operation ones among them. */
let FPSCR_EXC : bits(32) = 0x1FF80700
let FPSCR_VXALL : bits(32) = 0x01F80700

let FP_QNAN : bits(64) = 0x7FF8000000000000

val FpIsNaN : bits(64) -> bool
function FpIsNaN(x) = x[62 .. 52] == 0b11111111111 & x[51 .. 0] != zeros(52)

val FpIsSNaN : bits(64) -> bool
function FpIsSNaN(x) = FpIsNaN(x) & x[51] == bitzero

val FpIsInf : bits(64) -> bool
function FpIsInf(x) = x[62 .. 0] == 0x7FF0000000000000[62 .. 0]

val FpIsZero : bits(64) -> bool
function FpIsZero(x) = x[62 .. 0] == zeros(63)

val FpQuiet : bits(64) -> bits(64)
function FpQuiet(x) = or_vec(x, 0x0008000000000000)

val FpNeg : bits(64) -> bits(64)
function FpNeg(x) = xor_vec(x, 0x8000000000000000)

/* The result of an operation with a NaN operand: the first NaN of a, b
   and c, quieted. */
val FpNaN3 : (bits(64), bits(64), bits(64)) -> bits(64)
function FpNaN3(a, b, c) =
  if FpIsNaN(a) then FpQuiet(a) else if FpIsNaN(b) then FpQuiet(b) else FpQuiet(c)

/* A double result as the single-precision format holds it: a NaN keeps the
   top 23 fraction bits. */
val FpSingleNaN : bits(64) -> bits(64)
function FpSingleNaN(x) = if FpIsNaN(x) then and_vec(x, 0xFFFFFFFFE0000000) else x

/* The FPRF class of a result (C FL FG FE FU), in the single format when
   the instruction is single precision. */
val FpClass : (bits(64), bool) -> bits(5)
function FpClass(x, single) = {
  let neg : bool = x[63] == bitone;
  let e : bits(11) = x[62 .. 52];
  let denorm : bool = if single then e != zeros(11) & e <_u 0b01110000001 else e == zeros(11);
  if FpIsNaN(x) then 0b10001
  else if FpIsInf(x) then (if neg then 0b01001 else 0b00101)
  else if FpIsZero(x) then (if neg then 0b10010 else 0b00010)
  else if denorm | (single & e == zeros(11)) then (if neg then 0b11000 else 0b10100)
  else (if neg then 0b01000 else 0b00100)
}

/* FPSCR with FEX and VX computed from the other bits. */
val FpscrSummary : bits(32) -> bits(32)
function FpscrSummary(f) = {
  let vx : bits(1) = Bit(and_vec(f, FPSCR_VXALL) != zeros(32));
  let en : bool =
    (vx == 0b1 & f[7] == bitone) | (f[28] == bitone & f[6] == bitone) |
    (f[27] == bitone & f[5] == bitone) | (f[26] == bitone & f[4] == bitone) |
    (f[25] == bitone & f[3] == bitone);
  f[31 .. 31] @ Bit(en) @ vx @ f[28 .. 0]
}

/* Raises the exception bits `exc`: each sets FX when it was clear. */
val FpscrRaise : (bits(32), bits(32)) -> bits(32)
function FpscrRaise(f, exc) = {
  let fresh : bool = and_vec(and_vec(exc, not_vec(f)), FPSCR_EXC) != zeros(32);
  let g : bits(32) = or_vec(f, exc);
  FpscrSummary((if fresh then 0b1 else g[31 .. 31]) @ g[30 .. 0])
}

/* CR1 := FX FEX VX OX, for a floating-point instruction with Rc = 1. */
val FpCR1 : unit -> unit
function FpCR1() = {
  let f : bits(32) = FPSCR;
  wCRField(0b001, f[31 .. 28])
}

/* Ends an arithmetic instruction: `exc` are the exceptions it raises,
   `fr` and `fi` the rounding outcome. An invalid operation with VE = 1 or
   a zero divide with ZE = 1 leaves FRT and FPRF unchanged and clears FR
   and FI. */
val FpCommit : (bits(5), bits(64), bits(32), bits(1), bits(1), bool, bits(1)) -> unit
function FpCommit(FRT, res, exc, fr, fi, single, Rc) = {
  let f : bits(32) = FPSCR;
  let vx : bool = and_vec(exc, FPSCR_VXALL) != zeros(32);
  let zx : bool = and_vec(exc, FPSCR_ZX) != zeros(32);
  let keep : bool = (vx & f[7] == bitone) | (zx & f[4] == bitone);
  let r : bits(64) = if single then FpSingleNaN(res) else res;
  let exc2 : bits(32) = if fi == 0b1 & not_bool(keep) then or_vec(exc, FPSCR_XX) else exc;
  let g : bits(32) = FpscrRaise(f, exc2);
  let fprf : bits(5) = if keep then g[16 .. 12] else FpClass(r, single);
  let frfi : bits(2) = if keep then 0b00 else fr @ fi;
  FPSCR = g[31 .. 19] @ frfi @ fprf @ g[11 .. 0];
  if not_bool(keep) then wFPR(FRT, r);
  if not_bool(keep) & single & Impl64 == 0b0 then wPS1(FRT, r);
  if Rc == 0b1 then FpCR1()
}

/* The control of the core: RN, single precision, OE, UE, NI and the CPU's
   estimate tables (Xenon's or the 750's). */
val FpCtl : bool -> bits(7)
function FpCtl(single) = {
  let f : bits(32) = FPSCR;
  Impl64 @ f[2 .. 2] @ f[5 .. 5] @ f[6 .. 6] @ Bit(single) @ f[1 .. 0]
}

/* The overflow and underflow bits of a core result. */
val FpCoreExc : bits(69) -> bits(32)
function FpCoreExc(core) =
  or_vec(if core[66] == bitone then FPSCR_OX else zeros(32), if core[67] == bitone then FPSCR_UX else zeros(32))

val FpNegIf : (bits(64), bool) -> bits(64)
function FpNegIf(x, n) = if n then FpNeg(x) else x

/* Add or subtract: a + b, or a - b when `sub`. */
/* Xenon in non-IEEE mode: the Cell PPE, Xenon's core design, gives
   divide and square root results there only to within 1 or 2 ULP of the
   IEEE result (IBM's Cell Broadband Engine Programming Handbook 1.1, table
   A-1), and no source gives the values or what NI does to the other
   arithmetic, so the instruction leaves through `FpUnknown`. */
val FpXenonNi : unit -> unit
function FpXenonNi() = {
  let f : bits(32) = FPSCR;
  if Impl64 == 0b1 & f[2] == bitone then FpUnknown()
}

val FpAddSubV : (bits(64), bits(64), bool, bool) -> (bits(64), bits(32), bits(1), bits(1))
function FpAddSubV(a, b, sub, single) = {
  FpXenonNi();
  let bs : bits(64) = if sub then FpNeg(b) else b;
  let core : bits(69) = FpCore(if sub then 0x1 else 0x0, a, b, zeros(64), FpCtl(single));
  let snan : bool = FpIsSNaN(a) | FpIsSNaN(b);
  let isi : bool = FpIsInf(a) & FpIsInf(b) & a[63] != bs[63];
  let exc : bits(32) =
    or_vec(if snan then FPSCR_VXSNAN else zeros(32), if isi then FPSCR_VXISI else zeros(32));
  if FpIsNaN(a) | FpIsNaN(b) then (FpNaN3(a, b, zeros(64)), exc, 0b0, 0b0)
  else if isi then (FP_QNAN, exc, 0b0, 0b0)
  else if FpIsInf(a) then (a, exc, 0b0, 0b0)
  else if FpIsInf(b) then (bs, exc, 0b0, 0b0)
  else (core[63 .. 0], or_vec(exc, FpCoreExc(core)), core[65 .. 65], core[64 .. 64])
}

val FpAddSub : (bits(5), bits(5), bits(5), bool, bool, bits(1)) -> unit
function FpAddSub(FRT, FRA, FRB, sub, single, Rc) = {
  let (r, exc, fr, fi) = FpAddSubV(rFPR(FRA), rFPR(FRB), sub, single);
  FpCommit(FRT, r, exc, fr, fi, single, Rc)
}

val FpMulV : (bits(64), bits(64), bool) -> (bits(64), bits(32), bits(1), bits(1))
function FpMulV(a, c, single) = {
  FpXenonNi();
  let core : bits(69) = FpCore(0x2, a, zeros(64), c, FpCtl(single));
  let snan : bool = FpIsSNaN(a) | FpIsSNaN(c);
  let imz : bool = (FpIsInf(a) & FpIsZero(c)) | (FpIsZero(a) & FpIsInf(c));
  let exc : bits(32) =
    or_vec(if snan then FPSCR_VXSNAN else zeros(32), if imz then FPSCR_VXIMZ else zeros(32));
  let sign : bits(1) = xor_vec(a[63 .. 63], c[63 .. 63]);
  if FpIsNaN(a) | FpIsNaN(c) then (FpNaN3(a, zeros(64), c), exc, 0b0, 0b0)
  else if imz then (FP_QNAN, exc, 0b0, 0b0)
  else if FpIsInf(a) | FpIsInf(c) then (sign @ 0x7FF0000000000000[62 .. 0], exc, 0b0, 0b0)
  else (core[63 .. 0], or_vec(exc, FpCoreExc(core)), core[65 .. 65], core[64 .. 64])
}

/* The C operand of a single-precision multiply on the 750: its fraction is
   rounded to 24 bits, half away from zero in magnitude, whatever the
   rounding mode, keeping the double exponent; a subnormal is normalized
   first (Dolphin's interpreter, whose comment says the hardware does this;
   no Dolphin hardware test checks it). Xenon multiplies the operand as is. */
val FpRoundC : bits(64) -> bits(64)
function FpRoundC(x) = {
  if Impl64 == 0b1 then x
  else if x[62 .. 52] == zeros(11) & x[51 .. 0] != zeros(52) then {
    let sh : bits(64) = get_slice_int(64, count_leading_zeros(x[51 .. 0]), 0);
    let keep : bits(64) = shift_bits_right_arith(0xFFFFFFFFF8000000, sh);
    let half : bits(64) = shift_bits_right(0x0000000008000000, sh);
    add_bits(and_vec(x, keep), and_vec(x, half))
  } else
    add_bits(and_vec(x, 0xFFFFFFFFF8000000), and_vec(x, 0x0000000008000000))
}

val FpMul : (bits(5), bits(5), bits(5), bool, bits(1)) -> unit
function FpMul(FRT, FRA, FRC, single, Rc) = {
  let c : bits(64) = if single then FpRoundC(rFPR(FRC)) else rFPR(FRC);
  let (r, exc, fr, fi) = FpMulV(rFPR(FRA), c, single);
  FpCommit(FRT, r, exc, fr, fi, single, Rc)
}

val FpDivV : (bits(64), bits(64), bool) -> (bits(64), bits(32), bits(1), bits(1))
function FpDivV(a, b, single) = {
  FpXenonNi();
  let core : bits(69) = FpCore(0x3, a, b, zeros(64), FpCtl(single));
  let snan : bool = FpIsSNaN(a) | FpIsSNaN(b);
  let idi : bool = FpIsInf(a) & FpIsInf(b);
  let zdz : bool = FpIsZero(a) & FpIsZero(b);
  let zx : bool = FpIsZero(b) & not_bool(FpIsZero(a)) & not_bool(FpIsNaN(a)) & not_bool(FpIsInf(a));
  let exc : bits(32) =
    or_vec(or_vec(if snan then FPSCR_VXSNAN else zeros(32), if idi then FPSCR_VXIDI else zeros(32)),
           or_vec(if zdz then FPSCR_VXZDZ else zeros(32), if zx then FPSCR_ZX else zeros(32)));
  let sign : bits(1) = xor_vec(a[63 .. 63], b[63 .. 63]);
  if FpIsNaN(a) | FpIsNaN(b) then (FpNaN3(a, b, zeros(64)), exc, 0b0, 0b0)
  else if idi | zdz then (FP_QNAN, exc, 0b0, 0b0)
  else if FpIsInf(a) | zx then (sign @ 0x7FF0000000000000[62 .. 0], exc, 0b0, 0b0)
  else if FpIsInf(b) then (sign @ zeros(63), exc, 0b0, 0b0)
  else (core[63 .. 0], or_vec(exc, FpCoreExc(core)), core[65 .. 65], core[64 .. 64])
}

val FpDiv : (bits(5), bits(5), bits(5), bool, bits(1)) -> unit
function FpDiv(FRT, FRA, FRB, single, Rc) = {
  let (r, exc, fr, fi) = FpDivV(rFPR(FRA), rFPR(FRB), single);
  FpCommit(FRT, r, exc, fr, fi, single, Rc)
}

val FpSqrt : (bits(5), bits(5), bool, bits(1)) -> unit
function FpSqrt(FRT, FRB, single, Rc) = {
  FpXenonNi();
  let b : bits(64) = rFPR(FRB);
  let core : bits(69) = FpCore(0x4, zeros(64), b, zeros(64), FpCtl(single));
  let snan : bool = FpIsSNaN(b);
  let neg : bool = b[63] == bitone & not_bool(FpIsZero(b)) & not_bool(FpIsNaN(b));
  let exc : bits(32) =
    or_vec(if snan then FPSCR_VXSNAN else zeros(32), if neg then FPSCR_VXSQRT else zeros(32));
  if FpIsNaN(b) then FpCommit(FRT, FpQuiet(b), exc, 0b0, 0b0, single, Rc)
  else if neg then FpCommit(FRT, FP_QNAN, exc, 0b0, 0b0, single, Rc)
  else if FpIsInf(b) then FpCommit(FRT, b, exc, 0b0, 0b0, single, Rc)
  else FpCommit(FRT, core[63 .. 0], or_vec(exc, FpCoreExc(core)), core[65 .. 65], core[64 .. 64], single, Rc)
}

val FpMulAddV : (bits(64), bits(64), bits(64), bool, bool, bool) -> (bits(64), bits(32), bits(1), bits(1))
function FpMulAddV(a, b, c, sub, n, single) = {
  FpXenonNi();
  let core : bits(69) = FpCore(if sub then 0x6 else 0x5, a, b, c, FpCtl(single));
  let bs : bits(64) = if sub then FpNeg(b) else b;
  let snan : bool = FpIsSNaN(a) | FpIsSNaN(b) | FpIsSNaN(c);
  let imz : bool = (FpIsInf(a) & FpIsZero(c)) | (FpIsZero(a) & FpIsInf(c));
  let psign : bits(1) = xor_vec(a[63 .. 63], c[63 .. 63]);
  let pinf : bool = (FpIsInf(a) | FpIsInf(c)) & not_bool(imz);
  let isi : bool = pinf & FpIsInf(b) & psign != bs[63 .. 63] & not_bool(FpIsNaN(a) | FpIsNaN(c));
  let exc : bits(32) =
    or_vec(or_vec(if snan then FPSCR_VXSNAN else zeros(32), if imz then FPSCR_VXIMZ else zeros(32)),
           if isi then FPSCR_VXISI else zeros(32));
  if FpIsNaN(a) | FpIsNaN(b) | FpIsNaN(c) then (FpNaN3(a, b, c), exc, 0b0, 0b0)
  else if imz | isi then (FP_QNAN, exc, 0b0, 0b0)
  else if pinf then (FpNegIf(psign @ 0x7FF0000000000000[62 .. 0], n), exc, 0b0, 0b0)
  else if FpIsInf(b) then (FpNegIf(bs, n), exc, 0b0, 0b0)
  else (FpNegIf(core[63 .. 0], n), or_vec(exc, FpCoreExc(core)), core[65 .. 65], core[64 .. 64])
}

/* a × c ± b, rounded once, negated after rounding when `neg` (a NaN keeps
   its sign). */
val FpMulAdd : (bits(5), bits(5), bits(5), bits(5), bool, bool, bool, bits(1)) -> unit
function FpMulAdd(FRT, FRA, FRB, FRC, sub, neg, single, Rc) = {
  let c : bits(64) = if single then FpRoundC(rFPR(FRC)) else rFPR(FRC);
  let (r, exc, fr, fi) = FpMulAddV(rFPR(FRA), rFPR(FRB), c, sub, neg, single);
  FpCommit(FRT, r, exc, fr, fi, single, Rc)
}

/* frsp: FRB rounded to single precision. */
val FpRoundSingle : (bits(5), bits(5), bits(1)) -> unit
function FpRoundSingle(FRT, FRB, Rc) = {
  FpXenonNi();
  let b : bits(64) = rFPR(FRB);
  let core : bits(69) = FpCore(0x7, zeros(64), b, zeros(64), FpCtl(true));
  let exc : bits(32) = if FpIsSNaN(b) then FPSCR_VXSNAN else zeros(32);
  if FpIsNaN(b) then FpCommit(FRT, FpQuiet(b), exc, 0b0, 0b0, true, Rc)
  else if FpIsInf(b) | FpIsZero(b) then FpCommit(FRT, b, exc, 0b0, 0b0, true, Rc)
  else FpCommit(FRT, core[63 .. 0], or_vec(exc, FpCoreExc(core)), core[65 .. 65], core[64 .. 64], true, Rc)
}

/* fctiw, fctiwz, fctid, fctidz: FRB to a signed integer, in FPSCR's
   rounding mode or toward zero. FPRF is not changed (undefined in the ISA;
   unchanged on the 750 by Dolphin's hardware tests). A 32-bit result's high
   word is the profile's: the sign extension on Xenon (Xenia), 0xFFF80000,
   plus 1 for a negative operand that converts to 0, on the 750 (Dolphin's
   hardware tests). */
val FpToInt : (bits(5), bits(5), bool, bool, bits(1)) -> unit
function FpToInt(FRT, FRB, wide, zero, Rc) = {
  let b : bits(64) = rFPR(FRB);
  let f : bits(32) = FPSCR;
  let rn : bits(2) = if zero then 0b01 else f[1 .. 0];
  let core : bits(69) = FpCore(if wide then 0x9 else 0x8, zeros(64), b, zeros(64), 0b00000 @ rn);
  let nan : bool = FpIsNaN(b);
  let cvi : bool = nan | core[68] == bitone;
  let exc : bits(32) =
    or_vec(if FpIsSNaN(b) then FPSCR_VXSNAN else zeros(32), if cvi then FPSCR_VXCVI else zeros(32));
  let v : bits(64) =
    if nan then (if wide then 0x8000000000000000 else 0xFFFFFFFF80000000) else core[63 .. 0];
  let lo : bits(32) = v[31 .. 0];
  let hi : bits(32) =
    if Impl64 == 0b1 then v[63 .. 32]
    else if lo == zeros(32) & b[63] == bitone then 0xFFF80001 else 0xFFF80000;
  let r : bits(64) = if wide then v else hi @ lo;
  let keep : bool = cvi & f[7] == bitone;
  let fi : bits(1) = if cvi then 0b0 else core[64 .. 64];
  let fr : bits(1) = if cvi then 0b0 else core[65 .. 65];
  let exc2 : bits(32) = if fi == 0b1 then or_vec(exc, FPSCR_XX) else exc;
  let g : bits(32) = FpscrRaise(f, exc2);
  FPSCR = g[31 .. 19] @ fr @ fi @ g[16 .. 0];
  if not_bool(keep) then wFPR(FRT, r);
  if Rc == 0b1 then FpCR1()
}

/* fcfid: the 64-bit integer FRB to double. */
val FpFromInt : (bits(5), bits(5), bits(1)) -> unit
function FpFromInt(FRT, FRB, Rc) = {
  FpXenonNi();
  let core : bits(69) = FpCore(0xA, zeros(64), rFPR(FRB), zeros(64), FpCtl(false));
  FpCommit(FRT, core[63 .. 0], zeros(32), core[65 .. 65], core[64 .. 64], false, Rc)
}

/* The IEEE order of a and b: 0b1000 less, 0b0100 greater, 0b0010 equal,
   0b0001 unordered. */
val FpCmp : (bits(64), bits(64)) -> bits(4)
function FpCmp(a, b) = {
  let ka : bits(64) = if a[63] == bitone then not_vec(a) else or_vec(a, 0x8000000000000000);
  let kb : bits(64) = if b[63] == bitone then not_vec(b) else or_vec(b, 0x8000000000000000);
  if FpIsNaN(a) | FpIsNaN(b) then 0b0001
  else if (FpIsZero(a) & FpIsZero(b)) | a == b then 0b0010
  else if ka <_u kb then 0b1000
  else 0b0100
}

val FpCompare : (bits(3), bits(64), bits(64), bool) -> unit
function FpCompare(BF, a, b, ordered) = {
  let f : bits(32) = FPSCR;
  let c : bits(4) = FpCmp(a, b);
  let snan : bool = FpIsSNaN(a) | FpIsSNaN(b);
  let qnan : bool = (FpIsNaN(a) | FpIsNaN(b)) & not_bool(snan);
  let vc : bool = ordered & (qnan | (snan & f[7] == bitzero));
  let exc : bits(32) =
    or_vec(if snan then FPSCR_VXSNAN else zeros(32), if vc then FPSCR_VXVC else zeros(32));
  let g : bits(32) = FpscrRaise(f, exc);
  FPSCR = g[31 .. 16] @ c @ g[11 .. 0];
  wCRField(BF, c)
}

/* A move that copies FRB with a new sign; FPSCR is not changed. */
val FpMove : (bits(5), bits(5), bits(2), bits(1)) -> unit
function FpMove(FRT, FRB, how, Rc) = {
  let b : bits(64) = rFPR(FRB);
  let s : bits(1) =
    if how == 0b00 then b[63 .. 63] else if how == 0b01 then not_vec(b[63 .. 63])
    else if how == 0b10 then 0b0 else 0b1;
  wFPR(FRT, s @ b[62 .. 0]);
  if Rc == 0b1 then FpCR1()
}

/* lfs: the single in memory as a double (the ISA's DOUBLE). */
val FpDouble : bits(32) -> bits(64)
function FpDouble(w) = {
  let e : bits(8) = w[30 .. 23];
  if e != 0x00 & e != 0xFF then
    w[31 .. 30] @ replicate_bits(not_vec(w[30 .. 30]), 3) @ w[29 .. 0] @ zeros(29)
  else if e == 0x00 & w[22 .. 0] != zeros(23) then {
    let n : int = count_leading_zeros(w[22 .. 0]);
    let frac : bits(52) = sail_shiftleft(w[22 .. 0] @ zeros(29), n + 1);
    w[31 .. 31] @ get_slice_int(11, 896 - n, 0) @ frac
  } else
    w[31 .. 30] @ replicate_bits(w[30 .. 30], 3) @ w[29 .. 0] @ zeros(29)
}

/* stfs: a double as the single the ISA's SINGLE stores, without rounding:
   values below the single range are denormalized by truncation. */
val FpSingle : bits(64) -> bits(32)
function FpSingle(x) = {
  let e : bits(11) = x[62 .. 52];
  if e >_u 0b01110000000 | x[62 .. 0] == zeros(63) | e == 0b11111111111 then
    x[63 .. 62] @ x[58 .. 29]
  else {
    let sig : bits(53) = 0b1 @ x[51 .. 0];
    let n : bits(64) = sub_bits(0x0000000000000380, zero_extend(e, 64));
    let m : bits(53) = shift_bits_right(sig, n);
    x[63 .. 63] @ 0x00 @ m[52 .. 30]
  }
}


/* fres and frsqrte: special operands by the ISA and the 750 (Dolphin's
   interpreter and hardware tests; a NaN keeps its double payload, quieted);
   a finite operand's
   estimate from the core. FR and FI are cleared for special operands and
   left unchanged otherwise, as the 750 does. */
val FpEstCommit : (bits(5), bits(64), bits(32), bool, bool, bits(1)) -> unit
function FpEstCommit(FRT, res, exc, clear, single, Rc) = {
  let f : bits(32) = FPSCR;
  let vx : bool = and_vec(exc, FPSCR_VXALL) != zeros(32);
  let zx : bool = and_vec(exc, FPSCR_ZX) != zeros(32);
  let keep : bool = (vx & f[7] == bitone) | (zx & f[4] == bitone);
  let g : bits(32) = FpscrRaise(f, exc);
  let frfi : bits(2) = if clear then 0b00 else g[18 .. 17];
  let fprf : bits(5) = if keep then g[16 .. 12] else FpClass(res, single);
  FPSCR = g[31 .. 19] @ frfi @ fprf @ g[11 .. 0];
  if not_bool(keep) then wFPR(FRT, res);
  if not_bool(keep) & single & Impl64 == 0b0 then wPS1(FRT, res);
  if Rc == 0b1 then FpCR1()
}

val FpRecipEst : (bits(5), bits(5), bits(1)) -> unit
function FpRecipEst(FRT, FRB, Rc) = {
  let b : bits(64) = rFPR(FRB);
  let core : bits(69) = FpCore(0xB, zeros(64), b, zeros(64), FpCtl(true));
  let special : bool = FpIsZero(b) | FpIsNaN(b) | FpIsInf(b);
  if not_bool(special) & core[68] == bitone then FpUnknown();
  if FpIsZero(b) then FpEstCommit(FRT, b[63 .. 63] @ 0x7FF0000000000000[62 .. 0], FPSCR_ZX, true, true, Rc)
  else if FpIsSNaN(b) then FpEstCommit(FRT, FpQuiet(b), FPSCR_VXSNAN, true, true, Rc)
  else if FpIsNaN(b) then FpEstCommit(FRT, b, zeros(32), true, true, Rc)
  else if FpIsInf(b) then FpEstCommit(FRT, b[63 .. 63] @ zeros(63), zeros(32), true, true, Rc)
  else FpEstCommit(FRT, core[63 .. 0], zeros(32), false, true, Rc)
}

val FpRsqrtEst : (bits(5), bits(5), bits(1)) -> unit
function FpRsqrtEst(FRT, FRB, Rc) = {
  let b : bits(64) = rFPR(FRB);
  let core : bits(69) = FpCore(0xC, zeros(64), b, zeros(64), FpCtl(false));
  let neg : bool = b[63] == bitone & not_bool(FpIsZero(b)) & not_bool(FpIsNaN(b));
  let special : bool = neg | FpIsZero(b) | FpIsNaN(b) | FpIsInf(b);
  if not_bool(special) & core[68] == bitone then FpUnknown();
  if neg then FpEstCommit(FRT, FP_QNAN, FPSCR_VXSQRT, true, false, Rc)
  else if FpIsZero(b) then FpEstCommit(FRT, b[63 .. 63] @ 0x7FF0000000000000[62 .. 0], FPSCR_ZX, true, false, Rc)
  else if FpIsSNaN(b) then FpEstCommit(FRT, FpQuiet(b), FPSCR_VXSNAN, true, false, Rc)
  else if FpIsNaN(b) then FpEstCommit(FRT, b, zeros(32), true, false, Rc)
  else if FpIsInf(b) then FpEstCommit(FRT, zeros(64), zeros(32), true, false, Rc)
  else FpEstCommit(FRT, core[63 .. 0], zeros(32), false, false, Rc)
}

/* FPSCR moves */

val FpscrWriteField : (bits(32), bits(3), bits(4)) -> bits(32)
function FpscrWriteField(f, bf, v) = {
  let sh : bits(64) = sub_bits(0x000000000000001C, sail_shiftleft(zero_extend(bf, 64), 2));
  let m : bits(32) = shift_bits_left(0x0000000F, sh);
  or_vec(and_vec(f, not_vec(m)), shift_bits_left(zero_extend(v, 32), sh))
}

/* Writes `nf` over `f` where `m` is set; FEX and VX are computed. FX
   changes only when `m` covers it, or, with `raise` (mtfsb1), when the
   write sets an exception bit that was clear. */
val FpscrMove : (bits(32), bits(32), bits(32), bool) -> bits(32)
function FpscrMove(f, nf, m, raise) = {
  let g : bits(32) = or_vec(and_vec(f, not_vec(m)), and_vec(nf, m));
  let fresh : bool = raise & and_vec(and_vec(g, not_vec(f)), FPSCR_EXC) != zeros(32);
  let fx : bits(1) = if m[31] == bitone then g[31 .. 31] else if fresh then 0b1 else f[31 .. 31];
  FpscrSummary(fx @ g[30 .. 12] @ 0b0 @ g[10 .. 0])
}

val FpscrField : bits(3) -> bits(32)
function FpscrField(bf) = shift_bits_right(0xF0000000, sail_shiftleft(zero_extend(bf, 64), 2))

/* Floating-point loads and stores */

union clause ast = Lfs : (bits(5), bits(5), bits(16), bool)
function clause decode (0b110000 @ FRT : bits(5) @ RA : bits(5) @ D : bits(16)) = Some(Lfs(FRT, RA, D, false))
function clause decode (0b110001 @ FRT : bits(5) @ RA : bits(5) @ D : bits(16)) = Some(Lfs(FRT, RA, D, true))
function clause execute (Lfs(FRT, RA, D, update)) = {
  let b : bits(64) = if RA == 0b00000 & not_bool(update) then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, EXTS(D)));
  let v : bits(64) = FpDouble(MEMr(ea, 4));
  wFPR(FRT, v);
  if Impl64 == 0b0 then wPS1(FRT, v);
  if update then wGPR(RA, ea)
}

union clause ast = Lfd : (bits(5), bits(5), bits(16), bool)
function clause decode (0b110010 @ FRT : bits(5) @ RA : bits(5) @ D : bits(16)) = Some(Lfd(FRT, RA, D, false))
function clause decode (0b110011 @ FRT : bits(5) @ RA : bits(5) @ D : bits(16)) = Some(Lfd(FRT, RA, D, true))
function clause execute (Lfd(FRT, RA, D, update)) = {
  let b : bits(64) = if RA == 0b00000 & not_bool(update) then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, EXTS(D)));
  wFPR(FRT, MEMr(ea, 8));
  if update then wGPR(RA, ea)
}

union clause ast = Stfs : (bits(5), bits(5), bits(16), bool)
function clause decode (0b110100 @ FRS : bits(5) @ RA : bits(5) @ D : bits(16)) = Some(Stfs(FRS, RA, D, false))
function clause decode (0b110101 @ FRS : bits(5) @ RA : bits(5) @ D : bits(16)) = Some(Stfs(FRS, RA, D, true))
function clause execute (Stfs(FRS, RA, D, update)) = {
  let b : bits(64) = if RA == 0b00000 & not_bool(update) then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, EXTS(D)));
  MEMw(ea, 4, FpSingle(rFPR(FRS)));
  if update then wGPR(RA, ea)
}

union clause ast = Stfd : (bits(5), bits(5), bits(16), bool)
function clause decode (0b110110 @ FRS : bits(5) @ RA : bits(5) @ D : bits(16)) = Some(Stfd(FRS, RA, D, false))
function clause decode (0b110111 @ FRS : bits(5) @ RA : bits(5) @ D : bits(16)) = Some(Stfd(FRS, RA, D, true))
function clause execute (Stfd(FRS, RA, D, update)) = {
  let b : bits(64) = if RA == 0b00000 & not_bool(update) then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, EXTS(D)));
  MEMw(ea, 8, rFPR(FRS));
  if update then wGPR(RA, ea)
}

union clause ast = FpLoadX : (bits(5), bits(5), bits(5), bool, bool)
function clause decode (0b011111 @ FRT : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1000010111 @ _ : bits(1)) = Some(FpLoadX(FRT, RA, RB, false, false))
function clause decode (0b011111 @ FRT : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1000110111 @ _ : bits(1)) = Some(FpLoadX(FRT, RA, RB, false, true))
function clause decode (0b011111 @ FRT : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1001010111 @ _ : bits(1)) = Some(FpLoadX(FRT, RA, RB, true, false))
function clause decode (0b011111 @ FRT : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1001110111 @ _ : bits(1)) = Some(FpLoadX(FRT, RA, RB, true, true))
function clause execute (FpLoadX(FRT, RA, RB, double, update)) = {
  let b : bits(64) = if RA == 0b00000 & not_bool(update) then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, rGPR(RB)));
  if double then wFPR(FRT, MEMr(ea, 8)) else {
    let v : bits(64) = FpDouble(MEMr(ea, 4));
    wFPR(FRT, v);
    if Impl64 == 0b0 then wPS1(FRT, v)
  };
  if update then wGPR(RA, ea)
}

union clause ast = FpStoreX : (bits(5), bits(5), bits(5), bool, bool)
function clause decode (0b011111 @ FRS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1010010111 @ _ : bits(1)) = Some(FpStoreX(FRS, RA, RB, false, false))
function clause decode (0b011111 @ FRS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1010110111 @ _ : bits(1)) = Some(FpStoreX(FRS, RA, RB, false, true))
function clause decode (0b011111 @ FRS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1011010111 @ _ : bits(1)) = Some(FpStoreX(FRS, RA, RB, true, false))
function clause decode (0b011111 @ FRS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1011110111 @ _ : bits(1)) = Some(FpStoreX(FRS, RA, RB, true, true))
function clause execute (FpStoreX(FRS, RA, RB, double, update)) = {
  let b : bits(64) = if RA == 0b00000 & not_bool(update) then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, rGPR(RB)));
  if double then MEMw(ea, 8, rFPR(FRS)) else MEMw(ea, 4, FpSingle(rFPR(FRS)));
  if update then wGPR(RA, ea)
}

union clause ast = Stfiwx : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ FRS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1111010111 @ _ : bits(1)) = Some(Stfiwx(FRS, RA, RB))
function clause execute (Stfiwx(FRS, RA, RB)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, rGPR(RB)));
  MEMw(ea, 4, rFPR(FRS)[31 .. 0])
}

/* Arithmetic: primary opcode 63 is double precision, 59 single. */

union clause ast = Fadd : (bits(5), bits(5), bits(5), bool, bits(1))
function clause decode (0b111111 @ FRT : bits(5) @ FRA : bits(5) @ FRB : bits(5) @ _ : bits(5) @ 0b10101 @ Rc : bits(1)) = Some(Fadd(FRT, FRA, FRB, false, Rc))
function clause decode (0b111011 @ FRT : bits(5) @ FRA : bits(5) @ FRB : bits(5) @ _ : bits(5) @ 0b10101 @ Rc : bits(1)) = Some(Fadd(FRT, FRA, FRB, true, Rc))
function clause execute (Fadd(FRT, FRA, FRB, single, Rc)) = FpAddSub(FRT, FRA, FRB, false, single, Rc)

union clause ast = Fsub : (bits(5), bits(5), bits(5), bool, bits(1))
function clause decode (0b111111 @ FRT : bits(5) @ FRA : bits(5) @ FRB : bits(5) @ _ : bits(5) @ 0b10100 @ Rc : bits(1)) = Some(Fsub(FRT, FRA, FRB, false, Rc))
function clause decode (0b111011 @ FRT : bits(5) @ FRA : bits(5) @ FRB : bits(5) @ _ : bits(5) @ 0b10100 @ Rc : bits(1)) = Some(Fsub(FRT, FRA, FRB, true, Rc))
function clause execute (Fsub(FRT, FRA, FRB, single, Rc)) = FpAddSub(FRT, FRA, FRB, true, single, Rc)

union clause ast = Fmul : (bits(5), bits(5), bits(5), bool, bits(1))
function clause decode (0b111111 @ FRT : bits(5) @ FRA : bits(5) @ _ : bits(5) @ FRC : bits(5) @ 0b11001 @ Rc : bits(1)) = Some(Fmul(FRT, FRA, FRC, false, Rc))
function clause decode (0b111011 @ FRT : bits(5) @ FRA : bits(5) @ _ : bits(5) @ FRC : bits(5) @ 0b11001 @ Rc : bits(1)) = Some(Fmul(FRT, FRA, FRC, true, Rc))
function clause execute (Fmul(FRT, FRA, FRC, single, Rc)) = FpMul(FRT, FRA, FRC, single, Rc)

union clause ast = Fdiv : (bits(5), bits(5), bits(5), bool, bits(1))
function clause decode (0b111111 @ FRT : bits(5) @ FRA : bits(5) @ FRB : bits(5) @ _ : bits(5) @ 0b10010 @ Rc : bits(1)) = Some(Fdiv(FRT, FRA, FRB, false, Rc))
function clause decode (0b111011 @ FRT : bits(5) @ FRA : bits(5) @ FRB : bits(5) @ _ : bits(5) @ 0b10010 @ Rc : bits(1)) = Some(Fdiv(FRT, FRA, FRB, true, Rc))
function clause execute (Fdiv(FRT, FRA, FRB, single, Rc)) = FpDiv(FRT, FRA, FRB, single, Rc)

union clause ast = Fsqrt : (bits(5), bits(5), bool, bits(1))
function clause decode (0b111111 @ FRT : bits(5) @ _ : bits(5) @ FRB : bits(5) @ _ : bits(5) @ 0b10110 @ Rc : bits(1)) = Some(Fsqrt(FRT, FRB, false, Rc))
function clause decode (0b111011 @ FRT : bits(5) @ _ : bits(5) @ FRB : bits(5) @ _ : bits(5) @ 0b10110 @ Rc : bits(1)) = Some(Fsqrt(FRT, FRB, true, Rc))
function clause execute (Fsqrt(FRT, FRB, single, Rc)) = FpSqrt(FRT, FRB, single, Rc)

union clause ast = Fmadd : (bits(5), bits(5), bits(5), bits(5), bits(2), bool, bits(1))
function clause decode (0b111111 @ FRT : bits(5) @ FRA : bits(5) @ FRB : bits(5) @ FRC : bits(5) @ 0b111 @ k : bits(2) @ Rc : bits(1)) = Some(Fmadd(FRT, FRA, FRB, FRC, k, false, Rc))
function clause decode (0b111011 @ FRT : bits(5) @ FRA : bits(5) @ FRB : bits(5) @ FRC : bits(5) @ 0b111 @ k : bits(2) @ Rc : bits(1)) = Some(Fmadd(FRT, FRA, FRB, FRC, k, true, Rc))
function clause execute (Fmadd(FRT, FRA, FRB, FRC, k, single, Rc)) =
  FpMulAdd(FRT, FRA, FRB, FRC, k[0] == bitzero, k[1] == bitone, single, Rc)

union clause ast = Fsel : (bits(5), bits(5), bits(5), bits(5), bits(1))
function clause decode (0b111111 @ FRT : bits(5) @ FRA : bits(5) @ FRB : bits(5) @ FRC : bits(5) @ 0b10111 @ Rc : bits(1)) = Some(Fsel(FRT, FRA, FRB, FRC, Rc))
function clause execute (Fsel(FRT, FRA, FRB, FRC, Rc)) = {
  let a : bits(64) = rFPR(FRA);
  let ge : bool = not_bool(FpIsNaN(a)) & (a[63] == bitzero | FpIsZero(a));
  wFPR(FRT, if ge then rFPR(FRC) else rFPR(FRB));
  if Rc == 0b1 then FpCR1()
}

union clause ast = Fres : (bits(5), bits(5), bits(1))
function clause decode (0b111011 @ FRT : bits(5) @ _ : bits(5) @ FRB : bits(5) @ _ : bits(5) @ 0b11000 @ Rc : bits(1)) = Some(Fres(FRT, FRB, Rc))
function clause execute (Fres(FRT, FRB, Rc)) = FpRecipEst(FRT, FRB, Rc)

union clause ast = Frsqrte : (bits(5), bits(5), bits(1))
function clause decode (0b111111 @ FRT : bits(5) @ _ : bits(5) @ FRB : bits(5) @ _ : bits(5) @ 0b11010 @ Rc : bits(1)) = Some(Frsqrte(FRT, FRB, Rc))
function clause execute (Frsqrte(FRT, FRB, Rc)) = FpRsqrtEst(FRT, FRB, Rc)

/* Rounding, conversion, compare and move */

union clause ast = Frsp : (bits(5), bits(5), bits(1))
function clause decode (0b111111 @ FRT : bits(5) @ _ : bits(5) @ FRB : bits(5) @ 0b0000001100 @ Rc : bits(1)) = Some(Frsp(FRT, FRB, Rc))
function clause execute (Frsp(FRT, FRB, Rc)) = FpRoundSingle(FRT, FRB, Rc)

union clause ast = Fctiw : (bits(5), bits(5), bool, bits(1))
function clause decode (0b111111 @ FRT : bits(5) @ _ : bits(5) @ FRB : bits(5) @ 0b0000001110 @ Rc : bits(1)) = Some(Fctiw(FRT, FRB, false, Rc))
function clause decode (0b111111 @ FRT : bits(5) @ _ : bits(5) @ FRB : bits(5) @ 0b0000001111 @ Rc : bits(1)) = Some(Fctiw(FRT, FRB, true, Rc))
function clause execute (Fctiw(FRT, FRB, zero, Rc)) = FpToInt(FRT, FRB, false, zero, Rc)

union clause ast = Fctid : (bits(5), bits(5), bool, bits(1))
function clause decode (0b111111 @ FRT : bits(5) @ _ : bits(5) @ FRB : bits(5) @ 0b1100101110 @ Rc : bits(1)) = Some(Fctid(FRT, FRB, false, Rc))
function clause decode (0b111111 @ FRT : bits(5) @ _ : bits(5) @ FRB : bits(5) @ 0b1100101111 @ Rc : bits(1)) = Some(Fctid(FRT, FRB, true, Rc))
function clause execute (Fctid(FRT, FRB, zero, Rc)) = FpToInt(FRT, FRB, true, zero, Rc)

union clause ast = Fcfid : (bits(5), bits(5), bits(1))
function clause decode (0b111111 @ FRT : bits(5) @ _ : bits(5) @ FRB : bits(5) @ 0b1101001110 @ Rc : bits(1)) = Some(Fcfid(FRT, FRB, Rc))
function clause execute (Fcfid(FRT, FRB, Rc)) = FpFromInt(FRT, FRB, Rc)

union clause ast = Fcmp : (bits(3), bits(5), bits(5), bool)
function clause decode (0b111111 @ BF : bits(3) @ _ : bits(2) @ FRA : bits(5) @ FRB : bits(5) @ 0b0000000000 @ _ : bits(1)) = Some(Fcmp(BF, FRA, FRB, false))
function clause decode (0b111111 @ BF : bits(3) @ _ : bits(2) @ FRA : bits(5) @ FRB : bits(5) @ 0b0000100000 @ _ : bits(1)) = Some(Fcmp(BF, FRA, FRB, true))
function clause execute (Fcmp(BF, FRA, FRB, ordered)) = FpCompare(BF, rFPR(FRA), rFPR(FRB), ordered)

union clause ast = Fmove : (bits(5), bits(5), bits(2), bits(1))
function clause decode (0b111111 @ FRT : bits(5) @ _ : bits(5) @ FRB : bits(5) @ 0b0001001000 @ Rc : bits(1)) = Some(Fmove(FRT, FRB, 0b00, Rc))
function clause decode (0b111111 @ FRT : bits(5) @ _ : bits(5) @ FRB : bits(5) @ 0b0000101000 @ Rc : bits(1)) = Some(Fmove(FRT, FRB, 0b01, Rc))
function clause decode (0b111111 @ FRT : bits(5) @ _ : bits(5) @ FRB : bits(5) @ 0b0100001000 @ Rc : bits(1)) = Some(Fmove(FRT, FRB, 0b10, Rc))
function clause decode (0b111111 @ FRT : bits(5) @ _ : bits(5) @ FRB : bits(5) @ 0b0010001000 @ Rc : bits(1)) = Some(Fmove(FRT, FRB, 0b11, Rc))
function clause execute (Fmove(FRT, FRB, how, Rc)) = FpMove(FRT, FRB, how, Rc)

/* FPSCR instructions */

union clause ast = Mffs : (bits(5), bits(1))
function clause decode (0b111111 @ FRT : bits(5) @ _ : bits(5) @ _ : bits(5) @ 0b1001000111 @ Rc : bits(1)) = Some(Mffs(FRT, Rc))
function clause execute (Mffs(FRT, Rc)) = {
  let f : bits(32) = FPSCR;
  wFPR(FRT, (if Impl64 == 0b1 then zeros(32) else 0xFFF80000) @ f);
  if Rc == 0b1 then FpCR1()
}

union clause ast = Mcrfs : (bits(3), bits(3))
function clause decode (0b111111 @ BF : bits(3) @ _ : bits(2) @ BFA : bits(3) @ _ : bits(2) @ _ : bits(5) @ 0b0001000000 @ _ : bits(1)) = Some(Mcrfs(BF, BFA))
function clause execute (Mcrfs(BF, BFA)) = {
  let f : bits(32) = FPSCR;
  let m : bits(32) = FpscrField(BFA);
  let v : bits(32) = shift_bits_right(and_vec(f, m), sub_bits(0x000000000000001C, sail_shiftleft(zero_extend(BFA, 64), 2)));
  wCRField(BF, v[3 .. 0]);
  let clear : bits(32) = and_vec(m, or_vec(FPSCR_EXC, 0x80000000));
  FPSCR = FpscrSummary(and_vec(f, not_vec(clear)))
}

union clause ast = Mtfsfi : (bits(3), bits(4), bits(1))
function clause decode (0b111111 @ BF : bits(3) @ _ : bits(2) @ _ : bits(5) @ U : bits(4) @ _ : bits(1) @ 0b0010000110 @ Rc : bits(1)) = Some(Mtfsfi(BF, U, Rc))
function clause execute (Mtfsfi(BF, U, Rc)) = {
  let f : bits(32) = FPSCR;
  FPSCR = FpscrMove(f, FpscrWriteField(f, BF, U), FpscrField(BF), false);
  if Rc == 0b1 then FpCR1()
}

union clause ast = Mtfsf : (bits(8), bits(5), bits(1))
function clause decode (0b111111 @ _ : bits(1) @ FLM : bits(8) @ _ : bits(1) @ FRB : bits(5) @ 0b1011000111 @ Rc : bits(1)) = Some(Mtfsf(FLM, FRB, Rc))
function clause execute (Mtfsf(FLM, FRB, Rc)) = {
  let f : bits(32) = FPSCR;
  let m : bits(32) =
    replicate_bits(FLM[7 .. 7], 4) @ replicate_bits(FLM[6 .. 6], 4) @ replicate_bits(FLM[5 .. 5], 4) @
    replicate_bits(FLM[4 .. 4], 4) @ replicate_bits(FLM[3 .. 3], 4) @ replicate_bits(FLM[2 .. 2], 4) @
    replicate_bits(FLM[1 .. 1], 4) @ replicate_bits(FLM[0 .. 0], 4);
  FPSCR = FpscrMove(f, rFPR(FRB)[31 .. 0], m, false);
  if Rc == 0b1 then FpCR1()
}

union clause ast = Mtfsb : (bits(5), bits(1), bits(1))
function clause decode (0b111111 @ BT : bits(5) @ _ : bits(5) @ _ : bits(5) @ 0b0000100110 @ Rc : bits(1)) = Some(Mtfsb(BT, 0b1, Rc))
function clause decode (0b111111 @ BT : bits(5) @ _ : bits(5) @ _ : bits(5) @ 0b0001000110 @ Rc : bits(1)) = Some(Mtfsb(BT, 0b0, Rc))
function clause execute (Mtfsb(BT, v, Rc)) = {
  let f : bits(32) = FPSCR;
  let m : bits(32) = shift_bits_right(0x80000000, BT);
  let m2 : bits(32) = and_vec(m, not_vec(0x60000000));
  let nf : bits(32) = if v == 0b1 then or_vec(f, m2) else and_vec(f, not_vec(m2));
  FPSCR = FpscrMove(f, nf, m2, v == 0b1);
  if Rc == 0b1 then FpCR1()
}
