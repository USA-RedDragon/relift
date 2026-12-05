/* The VMX floating-point instructions of Xenon: relift's own model, written
from the Vector Facility of the Power ISA (version 3.1, chapter 6: the
floating-point overview and exceptions in 6.6, the instruction RTL and the
bfp32 functions) and checked against Xenia's vector tests and QEMU.

Each word element is a single. Arithmetic rounds to nearest in the FP
core (`FpCore`, single precision); the multiply-adds round the product
first (see `VFArith`).
VSCR NJ (non-Java mode) takes a denormal operand as a zero of its sign and
gives a zero of the intermediate result's sign for a result tiny before
rounding (the core's NI). NaNs: the first NaN of vA, vB and vC (by field),
quieted; an invalid operation gives 0x7FC00000. No exception bits are
set; only the conversions to integers set SAT.

The estimates (`vrefp`, `vrsqrtefp`, `vlogefp`, `vexptefp`) are the Cell
PPE's (the core design Xenon shares; tables from RPCS3), not checked on a
Xenon. The Cell's graphics rounding mode (HID1) is not modeled. */

/* VSCR NJ. */
val VNJ : unit -> bool
function VNJ() = {
  let v : bits(32) = VSCR;
  v[16] == bitone
}

/* The single `w` as a double; under NJ a denormal is a zero of its sign. */
val VIn : (bits(32), bool) -> bits(64)
function VIn(w, nj) =
  if nj & w[30 .. 23] == 0x00 then FpDouble(w[31 .. 31] @ zeros(31)) else FpDouble(w)

/* The FP core control: single precision, round to nearest, NI = NJ. */
val VCtl : bool -> bits(7)
function VCtl(nj) = 0b0 @ Bit(nj) @ 0b00100

val VQNaN : bits(64)
let VQNaN : bits(64) = 0x7FF8000000000000

/* `x + y` of two doubles holding singles, or a NaN operand's quieted
   NaN: the sum of a VMX add. */
val VFAdd : (bits(64), bits(64), bool) -> bits(64)
function VFAdd(x, y, nj) = {
  let core : bits(69) = FpCore(0x0, x, y, zeros(64), VCtl(nj));
  if FpIsNaN(x) then FpQuiet(x)
  else if FpIsNaN(y) then FpQuiet(y)
  else if FpIsInf(x) & FpIsInf(y) & x[63] != y[63] then VQNaN
  else if FpIsInf(x) then x
  else if FpIsInf(y) then y
  else core[63 .. 0]
}

/* `x × y` of two doubles holding singles, rounded to single. */
val VFMul : (bits(64), bits(64), bool) -> bits(64)
function VFMul(x, y, nj) = {
  let core : bits(69) = FpCore(0x2, x, zeros(64), y, VCtl(nj));
  if FpIsNaN(x) then FpQuiet(x)
  else if FpIsNaN(y) then FpQuiet(y)
  else if (FpIsInf(x) & FpIsZero(y)) | (FpIsZero(x) & FpIsInf(y)) then VQNaN
  else if FpIsInf(x) | FpIsInf(y) then xor_vec(x[63 .. 63], y[63 .. 63]) @ 0x7FF0000000000000[62 .. 0]
  else core[63 .. 0]
}

/* One element of an arithmetic instruction. op: 0 add, 1 subtract, 2
   multiply-add (a × c + b), 3 negative multiply-subtract (-(a × c - b)).
   The multiply-adds round the product to single before the addition:
   Xenia's corpus (`instr_vmaddfp.s`, test 1) expects that result, and
   Xenia keeps its fused path off so its tests pass; the ISA and the Cell
   PPE (RPCS3) round once. Not checked on a Xenon. */
val VFArith : (bits(2), bits(32), bits(32), bits(32), bool) -> bits(32)
function VFArith(op, wa, wb, wc, nj) = {
  let a : bits(64) = VIn(wa, nj);
  let b : bits(64) = VIn(wb, nj);
  let c : bits(64) = VIn(wc, nj);
  let fused : bool = op == 0b10 | op == 0b11;
  let bs : bits(64) = if op == 0b01 | op == 0b11 then FpNeg(b) else b;
  let r : bits(64) =
    if not_bool(fused) then VFAdd(a, if FpIsNaN(b) then b else bs, nj)
    else if FpIsNaN(a) then FpQuiet(a)
    else if FpIsNaN(b) then FpQuiet(b)
    else if FpIsNaN(c) then FpQuiet(c)
    else VFAdd(VFMul(a, c, nj), bs, nj);
  let n : bits(64) = if op == 0b11 & not_bool(FpIsNaN(r)) then FpNeg(r) else r;
  FpSingle(n)
}

