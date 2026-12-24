/** The Allegrex FPU (COP1, single precision): an overlay of our own, loaded
 * after gen/allegrex.sail. sail-cheri-mips has no FPU.
 *
 * Copyright (c) relift contributors, MIT. Facts only: the encodings are
 * those pspdev's binutils assembles for -march=allegrex (the MIPS II
 * single-precision set: no double, no 64-bit moves, no round.l/trunc.l, no
 * movf/movt, no recip or madd forms), and the results are the ones the
 * console records in pspautotests' cpu/fpu expected files (numbers only;
 * nothing of that suite is copied).
 *
 * The arithmetic is IEEE single precision through the cut `MIPS_Fp` (the
 * IR's round-to-nearest-even operations, the same layer the VR4300 uses),
 * and this file models where the Allegrex differs or where the IR is
 * narrower than the FPU:
 *   - FCR31 bits 1..0 pick the rounding mode of ADD, SUB, MUL, DIV, SQRT,
 *     CVT.S.W and CVT.W.S; the IR rounds to nearest, so the sign of the
 *     rounding error (the residual, which is exact in single or double
 *     precision) says when the neighbour in the mode's direction is the
 *     result;
 *   - FCR31.FS (bit 24) flushes a computed result that is nonzero and below
 *     the smallest normal number (judged after rounding) to zero of its
 *     sign, whatever the mode; denormal operands are used as they are, and
 *     an addition or subtraction with a zero operand hands the other one
 *     through untouched (cpu/fpu/denormal, FS=1);
 *   - any NaN operand gives that operand (the first one) with the quiet bit
 *     set; a NaN made from scratch (0/0, inf - inf, 0 * inf, inf / inf,
 *     sqrt of a negative) is 0x7FC00000; both raise the invalid cause;
 *   - ROUND.W.S, TRUNC.W.S, CEIL.W.S and FLOOR.W.S have their mode, CVT.W.S
 *     follows FCR31; a NaN or an out of range value gives 0x7FFFFFFF or
 *     0x80000000 by sign, +inf is 0x7FFFFFFF;
 *   - the cause bits (16..12: V, Z, O, U, I) are those of the operation
 *     alone, the flags (6..2) collect them, and an enabled cause (11..7)
 *     raises the FPE exception before the result and FCR31 are written;
 *   - FCR0 reads 0x00003351 and ignores writes, the other control registers
 *     read 0, FCR31 keeps bits 17..0, 23 and 24 of a write.
 */

val rFPR : bits(5) -> bits(64)
val wFPR : (bits(5), bits(64)) -> unit
val MIPS_Cop1Usable : unit -> unit
val MIPS_Fp : (bits(6), bits(5), bits(64), bits(64)) -> bits(64)

register FCR31 : bits(32)

val fget : bits(5) -> bits(32)
function fget (n) = rFPR(n)[31 .. 0]

val fset : (bits(5), bits(32)) -> unit
function fset (n, v) = wFPR(n, zero_extend(v))

/** ---- the IR operations: a single precision operation, widening to and
   narrowing from double precision (exact products and residuals) */
val fq : (bits(6), bits(5), bits(32), bits(32)) -> bits(32)
function fq (op, fmt, a, b) = MIPS_Fp(op, fmt, zero_extend(a), zero_extend(b))[31 .. 0]

val fw : bits(32) -> bits(64)
function fw (a) = MIPS_Fp(0b100001, 0b10000, zero_extend(a), 0x0000000000000000)

val fd2 : (bits(6), bits(64), bits(64)) -> bits(64)
function fd2 (op, a, b) = MIPS_Fp(op, 0b10001, a, b)

/** ---- classes */
val fp_nan : bits(32) -> bool
function fp_nan (x) = (x[30 .. 23] == 0xFF) & (x[22 .. 0] != sail_zeros(23))

val fp_snan : bits(32) -> bool
function fp_snan (x) = fp_nan(x) & (x[22] == bitzero)

val fp_inf : bits(32) -> bool
function fp_inf (x) = (x[30 .. 23] == 0xFF) & (x[22 .. 0] == sail_zeros(23))

