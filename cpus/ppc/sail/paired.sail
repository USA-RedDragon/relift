/* The paired-single instructions of the 750 (Gekko and Broadway): relift's
own model, written from IBM's Gekko user's manual and checked against the
expectations of Dolphin's hardware tests (`cputest/pairedmove.cpp`, run on
the consoles; GPL, used for its recorded facts only).

Every FPR on the 750 is a pair: ps0 is the register `rFPR` names, ps1 is
`rPS1`. Both hold doubles.

Facts the hardware tests record, which this model follows:
- A move (ps_mr, ps_neg, ps_abs, ps_nabs, ps_merge, ps_sel, and the
  passed-through halves of ps_sum0 and ps_sum1) writes a value taken from
  a ps0 into the result's ps0 rounded to single precision in the FPSCR
  rounding mode, keeping the double exponent (`PsRound`), and a value
  taken from a ps1 into the result's ps0 truncated (`PsTrunc`). The
  result's ps1 is the source value unchanged.
- ps_res and ps_rsqrte give the 750's fres and frsqrte estimates
  truncated. The ps1 half estimates its operand truncated, except that a
  nonzero operand whose truncation is zero is estimated whole with its
  sign set.

Not checked on hardware, from Dolphin's interpreter: the arithmetic of
each half (single-precision results, the C operand of a multiply rounded
first, `FpRoundC`); FR and FI from the ps0 half; exceptions from both
halves. FPRF is set from the ps0 result (the manual), from ps1 for
ps_sum1 (Dolphin; the computed half). An enabled invalid operation or
zero divide in either half leaves both unchanged, as the scalar
instructions do.

Quantized loads and stores (psq_l, psq_st) convert through GQR's type and
scale. Loads are exact. A store rounds the value to single precision to
nearest, scales it by the power of two, truncates toward zero and
saturates to the type (Dolphin's interpreter); a NaN, or a reserved type,
leaves through `FpUnknown`. dcbz_l (the locked cache) is not modeled. */

/* A value with its low 29 fraction bits cleared. */
val PsTrunc : bits(64) -> bits(64)
function PsTrunc(x) = and_vec(x, 0xFFFFFFFFE0000000)

/* A value rounded to 23 fraction bits under FPSCR RN, the double exponent
   kept, with no special case for infinities and NaNs (ps_sum1's ps0); a
   rounding up of a double denormal does not carry into the exponent. */
val PsRoundFinite : bits(64) -> bits(64)
function PsRoundFinite(x) = {
  let low : bits(29) = x[28 .. 0];
  let down : bits(64) = PsTrunc(x);
  let up0 : bits(64) = if low == zeros(29) then down else add_bits(down, 0x0000000020000000);
  let up : bits(64) = if x[62 .. 52] == zeros(11) then and_vec(up0, 0x800FFFFFFFFFFFFF) else up0;
  let f : bits(32) = FPSCR;
  let rn : bits(2) = f[1 .. 0];
  let half : bits(29) = 0b10000000000000000000000000000;
  if rn == 0b00 then {
    if low >_u half | (low == half & x[29] == bitone) then up else down
  } else if rn == 0b01 then down
  else if rn == 0b10 then { if x[63] == bitzero then up else down }
  else { if x[63] == bitone then up else down }
}

/* ps0 out of a move: infinities and NaNs truncated, others by
   `PsRoundFinite`. */
val PsRound : bits(64) -> bits(64)
function PsRound(x) = if x[62 .. 52] == 0b11111111111 then PsTrunc(x) else PsRoundFinite(x)

/* Writes both halves and ends an arithmetic paired instruction: `exc`
   from both halves, FR and FI from ps0, FPRF from `cls`. */