/* One element of vmaxfp (or vminfp). */
val VFMax : (bits(32), bits(32), bool, bool) -> bits(32)
function VFMax(wa, wb, max, nj) = {
  let a : bits(64) = VIn(wa, nj);
  let b : bits(64) = VIn(wb, nj);
  let cmp : bits(4) = FpCmp(a, b);
  let r : bits(64) =
    if FpIsNaN(a) then FpQuiet(a)
    else if FpIsNaN(b) then FpQuiet(b)
    else if cmp == 0b0010 then {
      let s : bits(1) = if max then and_vec(a[63 .. 63], b[63 .. 63]) else or_vec(a[63 .. 63], b[63 .. 63]);
      s @ a[62 .. 0]
    }
    else if (cmp == 0b0100) == max then a
    else b;
  FpSingle(r)
}

/* One element of a vrfi instruction in rounding mode `rn`. */
val VFRound : (bits(32), bits(2), bool) -> bits(32)
function VFRound(w, rn, nj) = {
  let x : bits(64) = VIn(w, nj);
  let core : bits(69) = FpCore(0xE, zeros(64), x, zeros(64), 0b00000 @ rn);
  if FpIsNaN(x) then FpSingle(FpQuiet(x))
  else if FpIsInf(x) | FpIsZero(x) then FpSingle(x)
  else FpSingle(core[63 .. 0])
}

/* One element of an estimate (FP core `VEST`, kind `k`). */
val VFEst : (bits(32), bits(2), bool) -> bits(32)
function VFEst(w, k, nj) = {
  let core : bits(69) = FpCore(0xD, zero_extend(k, 64), zero_extend(w, 64), zeros(64), VCtl(nj));
  core[31 .. 0]
}

/* vcfsx and vcfux: the integer word `w` (signed or not) as a single,
   rounded to nearest, times 2^-UIM. */
val VFFromInt : (bits(32), bits(5), bool) -> bits(32)
function VFFromInt(w, uim, signed) = {
  let i : bits(64) = if signed then sign_extend(w, 64) else zero_extend(w, 64);
  let core : bits(69) = FpCore(0xA, zeros(64), i, zeros(64), 0b0000100);
  let d : bits(64) = core[63 .. 0];
  if FpIsZero(d) then zeros(32)
  else FpSingle(d[63 .. 63] @ sub_bits(d[62 .. 52], zero_extend(uim, 11)) @ d[51 .. 0])
}

/* vctsxs and vctuxs: si32_CONVERT_FROM_BFP32 and ui32_CONVERT_FROM_BFP32
   of the ISA: the result and whether it saturated. */
val VFToInt : (bits(32), bits(5), bool) -> (bits(32), bool)
function VFToInt(w, uim, signed) = {
  let sign : bits(1) = w[31 .. 31];
  let exp : bits(8) = w[30 .. 23];
  let frac : bits(23) = w[22 .. 0];
  let e : bits(16) = sub_bits(add_bits(zero_extend(exp, 16), zero_extend(uim, 16)), 0x007F);
  let big : bits(16) = if signed then 0x001E else 0x001F;
  let sat_hi : bits(32) = if signed then 0x7FFFFFFF else 0xFFFFFFFF;
  let sat_lo : bits(32) = if signed then 0x80000000 else 0x00000000;
  let sig : bits(64) = zero_extend(0b1 @ frac @ 0x00, 64);
  let mag : bits(32) = shift_bits_right(sig, zero_extend(sub_bits(0x001F, e), 64))[31 .. 0];
  if exp == 0xFF & frac != zeros(23) then (zeros(32), false)
  else if exp == 0xFF | e >_s big then (if sign == 0b1 then sat_lo else sat_hi, true)
  else if e <_s 0x0000 then (zeros(32), false)
  else if signed then (if sign == 0b1 then sub_bits(zeros(32), mag) else mag, false)
  else if sign == 0b1 then (zeros(32), true)
  else (mag, false)
}