val fp_zero : bits(32) -> bool
function fp_zero (x) = x[30 .. 0] == sail_zeros(31)

/** ---- the neighbour of the nearest result in the rounding mode's
   direction: rm 0 nearest, 1 toward zero, 2 up, 3 down; tgt and tlt say
   that the exact result is above or below r */
val fp_dir : (bits(2), bits(32), bool, bool) -> bits(32)
function fp_dir (rm, r, tgt, tlt) = {
  let neg = r[31] == bitone;
  let up = r + 0x00000001;
  let dn = r - 0x00000001;
  if rm == 0b00 then r
  else if rm == 0b01 then (if neg then (if tgt then dn else r) else (if tlt then dn else r))
  else if rm == 0b10 then (if tgt then (if neg then dn else up) else r)
  else (if tlt then (if neg then up else dn) else r)
}

/** ---- ADD.S, SUB.S, MUL.S, DIV.S and SQRT.S: exceptions (V Z O U I) @
   result, from the operation, FCR31 and the operands (b is 0 for SQRT) */
val fp_calc : (bits(6), bits(32), bits(32), bits(32)) -> bits(37)
function fp_calc (op, fcr, a, b) = {
  let rm = fcr[1 .. 0];
  let fs = fcr[24] == bitone;
  let addop = (op == 0b000000) | (op == 0b000001);
  let b2 : bits(32) = if op == 0b000001 then b ^ 0x80000000 else b;
  let nan_a = fp_nan(a);
  let nan_b = fp_nan(b) & (op != 0b000100);
  let nan_any = nan_a | nan_b;
  let inf_a = fp_inf(a);
  let inf_b = fp_inf(b);
  let zero_a = fp_zero(a);
  let zero_b = fp_zero(b);
  let invalid =
    if addop then inf_a & inf_b & (a[31] != b2[31])
    else if op == 0b000010 then (inf_a & zero_b) | (zero_a & inf_b)
    else if op == 0b000011 then (zero_a & zero_b) | (inf_a & inf_b)
    else (a[31] == bitone) & (~(zero_a));
  let divzero = (op == 0b000011) & zero_b & (~(zero_a)) & (~(inf_a));
  let finite = (~(inf_a)) & (~(inf_b)) & (~(nan_any));
  let r0 = fq(op, 0b10000, a, b);
  let ovf = fp_inf(r0) & finite & (~(divzero));
  let exact_case = nan_any | invalid | divzero | (~(finite));
  let (nz, neg) : (bool, bool) =
    if addop then {
      let bv = fq(0b000001, 0b10000, r0, a);
      let e1 = fq(0b000001, 0b10000, r0, bv);
      let e2 = fq(0b000001, 0b10000, a, e1);
      let e3 = fq(0b000001, 0b10000, b2, bv);
      let err = fq(0b000000, 0b10000, e2, e3);
      (err[30 .. 0] != sail_zeros(31), err[31] == bitone)
    } else if op == 0b000010 then {
      let p = fd2(0b000010, fw(a), fw(b));
      let err = fd2(0b000001, p, fw(r0));
      (err[62 .. 0] != sail_zeros(63), err[63] == bitone)
    } else if op == 0b000011 then {
      let m = fd2(0b000010, fw(r0), fw(b));
      let err = fd2(0b000001, fw(a), m);
      (err[62 .. 0] != sail_zeros(63), (err[63] == bitone) != (b[31] == bitone))
    } else {
      let m = fd2(0b000010, fw(r0), fw(r0));
      let err = fd2(0b000001, fw(a), m);
      (err[62 .. 0] != sail_zeros(63), err[63] == bitone)
    };
  let tgt0 = nz & (~(neg));
  let tlt0 = nz & neg;
  let tgt = if exact_case then false else if ovf then r0[31] == bitone else tgt0;
  let tlt = if exact_case then false else if ovf then r0[31] == bitzero else tlt0;
  let inexact = tgt | tlt;
  let mag = r0 & 0x7FFFFFFF;
  let magless = if r0[31] == bitone then tgt else tlt;
  let exactzero = (mag == 0x00000000) & (~(inexact)) & (~(exact_case));
  let passthru = addop & (zero_a | zero_b);
  let tiny = (~(exact_case)) & (~(exactzero)) & (~(passthru)) & ((mag <_u 0x00800000) | ((mag == 0x00800000) & magless));
  let flush = fs & tiny;
  let zsign : bits(32) = if rm == 0b11 then (a | b2) & 0x80000000 else (a & b2) & 0x80000000;
  let nanres : bits(32) = if nan_a then a | 0x00400000 else b | 0x00400000;
  let near : bits(32) = if exactzero & addop then zsign else fp_dir(rm, r0, tgt, tlt);
  let res : bits(32) =
    if nan_any then nanres
    else if invalid then 0x7FC00000
    else if flush then r0 & 0x80000000
    else near;
  let v = nan_any | invalid;
  let ex_o = ovf;
  let ex_u = tiny & (inexact | fs);
  let ex_i = inexact | ovf | flush;
  let exc : bits(5) =
    (if v then 0b10000 else 0b00000) | (if divzero then 0b01000 else 0b00000) | (if ex_o then 0b00100 else 0b00000) | (if ex_u then 0b00010 else 0b00000) | (if ex_i then 0b00001 else 0b00000);
  exc @ res
}