val PsCommit : (bits(5), bits(64), bits(64), bits(32), bits(1), bits(1), bits(64), bits(1)) -> unit
function PsCommit(FRT, r0, r1, exc, fr, fi, cls, Rc) = {
  let f : bits(32) = FPSCR;
  let vx : bool = and_vec(exc, FPSCR_VXALL) != zeros(32);
  let zx : bool = and_vec(exc, FPSCR_ZX) != zeros(32);
  let keep : bool = (vx & f[7] == bitone) | (zx & f[4] == bitone);
  let exc2 : bits(32) = if fi == 0b1 & not_bool(keep) then or_vec(exc, FPSCR_XX) else exc;
  let g : bits(32) = FpscrRaise(f, exc2);
  let fprf : bits(5) = if keep then g[16 .. 12] else FpClass(FpSingleNaN(cls), true);
  let frfi : bits(2) = if keep then 0b00 else fr @ fi;
  FPSCR = g[31 .. 19] @ frfi @ fprf @ g[11 .. 0];
  if not_bool(keep) then {
    wFPR(FRT, FpSingleNaN(r0));
    wPS1(FRT, FpSingleNaN(r1))
  };
  if Rc == 0b1 then FpCR1()
}

/* Writes a move's result. */
val PsWrite : (bits(5), bits(64), bits(64), bits(1)) -> unit
function PsWrite(FRT, r0, r1, Rc) = {
  wFPR(FRT, r0);
  wPS1(FRT, r1);
  if Rc == 0b1 then FpCR1()
}

/* Arithmetic */

union clause ast = PsAddSub : (bits(5), bits(5), bits(5), bool, bits(1))
function clause decode (0b000100 @ FRT : bits(5) @ FRA : bits(5) @ FRB : bits(5) @ _ : bits(5) @ 0b10100 @ Rc : bits(1)) = Some(PsAddSub(FRT, FRA, FRB, true, Rc))
function clause decode (0b000100 @ FRT : bits(5) @ FRA : bits(5) @ FRB : bits(5) @ _ : bits(5) @ 0b10101 @ Rc : bits(1)) = Some(PsAddSub(FRT, FRA, FRB, false, Rc))
function clause execute (PsAddSub(FRT, FRA, FRB, sub, Rc)) = {
  let (r0, e0, fr, fi) = FpAddSubV(rFPR(FRA), rFPR(FRB), sub, true);
  let (r1, e1, _, _) = FpAddSubV(rPS1(FRA), rPS1(FRB), sub, true);
  PsCommit(FRT, r0, r1, or_vec(e0, e1), fr, fi, r0, Rc)
}

union clause ast = PsMul : (bits(5), bits(5), bits(5), bits(1))
function clause decode (0b000100 @ FRT : bits(5) @ FRA : bits(5) @ _ : bits(5) @ FRC : bits(5) @ 0b11001 @ Rc : bits(1)) = Some(PsMul(FRT, FRA, FRC, Rc))
function clause execute (PsMul(FRT, FRA, FRC, Rc)) = {
  let (r0, e0, fr, fi) = FpMulV(rFPR(FRA), FpRoundC(rFPR(FRC)), true);
  let (r1, e1, _, _) = FpMulV(rPS1(FRA), FpRoundC(rPS1(FRC)), true);
  PsCommit(FRT, r0, r1, or_vec(e0, e1), fr, fi, r0, Rc)
}

union clause ast = PsMulScalar : (bits(5), bits(5), bits(5), bool, bits(1))
function clause decode (0b000100 @ FRT : bits(5) @ FRA : bits(5) @ _ : bits(5) @ FRC : bits(5) @ 0b01100 @ Rc : bits(1)) = Some(PsMulScalar(FRT, FRA, FRC, false, Rc))
function clause decode (0b000100 @ FRT : bits(5) @ FRA : bits(5) @ _ : bits(5) @ FRC : bits(5) @ 0b01101 @ Rc : bits(1)) = Some(PsMulScalar(FRT, FRA, FRC, true, Rc))
function clause execute (PsMulScalar(FRT, FRA, FRC, hi, Rc)) = {
  let c : bits(64) = FpRoundC(if hi then rPS1(FRC) else rFPR(FRC));
  let (r0, e0, fr, fi) = FpMulV(rFPR(FRA), c, true);
  let (r1, e1, _, _) = FpMulV(rPS1(FRA), c, true);
  PsCommit(FRT, r0, r1, or_vec(e0, e1), fr, fi, r0, Rc)
}