/* One element of a compare: the 32-bit mask, or for vcmpbfp the bounds
   bits. op: 0 eq, 1 ge, 2 gt, 3 bounds. */
val VFCmp : (bits(32), bits(32), bits(2), bool) -> bits(32)
function VFCmp(wa, wb, op, nj) = {
  let a : bits(64) = VIn(wa, nj);
  let b : bits(64) = VIn(wb, nj);
  let c : bits(4) = FpCmp(a, b);
  let lt : bool = c == 0b1000;
  let gt : bool = c == 0b0100;
  let eq : bool = c == 0b0010;
  if op == 0b11 then {
    let d : bits(4) = FpCmp(a, FpNeg(b));
    let le : bool = lt | eq;
    let ge : bool = d == 0b0100 | d == 0b0010;
    Bit(not_bool(le)) @ Bit(not_bool(ge)) @ zeros(30)
  } else {
    let t : bool = if op == 0b00 then eq else if op == 0b01 then gt | eq else gt;
    if t then ones(32) else zeros(32)
  }
}

/* The word elements of a register, a function applied to each. */
val VW : (bits(128), int) -> bits(32)
function VW(v, i) = VEl(v, 32, i)[31 .. 0]

union clause ast = VFArithOp : (bits(5), bits(5), bits(5), bits(5), bits(2))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00000001010) = Some(VFArithOp(VD, VA, VB, 0b00000, 0b00))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00001001010) = Some(VFArithOp(VD, VA, VB, 0b00000, 0b01))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ VC : bits(5) @ 0b101110) = Some(VFArithOp(VD, VA, VB, VC, 0b10))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ VC : bits(5) @ 0b101111) = Some(VFArithOp(VD, VA, VB, VC, 0b11))
function clause execute (VFArithOp(VD, VA, VB, VC, op)) = {
  let a : bits(128) = rVR(VR5(VA));
  let b : bits(128) = rVR(VR5(VB));
  let c : bits(128) = rVR(VR5(VC));
  let nj : bool = VNJ();
  var r : bits(128) = zeros(128);
  foreach (i from 0 to 3) {
    r = VPut(r, 32, i, zero_extend(VFArith(op, VW(a, i), VW(b, i), VW(c, i), nj), 64))
  };
  wVR(VR5(VD), r)
}

union clause ast = VFMaxMin : (bits(5), bits(5), bits(5), bool)
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b10000001010) = Some(VFMaxMin(VD, VA, VB, true))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b10001001010) = Some(VFMaxMin(VD, VA, VB, false))
function clause execute (VFMaxMin(VD, VA, VB, max)) = {
  let a : bits(128) = rVR(VR5(VA));
  let b : bits(128) = rVR(VR5(VB));
  let nj : bool = VNJ();
  var r : bits(128) = zeros(128);
  foreach (i from 0 to 3) {
    r = VPut(r, 32, i, zero_extend(VFMax(VW(a, i), VW(b, i), max, nj), 64))
  };
  wVR(VR5(VD), r)
}

/* vrfin (rn 0), vrfiz (1), vrfip (2) and vrfim (3). */
union clause ast = VFRoundOp : (bits(5), bits(5), bits(2))
function clause decode (0b000100 @ VD : bits(5) @ 0b00000 @ VB : bits(5) @ 0b01000001010) = Some(VFRoundOp(VD, VB, 0b00))
function clause decode (0b000100 @ VD : bits(5) @ 0b00000 @ VB : bits(5) @ 0b01001001010) = Some(VFRoundOp(VD, VB, 0b01))
function clause decode (0b000100 @ VD : bits(5) @ 0b00000 @ VB : bits(5) @ 0b01010001010) = Some(VFRoundOp(VD, VB, 0b10))
function clause decode (0b000100 @ VD : bits(5) @ 0b00000 @ VB : bits(5) @ 0b01011001010) = Some(VFRoundOp(VD, VB, 0b11))
function clause execute (VFRoundOp(VD, VB, rn)) = {
  let b : bits(128) = rVR(VR5(VB));
  let nj : bool = VNJ();
  var r : bits(128) = zeros(128);
  foreach (i from 0 to 3) {
    r = VPut(r, 32, i, zero_extend(VFRound(VW(b, i), rn, nj), 64))
  };
  wVR(VR5(VD), r)
}