/** ---- FCR31 after an operation: the cause bits are the operation's, the
   flags collect them; an enabled cause raises FPE before anything is
   written */
val fp_fcr : (bits(32), bits(5)) -> bits(32)
function fp_fcr (fcr, exc) = {
  let e : bits(32) = zero_extend(exc);
  (fcr & 0xFFFE0FFF) | sail_shiftleft(e, 12) | sail_shiftleft(e, 2)
}

val fp_done : (bits(5), bits(32), bits(5), bits(32)) -> unit
function fp_done (fd, fcr, exc, res) = {
  if (exc & fcr[11 .. 7]) != 0b00000 then SignalException(FPE);
  FCR31 = fp_fcr(fcr, exc);
  fset(fd, res)
}

/** ---- word conversions: m is the rounding direction (ROUND, TRUNC, CEIL
   and FLOOR their own, CVT.W.S FCR31's); the IR gives it, NaN and out of range operands are the saturated values. */
val fp_to_w : (bits(32), bits(2), bits(6)) -> bits(37)
function fp_to_w (a, rm, op) = {
  let m : bits(2) = if op == 0b100100 then rm else op[1 .. 0];
  let w0 : bits(32) =
    if m == 0b00 then fq(0b001100, 0b10000, a, 0x00000000)
    else if m == 0b01 then fq(0b001101, 0b10000, a, 0x00000000)
    else if m == 0b10 then fq(0b001110, 0b10000, a, 0x00000000)
    else fq(0b001111, 0b10000, a, 0x00000000);
  let nan = fp_nan(a);
  let big = (a[30 .. 23] >=_u 0x9E) & (a != 0xCF000000);
  let w : bits(32) = if nan then 0x7FFFFFFF else w0;
  let back = fq(0b100000, 0b10100, w, 0x00000000);
  let same = (back == a) | (fp_zero(back) & fp_zero(a));
  let inexact = (~(nan)) & (~(big)) & (~(same));
  let v = nan | big;
  let exc : bits(5) = (if v then 0b10000 else 0b00000) | (if inexact then 0b00001 else 0b00000);
  exc @ w
}

/** CVT.S.W: the nearest result and the exact value's side of it */
val fp_from_w : (bits(32), bits(2)) -> bits(37)
function fp_from_w (x, rm) = {
  let r0 = fq(0b100000, 0b10100, x, 0x00000000);
  let neg = x[31] == bitone;
  let sx : bits(64) = sign_extend(x);
  let ax : bits(64) = if neg then sail_zeros(64) - sx else sx;
  let e = r0[30 .. 23];
  let fm : bits(64) = zero_extend(0b1 @ r0[22 .. 0]);
  let v : bits(64) =
    if e == 0x00 then sail_zeros(64)
    else if e >=_u 0x96 then sail_shiftleft(fm, unsigned(e) - 150)
    else sail_shiftright(fm, 150 - unsigned(e));
  let tgt = if neg then ax <_u v else v <_u ax;
  let tlt = if neg then v <_u ax else ax <_u v;
  let res = fp_dir(rm, r0, tgt, tlt);
  let exc : bits(5) = if tgt | tlt then 0b00001 else 0b00000;
  exc @ res
}