union clause ast = PsDiv : (bits(5), bits(5), bits(5), bits(1))
function clause decode (0b000100 @ FRT : bits(5) @ FRA : bits(5) @ FRB : bits(5) @ _ : bits(5) @ 0b10010 @ Rc : bits(1)) = Some(PsDiv(FRT, FRA, FRB, Rc))
function clause execute (PsDiv(FRT, FRA, FRB, Rc)) = {
  let (r0, e0, fr, fi) = FpDivV(rFPR(FRA), rFPR(FRB), true);
  let (r1, e1, _, _) = FpDivV(rPS1(FRA), rPS1(FRB), true);
  PsCommit(FRT, r0, r1, or_vec(e0, e1), fr, fi, r0, Rc)
}

union clause ast = PsMulAdd : (bits(5), bits(5), bits(5), bits(5), bool, bool, bits(1))
function clause decode (0b000100 @ FRT : bits(5) @ FRA : bits(5) @ FRB : bits(5) @ FRC : bits(5) @ 0b11100 @ Rc : bits(1)) = Some(PsMulAdd(FRT, FRA, FRB, FRC, true, false, Rc))
function clause decode (0b000100 @ FRT : bits(5) @ FRA : bits(5) @ FRB : bits(5) @ FRC : bits(5) @ 0b11101 @ Rc : bits(1)) = Some(PsMulAdd(FRT, FRA, FRB, FRC, false, false, Rc))
function clause decode (0b000100 @ FRT : bits(5) @ FRA : bits(5) @ FRB : bits(5) @ FRC : bits(5) @ 0b11110 @ Rc : bits(1)) = Some(PsMulAdd(FRT, FRA, FRB, FRC, true, true, Rc))
function clause decode (0b000100 @ FRT : bits(5) @ FRA : bits(5) @ FRB : bits(5) @ FRC : bits(5) @ 0b11111 @ Rc : bits(1)) = Some(PsMulAdd(FRT, FRA, FRB, FRC, false, true, Rc))
function clause execute (PsMulAdd(FRT, FRA, FRB, FRC, sub, neg, Rc)) = {
  let (r0, e0, fr, fi) = FpMulAddV(rFPR(FRA), rFPR(FRB), FpRoundC(rFPR(FRC)), sub, neg, true);
  let (r1, e1, _, _) = FpMulAddV(rPS1(FRA), rPS1(FRB), FpRoundC(rPS1(FRC)), sub, neg, true);
  PsCommit(FRT, r0, r1, or_vec(e0, e1), fr, fi, r0, Rc)
}

union clause ast = PsMulAddScalar : (bits(5), bits(5), bits(5), bits(5), bool, bits(1))
function clause decode (0b000100 @ FRT : bits(5) @ FRA : bits(5) @ FRB : bits(5) @ FRC : bits(5) @ 0b01110 @ Rc : bits(1)) = Some(PsMulAddScalar(FRT, FRA, FRB, FRC, false, Rc))
function clause decode (0b000100 @ FRT : bits(5) @ FRA : bits(5) @ FRB : bits(5) @ FRC : bits(5) @ 0b01111 @ Rc : bits(1)) = Some(PsMulAddScalar(FRT, FRA, FRB, FRC, true, Rc))
function clause execute (PsMulAddScalar(FRT, FRA, FRB, FRC, hi, Rc)) = {
  let c : bits(64) = FpRoundC(if hi then rPS1(FRC) else rFPR(FRC));
  let (r0, e0, fr, fi) = FpMulAddV(rFPR(FRA), rFPR(FRB), c, false, false, true);
  let (r1, e1, _, _) = FpMulAddV(rPS1(FRA), rPS1(FRB), c, false, false, true);
  PsCommit(FRT, r0, r1, or_vec(e0, e1), fr, fi, r0, Rc)
}

/* ps_sum0: ps0 := a.ps0 + b.ps1, ps1 := c.ps1; ps_sum1: ps0 := c.ps0
   (rounded as a move), ps1 := a.ps0 + b.ps1. */