/* vrefp (0), vrsqrtefp (1), vlogefp (2) and vexptefp (3). */
union clause ast = VFEstOp : (bits(5), bits(5), bits(2))
function clause decode (0b000100 @ VD : bits(5) @ 0b00000 @ VB : bits(5) @ 0b00100001010) = Some(VFEstOp(VD, VB, 0b00))
function clause decode (0b000100 @ VD : bits(5) @ 0b00000 @ VB : bits(5) @ 0b00101001010) = Some(VFEstOp(VD, VB, 0b01))
function clause decode (0b000100 @ VD : bits(5) @ 0b00000 @ VB : bits(5) @ 0b00111001010) = Some(VFEstOp(VD, VB, 0b10))
function clause decode (0b000100 @ VD : bits(5) @ 0b00000 @ VB : bits(5) @ 0b00110001010) = Some(VFEstOp(VD, VB, 0b11))
function clause execute (VFEstOp(VD, VB, k)) = {
  let b : bits(128) = rVR(VR5(VB));
  let nj : bool = VNJ();
  var r : bits(128) = zeros(128);
  foreach (i from 0 to 3) {
    r = VPut(r, 32, i, zero_extend(VFEst(VW(b, i), k, nj), 64))
  };
  wVR(VR5(VD), r)
}

union clause ast = VFFromIntOp : (bits(5), bits(5), bits(5), bool)
function clause decode (0b000100 @ VD : bits(5) @ UIM : bits(5) @ VB : bits(5) @ 0b01101001010) = Some(VFFromIntOp(VD, UIM, VB, true))
function clause decode (0b000100 @ VD : bits(5) @ UIM : bits(5) @ VB : bits(5) @ 0b01100001010) = Some(VFFromIntOp(VD, UIM, VB, false))
function clause execute (VFFromIntOp(VD, UIM, VB, signed)) = {
  let b : bits(128) = rVR(VR5(VB));
  var r : bits(128) = zeros(128);
  foreach (i from 0 to 3) {
    r = VPut(r, 32, i, zero_extend(VFFromInt(VW(b, i), UIM, signed), 64))
  };
  wVR(VR5(VD), r)
}

union clause ast = VFToIntOp : (bits(5), bits(5), bits(5), bool)
function clause decode (0b000100 @ VD : bits(5) @ UIM : bits(5) @ VB : bits(5) @ 0b01111001010) = Some(VFToIntOp(VD, UIM, VB, true))
function clause decode (0b000100 @ VD : bits(5) @ UIM : bits(5) @ VB : bits(5) @ 0b01110001010) = Some(VFToIntOp(VD, UIM, VB, false))
function clause execute (VFToIntOp(VD, UIM, VB, signed)) = {
  let b : bits(128) = rVR(VR5(VB));
  var r : bits(128) = zeros(128);
  var sat : bool = false;
  foreach (i from 0 to 3) {
    let (x, s) = VFToInt(VW(b, i), UIM, signed);
    r = VPut(r, 32, i, zero_extend(x, 64));
    sat = sat | s
  };
  wVR(VR5(VD), r);
  VSat(sat)
}

union clause ast = VFCmpOp : (bits(5), bits(5), bits(5), bits(2), bits(1))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ Rc : bits(1) @ 0b0011000110) = Some(VFCmpOp(VD, VA, VB, 0b00, Rc))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ Rc : bits(1) @ 0b0111000110) = Some(VFCmpOp(VD, VA, VB, 0b01, Rc))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ Rc : bits(1) @ 0b1011000110) = Some(VFCmpOp(VD, VA, VB, 0b10, Rc))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ Rc : bits(1) @ 0b1111000110) = Some(VFCmpOp(VD, VA, VB, 0b11, Rc))
function clause execute (VFCmpOp(VD, VA, VB, op, Rc)) = {
  let a : bits(128) = rVR(VR5(VA));
  let b : bits(128) = rVR(VR5(VB));
  let nj : bool = VNJ();
  var r : bits(128) = zeros(128);
  foreach (i from 0 to 3) {
    r = VPut(r, 32, i, zero_extend(VFCmp(VW(a, i), VW(b, i), op, nj), 64))
  };
  wVR(VR5(VD), r);
  if Rc == 0b1 then {
    if op == 0b11 then wCRField(0b110, 0b00 @ Bit(r == zeros(128)) @ 0b0)
    else VCR6(r)
  }
}