/** ---- C.cond.S: cond[3] signalling, [2] less, [1] equal, [0] unordered */
val fp_key : bits(32) -> bits(33)
function fp_key (x) = {
  let m : bits(33) = zero_extend(x[30 .. 0]);
  if x[31] == bitone then sail_zeros(33) - m else m
}

val fp_cmp : (bits(4), bits(32), bits(32)) -> bits(2)
function fp_cmp (cond, a, b) = {
  let un = fp_nan(a) | fp_nan(b);
  let ka = fp_key(a);
  let kb = fp_key(b);
  let lt = ka <_s kb;
  let eq = ka == kb;
  let c = if un then cond[0] == bitone else ((cond[2] == bitone) & lt) | ((cond[1] == bitone) & eq);
  let v = un & ((cond[3] == bitone) | fp_snan(a) | fp_snan(b));
  (if v then 0b1 else 0b0) @ (if c then 0b1 else 0b0)
}

/** ---- MFC1, CFC1, MTC1 and CTC1 */
union clause ast = AL_COP1_Move : (bits(5), regno, regno)
function clause decode (0b010001 @ 0b00000 @ rt : regno @ fs : regno @ 0b00000000000) = Some(AL_COP1_Move(0b00000, rt, fs))
function clause decode (0b010001 @ 0b00010 @ rt : regno @ fs : regno @ 0b00000000000) = Some(AL_COP1_Move(0b00010, rt, fs))
function clause decode (0b010001 @ 0b00100 @ rt : regno @ fs : regno @ 0b00000000000) = Some(AL_COP1_Move(0b00100, rt, fs))
function clause decode (0b010001 @ 0b00110 @ rt : regno @ fs : regno @ 0b00000000000) = Some(AL_COP1_Move(0b00110, rt, fs))
function clause execute (AL_COP1_Move(op, rt, fs)) = {
  MIPS_Cop1Usable();
  match op {
    0b00000 => wGPR(rt) = sign_extend(fget(fs)),
    0b00010 => wGPR(rt) = sign_extend(if fs == 0b11111 then FCR31 else if fs == 0b00000 then 0x00003351 else 0x00000000),
    0b00100 => fset(fs, rGPR(rt)[31 .. 0]),
    _ => if fs == 0b11111 then {
      let v = rGPR(rt)[31 .. 0] & 0x0183FFFF;
      FCR31 = v;
      if (v[17] == bitone) | ((v[16 .. 12] & v[11 .. 7]) != 0b00000) then SignalException(FPE)
    }
  }
}

/** ---- BC1F, BC1T, BC1FL and BC1TL */
union clause ast = AL_COP1_BC : (bit, bool, imm16)
function clause decode (0b010001 @ 0b01000 @ 0b00000 @ imm : imm16) = Some(AL_COP1_BC(bitzero, false, imm))
function clause decode (0b010001 @ 0b01000 @ 0b00001 @ imm : imm16) = Some(AL_COP1_BC(bitone, false, imm))
function clause decode (0b010001 @ 0b01000 @ 0b00010 @ imm : imm16) = Some(AL_COP1_BC(bitzero, true, imm))
function clause decode (0b010001 @ 0b01000 @ 0b00011 @ imm : imm16) = Some(AL_COP1_BC(bitone, true, imm))
function clause execute (AL_COP1_BC(tf, likely, imm)) = {
  MIPS_Cop1Usable();
  if (InBranchDelay) then SignalException(ResI);
  if (FCR31[23] == tf) then {
    let offset : bits(64) = (sign_extend(imm @ 0b00) + 4) in
    execute_branch(PC + offset)
  } else {
    if (likely) then NextPC = PC + 8 else NextInBranchDelay = 0b1
  }
}