union clause ast = PsSum : (bits(5), bits(5), bits(5), bits(5), bool, bits(1))
function clause decode (0b000100 @ FRT : bits(5) @ FRA : bits(5) @ FRB : bits(5) @ FRC : bits(5) @ 0b01010 @ Rc : bits(1)) = Some(PsSum(FRT, FRA, FRB, FRC, false, Rc))
function clause decode (0b000100 @ FRT : bits(5) @ FRA : bits(5) @ FRB : bits(5) @ FRC : bits(5) @ 0b01011 @ Rc : bits(1)) = Some(PsSum(FRT, FRA, FRB, FRC, true, Rc))
function clause execute (PsSum(FRT, FRA, FRB, FRC, hi, Rc)) = {
  let (s, e, fr, fi) = FpAddSubV(rFPR(FRA), rPS1(FRB), false, true);
  let f : bits(32) = FPSCR;
  let vx : bool = and_vec(e, FPSCR_VXALL) != zeros(32);
  let keep : bool = vx & f[7] == bitone;
  let exc : bits(32) = if fi == 0b1 & not_bool(keep) then or_vec(e, FPSCR_XX) else e;
  let g : bits(32) = FpscrRaise(f, exc);
  let fprf : bits(5) = if keep then g[16 .. 12] else FpClass(FpSingleNaN(s), true);
  let frfi : bits(2) = if keep then 0b00 else fr @ fi;
  FPSCR = g[31 .. 19] @ frfi @ fprf @ g[11 .. 0];
  if not_bool(keep) then {
    if hi then {
      wFPR(FRT, PsRoundFinite(rFPR(FRC)));
      wPS1(FRT, FpSingleNaN(s))
    } else {
      let c1 : bits(64) = rPS1(FRC);
      wFPR(FRT, FpSingleNaN(s));
      wPS1(FRT, c1)
    }
  };
  if Rc == 0b1 then FpCR1()
}

/* Estimates */

/* One half of ps_res or ps_rsqrte on `x`: the scalar rules, truncated.
   Gives the result, the exceptions and whether FR and FI are cleared. */
val PsEst : (bits(64), bool) -> (bits(64), bits(32), bool)
function PsEst(x, rsqrt) = {
  let core : bits(69) = FpCore(if rsqrt then 0xC else 0xB, zeros(64), x, zeros(64), FpCtl(not_bool(rsqrt)));
  let neg : bool = x[63] == bitone & not_bool(FpIsZero(x)) & not_bool(FpIsNaN(x));
  let inf : bits(64) = x[63 .. 63] @ 0x7FF0000000000000[62 .. 0];
  if rsqrt & neg then (FP_QNAN, FPSCR_VXSQRT, true)
  else if FpIsZero(x) then (inf, FPSCR_ZX, true)
  else if FpIsSNaN(x) then (PsTrunc(FpQuiet(x)), FPSCR_VXSNAN, true)
  else if FpIsNaN(x) then (PsTrunc(x), zeros(32), true)
  else if FpIsInf(x) then (if rsqrt then zeros(64) else x[63 .. 63] @ zeros(63), zeros(32), true)
  else (PsTrunc(core[63 .. 0]), zeros(32), false)
}

/* ps1's operand of an estimate: truncated, except that a nonzero value
   whose truncation is zero is taken whole with its sign set. */
val PsEstIn1 : bits(64) -> bits(64)
function PsEstIn1(x) =
  if PsTrunc(x)[62 .. 0] == zeros(63) & x[62 .. 0] != zeros(63) then 0b1 @ x[62 .. 0]
  else PsTrunc(x)

val PsEstimate : (bits(5), bits(5), bool, bits(1)) -> unit
function PsEstimate(FRT, FRB, rsqrt, Rc) = {
  let (r0, e0, c0) = PsEst(rFPR(FRB), rsqrt);
  let (r1, e1, _) = PsEst(PsEstIn1(rPS1(FRB)), rsqrt);
  let exc : bits(32) = or_vec(e0, e1);
  let f : bits(32) = FPSCR;
  let vx : bool = and_vec(exc, FPSCR_VXALL) != zeros(32);
  let zx : bool = and_vec(exc, FPSCR_ZX) != zeros(32);
  let keep : bool = (vx & f[7] == bitone) | (zx & f[4] == bitone);
  let g : bits(32) = FpscrRaise(f, exc);
  let frfi : bits(2) = if c0 then 0b00 else g[18 .. 17];
  let fprf : bits(5) = if keep then g[16 .. 12] else FpClass(r0, not_bool(rsqrt));
  FPSCR = g[31 .. 19] @ frfi @ fprf @ g[11 .. 0];
  if not_bool(keep) then {
    wFPR(FRT, r0);
    wPS1(FRT, r1)
  };
  if Rc == 0b1 then FpCR1()
}