/** ---- LWC1 and SWC1 */
union clause ast = AL_COP1_Mem : (bool, regno, regno, imm16)
function clause decode (0b110001 @ base : regno @ ft : regno @ imm : imm16) = Some(AL_COP1_Mem(false, base, ft, imm))
function clause decode (0b111001 @ base : regno @ ft : regno @ imm : imm16) = Some(AL_COP1_Mem(true, base, ft, imm))
function clause execute (AL_COP1_Mem(store, base, ft, imm)) = {
  MIPS_Cop1Usable();
  let va : bits(64) = rGPR(base) + sign_extend(imm);
  if va[1 .. 0] != 0b00 then
    SignalExceptionBadAddr(if store then AdES else AdEL, va)
  else if store then {
    let pa = TLBTranslate(va, StoreData);
    MEMw_wrapper(pa, 4, fget(ft))
  } else {
    let pa = TLBTranslate(va, LoadData);
    fset(ft, MEMr_wrapper(pa, 4))
  }
}

/** ---- the arithmetic of format S: (funct, ft, fs, fd); a field an
   instruction does not use is ignored */
union clause ast = AL_COP1_S : (bits(6), regno, regno, regno)
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b000000) = Some(AL_COP1_S(0b000000, ft, fs, fd))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b000001) = Some(AL_COP1_S(0b000001, ft, fs, fd))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b000010) = Some(AL_COP1_S(0b000010, ft, fs, fd))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b000011) = Some(AL_COP1_S(0b000011, ft, fs, fd))
function clause decode (0b010001 @ 0b10000 @ 0b00000 @ fs : regno @ fd : regno @ 0b000100) = Some(AL_COP1_S(0b000100, 0b00000, fs, fd))
function clause decode (0b010001 @ 0b10000 @ 0b00000 @ fs : regno @ fd : regno @ 0b000101) = Some(AL_COP1_S(0b000101, 0b00000, fs, fd))
function clause decode (0b010001 @ 0b10000 @ 0b00000 @ fs : regno @ fd : regno @ 0b000110) = Some(AL_COP1_S(0b000110, 0b00000, fs, fd))
function clause decode (0b010001 @ 0b10000 @ 0b00000 @ fs : regno @ fd : regno @ 0b000111) = Some(AL_COP1_S(0b000111, 0b00000, fs, fd))
function clause decode (0b010001 @ 0b10000 @ 0b00000 @ fs : regno @ fd : regno @ 0b001100) = Some(AL_COP1_S(0b001100, 0b00000, fs, fd))
function clause decode (0b010001 @ 0b10000 @ 0b00000 @ fs : regno @ fd : regno @ 0b001101) = Some(AL_COP1_S(0b001101, 0b00000, fs, fd))
function clause decode (0b010001 @ 0b10000 @ 0b00000 @ fs : regno @ fd : regno @ 0b001110) = Some(AL_COP1_S(0b001110, 0b00000, fs, fd))
function clause decode (0b010001 @ 0b10000 @ 0b00000 @ fs : regno @ fd : regno @ 0b001111) = Some(AL_COP1_S(0b001111, 0b00000, fs, fd))
function clause decode (0b010001 @ 0b10000 @ 0b00000 @ fs : regno @ fd : regno @ 0b100100) = Some(AL_COP1_S(0b100100, 0b00000, fs, fd))
function clause execute (AL_COP1_S(funct, ft, fs, fd)) = {
  MIPS_Cop1Usable();
  let fcr = FCR31;
  let a = fget(fs);
  match funct {
    0b000110 => fset(fd, a),
    0b000101 => {
      let exc : bits(5) = if fp_nan(a) then 0b10000 else 0b00000;
      fp_done(fd, fcr, exc, a & 0x7FFFFFFF)
    },
    0b000111 => {
      let exc : bits(5) = if fp_nan(a) then 0b10000 else 0b00000;
      fp_done(fd, fcr, exc, a ^ 0x80000000)
    },
    0b001100 => {
      let r = fp_to_w(a, fcr[1 .. 0], funct);
      fp_done(fd, fcr, r[36 .. 32], r[31 .. 0])
    },
    0b001101 => {
      let r = fp_to_w(a, fcr[1 .. 0], funct);
      fp_done(fd, fcr, r[36 .. 32], r[31 .. 0])
    },
    0b001110 => {
      let r = fp_to_w(a, fcr[1 .. 0], funct);
      fp_done(fd, fcr, r[36 .. 32], r[31 .. 0])
    },
    0b001111 => {
      let r = fp_to_w(a, fcr[1 .. 0], funct);
      fp_done(fd, fcr, r[36 .. 32], r[31 .. 0])
    },
    0b100100 => {
      let r = fp_to_w(a, fcr[1 .. 0], funct);
      fp_done(fd, fcr, r[36 .. 32], r[31 .. 0])
    },
    0b000100 => {
      let r = fp_calc(funct, fcr, a, 0x00000000);
      fp_done(fd, fcr, r[36 .. 32], r[31 .. 0])
    },
    _ => {
      let r = fp_calc(funct, fcr, a, fget(ft));
      fp_done(fd, fcr, r[36 .. 32], r[31 .. 0])
    }
  }
}