union clause ast = PsRes : (bits(5), bits(5), bits(1))
function clause decode (0b000100 @ FRT : bits(5) @ _ : bits(5) @ FRB : bits(5) @ _ : bits(5) @ 0b11000 @ Rc : bits(1)) = Some(PsRes(FRT, FRB, Rc))
function clause execute (PsRes(FRT, FRB, Rc)) = PsEstimate(FRT, FRB, false, Rc)

union clause ast = PsRsqrte : (bits(5), bits(5), bits(1))
function clause decode (0b000100 @ FRT : bits(5) @ _ : bits(5) @ FRB : bits(5) @ _ : bits(5) @ 0b11010 @ Rc : bits(1)) = Some(PsRsqrte(FRT, FRB, Rc))
function clause execute (PsRsqrte(FRT, FRB, Rc)) = PsEstimate(FRT, FRB, true, Rc)

/* Moves, select and compare */

/* op: 0b00 negate, 0b01 move, 0b10 negative absolute, 0b11 absolute. */
val PsSign : (bits(64), bits(2)) -> bits(64)
function PsSign(x, op) =
  if op == 0b00 then FpNeg(x)
  else if op == 0b01 then x
  else if op == 0b10 then 0b1 @ x[62 .. 0]
  else 0b0 @ x[62 .. 0]

union clause ast = PsMove : (bits(5), bits(5), bits(2), bits(1))
function clause decode (0b000100 @ FRT : bits(5) @ _ : bits(5) @ FRB : bits(5) @ 0b0000101000 @ Rc : bits(1)) = Some(PsMove(FRT, FRB, 0b00, Rc))
function clause decode (0b000100 @ FRT : bits(5) @ _ : bits(5) @ FRB : bits(5) @ 0b0001001000 @ Rc : bits(1)) = Some(PsMove(FRT, FRB, 0b01, Rc))
function clause decode (0b000100 @ FRT : bits(5) @ _ : bits(5) @ FRB : bits(5) @ 0b0010001000 @ Rc : bits(1)) = Some(PsMove(FRT, FRB, 0b10, Rc))
function clause decode (0b000100 @ FRT : bits(5) @ _ : bits(5) @ FRB : bits(5) @ 0b0100001000 @ Rc : bits(1)) = Some(PsMove(FRT, FRB, 0b11, Rc))
function clause execute (PsMove(FRT, FRB, op, Rc)) =
  PsWrite(FRT, PsRound(PsSign(rFPR(FRB), op)), PsSign(rPS1(FRB), op), Rc)

union clause ast = PsMerge : (bits(5), bits(5), bits(5), bool, bool, bits(1))
function clause decode (0b000100 @ FRT : bits(5) @ FRA : bits(5) @ FRB : bits(5) @ 0b1000010000 @ Rc : bits(1)) = Some(PsMerge(FRT, FRA, FRB, false, false, Rc))
function clause decode (0b000100 @ FRT : bits(5) @ FRA : bits(5) @ FRB : bits(5) @ 0b1000110000 @ Rc : bits(1)) = Some(PsMerge(FRT, FRA, FRB, false, true, Rc))
function clause decode (0b000100 @ FRT : bits(5) @ FRA : bits(5) @ FRB : bits(5) @ 0b1001010000 @ Rc : bits(1)) = Some(PsMerge(FRT, FRA, FRB, true, false, Rc))
function clause decode (0b000100 @ FRT : bits(5) @ FRA : bits(5) @ FRB : bits(5) @ 0b1001110000 @ Rc : bits(1)) = Some(PsMerge(FRT, FRA, FRB, true, true, Rc))
function clause execute (PsMerge(FRT, FRA, FRB, ha, hb, Rc)) = {
  let r0 : bits(64) = if ha then PsTrunc(rPS1(FRA)) else PsRound(rFPR(FRA));
  let r1 : bits(64) = if hb then rPS1(FRB) else rFPR(FRB);
  PsWrite(FRT, r0, r1, Rc)
}