/** ---- CVT.S.W */
union clause ast = AL_COP1_W : (regno, regno)
function clause decode (0b010001 @ 0b10100 @ 0b00000 @ fs : regno @ fd : regno @ 0b100000) = Some(AL_COP1_W(fs, fd))
function clause execute (AL_COP1_W(fs, fd)) = {
  MIPS_Cop1Usable();
  let fcr = FCR31;
  let r = fp_from_w(fget(fs), fcr[1 .. 0]);
  fp_done(fd, fcr, r[36 .. 32], r[31 .. 0])
}

/** ---- C.cond.S */
union clause ast = AL_COP1_C : (bits(4), regno, regno)
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ 0b00000 @ 0b11 @ 0b0000) = Some(AL_COP1_C(0b0000, ft, fs))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ 0b00000 @ 0b11 @ 0b0001) = Some(AL_COP1_C(0b0001, ft, fs))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ 0b00000 @ 0b11 @ 0b0010) = Some(AL_COP1_C(0b0010, ft, fs))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ 0b00000 @ 0b11 @ 0b0011) = Some(AL_COP1_C(0b0011, ft, fs))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ 0b00000 @ 0b11 @ 0b0100) = Some(AL_COP1_C(0b0100, ft, fs))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ 0b00000 @ 0b11 @ 0b0101) = Some(AL_COP1_C(0b0101, ft, fs))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ 0b00000 @ 0b11 @ 0b0110) = Some(AL_COP1_C(0b0110, ft, fs))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ 0b00000 @ 0b11 @ 0b0111) = Some(AL_COP1_C(0b0111, ft, fs))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ 0b00000 @ 0b11 @ 0b1000) = Some(AL_COP1_C(0b1000, ft, fs))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ 0b00000 @ 0b11 @ 0b1001) = Some(AL_COP1_C(0b1001, ft, fs))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ 0b00000 @ 0b11 @ 0b1010) = Some(AL_COP1_C(0b1010, ft, fs))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ 0b00000 @ 0b11 @ 0b1011) = Some(AL_COP1_C(0b1011, ft, fs))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ 0b00000 @ 0b11 @ 0b1100) = Some(AL_COP1_C(0b1100, ft, fs))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ 0b00000 @ 0b11 @ 0b1101) = Some(AL_COP1_C(0b1101, ft, fs))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ 0b00000 @ 0b11 @ 0b1110) = Some(AL_COP1_C(0b1110, ft, fs))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ 0b00000 @ 0b11 @ 0b1111) = Some(AL_COP1_C(0b1111, ft, fs))
function clause execute (AL_COP1_C(cond, ft, fs)) = {
  MIPS_Cop1Usable();
  let fcr = FCR31;
  let r = fp_cmp(cond, fget(fs), fget(ft));
  let exc : bits(5) = if r[1] == bitone then 0b10000 else 0b00000;
  if (exc & fcr[11 .. 7]) != 0b00000 then SignalException(FPE);
  let nf = fp_fcr(fcr, exc) & 0xFF7FFFFF;
  let c : bits(32) = if r[0] == bitone then 0x00800000 else 0x00000000;
  FCR31 = nf | c
}