/* ps_sel: each half is c where a >= 0 (a NaN is not), else b. */
union clause ast = PsSel : (bits(5), bits(5), bits(5), bits(5), bits(1))
function clause decode (0b000100 @ FRT : bits(5) @ FRA : bits(5) @ FRB : bits(5) @ FRC : bits(5) @ 0b10111 @ Rc : bits(1)) = Some(PsSel(FRT, FRA, FRB, FRC, Rc))
function clause execute (PsSel(FRT, FRA, FRB, FRC, Rc)) = {
  let a0 : bits(64) = rFPR(FRA);
  let a1 : bits(64) = rPS1(FRA);
  let ge0 : bool = not_bool(FpIsNaN(a0)) & (a0[63] == bitzero | FpIsZero(a0));
  let ge1 : bool = not_bool(FpIsNaN(a1)) & (a1[63] == bitzero | FpIsZero(a1));
  let r0 : bits(64) = PsRound(if ge0 then rFPR(FRC) else rFPR(FRB));
  let r1 : bits(64) = if ge1 then rPS1(FRC) else rPS1(FRB);
  PsWrite(FRT, r0, r1, Rc)
}

union clause ast = PsCmp : (bits(3), bits(5), bits(5), bool, bool)
function clause decode (0b000100 @ BF : bits(3) @ _ : bits(2) @ FRA : bits(5) @ FRB : bits(5) @ 0b0000000000 @ _ : bits(1)) = Some(PsCmp(BF, FRA, FRB, false, false))
function clause decode (0b000100 @ BF : bits(3) @ _ : bits(2) @ FRA : bits(5) @ FRB : bits(5) @ 0b0000100000 @ _ : bits(1)) = Some(PsCmp(BF, FRA, FRB, false, true))
function clause decode (0b000100 @ BF : bits(3) @ _ : bits(2) @ FRA : bits(5) @ FRB : bits(5) @ 0b0001000000 @ _ : bits(1)) = Some(PsCmp(BF, FRA, FRB, true, false))
function clause decode (0b000100 @ BF : bits(3) @ _ : bits(2) @ FRA : bits(5) @ FRB : bits(5) @ 0b0001100000 @ _ : bits(1)) = Some(PsCmp(BF, FRA, FRB, true, true))
function clause execute (PsCmp(BF, FRA, FRB, hi, ordered)) =
  if hi then FpCompare(BF, rPS1(FRA), rPS1(FRB), ordered)
  else FpCompare(BF, rFPR(FRA), rFPR(FRB), ordered)

/* Quantized loads and stores */

/* The power of two of a GQR scale field: 0 to 31 is 2^s, 32 to 63 is
   2^(s - 64). */
val PsScale : bits(6) -> bits(12)
function PsScale(s) = sign_extend(s, 12)

/* An integer of `ty` (4 u8, 5 u16, 6 s8, 7 s16) in memory as a double:
   exact, the integer times 2^-scale. */
val PsDequant : (bits(3), bits(6), bits(16)) -> bits(64)
function PsDequant(ty, sc, v) = {
  let i : bits(64) =
    if ty == 0b100 then zero_extend(v[7 .. 0], 64)
    else if ty == 0b101 then zero_extend(v, 64)
    else if ty == 0b110 then sign_extend(v[7 .. 0], 64)
    else sign_extend(v, 64);
  let core : bits(69) = FpCore(0xA, zeros(64), i, zeros(64), 0b0000000);
  let d : bits(64) = core[63 .. 0];
  if FpIsZero(d) then d
  else d[63 .. 63] @ sub_bits(d[62 .. 52], PsScale(sc)[10 .. 0]) @ d[51 .. 0]
}

/* A double as an integer of `ty`: rounded to single precision to nearest,
   times 2^scale, truncated toward zero, saturated. */
val PsQuant : (bits(3), bits(6), bits(64)) -> bits(16)
function PsQuant(ty, sc, x) = {
  let core : bits(69) = FpCore(0x7, zeros(64), x, zeros(64), 0b0000100);
  let f : bits(64) = if FpIsInf(x) | FpIsZero(x) then x else core[63 .. 0];
  let lo : bits(32) =
    if ty == 0b100 | ty == 0b101 then 0x00000000 else if ty == 0b110 then 0xFFFFFF80 else 0xFFFF8000;
  let hi : bits(32) =
    if ty == 0b100 then 0x000000FF else if ty == 0b101 then 0x0000FFFF
    else if ty == 0b110 then 0x0000007F else 0x00007FFF;
  let s : bits(64) = f[63 .. 63] @ add_bits(f[62 .. 52], PsScale(sc)[10 .. 0]) @ f[51 .. 0];
  let t : bits(69) = FpCore(0x8, zeros(64), s, zeros(64), 0b0000001);
  let v : bits(32) = t[31 .. 0];
  let n : bits(32) =
    if FpIsInf(f) then (if f[63] == bitone then lo else hi)
    else if FpIsZero(f) then zeros(32)
    else if v <_s lo then lo
    else if v >_s hi then hi
    else v;
  n[15 .. 0]
}

/* Loads one value of `ty` at `ea`, its size by the type. */
val PsLoadOne : (bits(3), bits(6), bits(64)) -> bits(64)
function PsLoadOne(ty, sc, ea) =
  if ty == 0b000 then FpDouble(MEMr(ea, 4))
  else if ty == 0b100 | ty == 0b110 then PsDequant(ty, sc, zero_extend(MEMr(ea, 1), 16))
  else PsDequant(ty, sc, MEMr(ea, 2))

val PsqLoad : (bits(5), bits(5), bits(64), bits(1), bits(3), bool) -> unit
function PsqLoad(FRT, RA, ea, W, I, update) = {
  let gqr : bits(32) = rGQR(I);
  let ty : bits(3) = gqr[18 .. 16];
  let sc : bits(6) = gqr[29 .. 24];
  if ty == 0b001 | ty == 0b010 | ty == 0b011 then FpUnknown();
  let size : bits(64) = if ty == 0b000 then 0x0000000000000004 else if ty == 0b100 | ty == 0b110 then 0x0000000000000001 else 0x0000000000000002;
  let p0 : bits(64) = PsLoadOne(ty, sc, ea);
  let p1 : bits(64) = if W == 0b1 then 0x3FF0000000000000 else PsLoadOne(ty, sc, EA(add_bits(ea, size)));
  wFPR(FRT, p0);
  wPS1(FRT, p1);
  if update then wGPR(RA, ea)
}

/* psq_st float: the double as a single without rounding; values under the
   single normal range store as a zero of their sign (Dolphin's
   interpreter). */
val PsSingleFtz : bits(64) -> bits(32)
function PsSingleFtz(x) =
  if x[62 .. 52] >_u 0b01110000000 | x[62 .. 0] == zeros(63) then x[63 .. 62] @ x[58 .. 29]
  else x[63 .. 63] @ zeros(31)

val PsStoreOne : (bits(3), bits(6), bits(64), bits(64)) -> unit
function PsStoreOne(ty, sc, ea, x) =
  if ty == 0b000 then MEMw(ea, 4, PsSingleFtz(x))
  else if ty == 0b100 | ty == 0b110 then MEMw(ea, 1, PsQuant(ty, sc, x)[7 .. 0])
  else MEMw(ea, 2, PsQuant(ty, sc, x))

val PsqStore : (bits(5), bits(5), bits(64), bits(1), bits(3), bool) -> unit
function PsqStore(FRS, RA, ea, W, I, update) = {
  let gqr : bits(32) = rGQR(I);
  let ty : bits(3) = gqr[2 .. 0];
  let sc : bits(6) = gqr[13 .. 8];
  let x0 : bits(64) = rFPR(FRS);
  let x1 : bits(64) = rPS1(FRS);
  let nan : bool = ty != 0b000 & (FpIsNaN(x0) | (W == 0b0 & FpIsNaN(x1)));
  if ty == 0b001 | ty == 0b010 | ty == 0b011 | nan then FpUnknown();
  let size : bits(64) = if ty == 0b000 then 0x0000000000000004 else if ty == 0b100 | ty == 0b110 then 0x0000000000000001 else 0x0000000000000002;
  PsStoreOne(ty, sc, ea, x0);
  if W == 0b0 then PsStoreOne(ty, sc, EA(add_bits(ea, size)), x1);
  if update then wGPR(RA, ea)
}

union clause ast = PsqL : (bits(5), bits(5), bits(1), bits(3), bits(12), bool)
function clause decode (0b111000 @ FRT : bits(5) @ RA : bits(5) @ W : bits(1) @ I : bits(3) @ D : bits(12)) = Some(PsqL(FRT, RA, W, I, D, false))
function clause decode (0b111001 @ FRT : bits(5) @ RA : bits(5) @ W : bits(1) @ I : bits(3) @ D : bits(12)) = Some(PsqL(FRT, RA, W, I, D, true))
function clause execute (PsqL(FRT, RA, W, I, D, update)) = {
  let b : bits(64) = if RA == 0b00000 & not_bool(update) then zeros(64) else rGPR(RA);
  PsqLoad(FRT, RA, EA(add_bits(b, EXTS(D))), W, I, update)
}

union clause ast = PsqSt : (bits(5), bits(5), bits(1), bits(3), bits(12), bool)
function clause decode (0b111100 @ FRS : bits(5) @ RA : bits(5) @ W : bits(1) @ I : bits(3) @ D : bits(12)) = Some(PsqSt(FRS, RA, W, I, D, false))
function clause decode (0b111101 @ FRS : bits(5) @ RA : bits(5) @ W : bits(1) @ I : bits(3) @ D : bits(12)) = Some(PsqSt(FRS, RA, W, I, D, true))
function clause execute (PsqSt(FRS, RA, W, I, D, update)) = {
  let b : bits(64) = if RA == 0b00000 & not_bool(update) then zeros(64) else rGPR(RA);
  PsqStore(FRS, RA, EA(add_bits(b, EXTS(D))), W, I, update)
}

union clause ast = PsqLx : (bits(5), bits(5), bits(5), bits(1), bits(3), bool)
function clause decode (0b000100 @ FRT : bits(5) @ RA : bits(5) @ RB : bits(5) @ W : bits(1) @ I : bits(3) @ 0b000110 @ _ : bits(1)) = Some(PsqLx(FRT, RA, RB, W, I, false))
function clause decode (0b000100 @ FRT : bits(5) @ RA : bits(5) @ RB : bits(5) @ W : bits(1) @ I : bits(3) @ 0b100110 @ _ : bits(1)) = Some(PsqLx(FRT, RA, RB, W, I, true))
function clause execute (PsqLx(FRT, RA, RB, W, I, update)) = {
  let b : bits(64) = if RA == 0b00000 & not_bool(update) then zeros(64) else rGPR(RA);
  PsqLoad(FRT, RA, EA(add_bits(b, rGPR(RB))), W, I, update)
}

union clause ast = PsqStx : (bits(5), bits(5), bits(5), bits(1), bits(3), bool)
function clause decode (0b000100 @ FRS : bits(5) @ RA : bits(5) @ RB : bits(5) @ W : bits(1) @ I : bits(3) @ 0b000111 @ _ : bits(1)) = Some(PsqStx(FRS, RA, RB, W, I, false))
function clause decode (0b000100 @ FRS : bits(5) @ RA : bits(5) @ RB : bits(5) @ W : bits(1) @ I : bits(3) @ 0b100111 @ _ : bits(1)) = Some(PsqStx(FRS, RA, RB, W, I, true))
function clause execute (PsqStx(FRS, RA, RB, W, I, update)) = {
  let b : bits(64) = if RA == 0b00000 & not_bool(update) then zeros(64) else rGPR(RA);
  PsqStore(FRS, RA, EA(add_bits(b, rGPR(RB))), W, I, update)
}
