/* The R5900 FPU (COP1): a Sail model of our own, loaded after
 * gen/r5900.sail. sail-cheri-mips has no FPU, and the R5900's is not IEEE.
 *
 * Copyright (c) relift contributors, MIT. Written from the EE Core
 * Instruction Set Manual (formats, the flags each instruction updates,
 * FCR0 and FCR31). The circuits behind the last place of a result (the
 * adder's alignment, the multiplier's Booth tree with its dropped carry
 * bits, the divider's and the root's radix-2 SRT digit recurrences without
 * a final correction) are hardware facts taken from PCSX2's soft-float
 * work (PCSX2/pcsx2 pull request 12001, PS2Float.cpp, GPL-3.0: read for
 * the hardware behavior only, none of its code) and written again here.
 * Every result is checked against ps2autotests' hardware .expected files
 * (cpus/mips/tests/r5900_fpu.rs, .work/design/ps2-ee.md).
 *
 * The number format: sign, 8-bit exponent, 23-bit fraction, bias 127, as
 * IEEE single, but
 * - an exponent of 0 is zero whatever the fraction (denormals read as zero
 *   of their sign);
 * - an exponent of 255 is an ordinary number: there is no infinity and no
 *   NaN, and the largest magnitude is 0x7FFFFFFF (Fmax);
 * - a result too large is +-Fmax with O, too small +-0 with U;
 * - ADD, SUB and MUL truncate, DIV, SQRT and RSQRT take 25 SRT digits and
 *   drop the last one (which comes out as rounding in most cases but not
 *   all).
 *
 * The FPU registers are 32 bits: rFPR and wFPR (cut functions, 64 bits)
 * carry them in their low half. FACC is the accumulator of ADDA, MADD and
 * the rest. FCR31 holds C (bit 23), the cause flags I, D, O, U (17..14)
 * and the sticky flags SI, SD, SO, SU (6..3); bits 24 and 0 always read
 * 1, everything else 0. FCR0 reads 0x2E30.
 */

val rFPR : bits(5) -> bits(64)
val wFPR : (bits(5), bits(64)) -> unit
val MIPS_Cop1Usable : unit -> unit

register FCR31 : bits(32)
register FACC : bits(32)

val fget : bits(5) -> bits(32)
function fget (n) = rFPR(n)[31 .. 0]

val fset : (bits(5), bits(32)) -> unit
function fset (n, v) = wFPR(n, zero_extend(v))

/* ---- flags. A result travels as ovf @ unf @ value (bits(34)). */
val fp_ou : bits(34) -> unit
/* ADD, SUB, MUL and the accumulator forms: O and U follow the result, SO
   and SU collect them */
function fp_ou (r) = {
  let o : bits(32) = if r[33] == bitone then 0x00008010 else 0x00000000;
  let u : bits(32) = if r[32] == bitone then 0x00004008 else 0x00000000;
  FCR31 = (FCR31 & 0xFFFF3FFF) | o | u
}

/* ABS, NEG, MAX and MIN clear O and U */
val fp_clear_ou : unit -> unit
function fp_clear_ou () = FCR31 = FCR31 & 0xFFFF3FFF

/* DIV, SQRT and RSQRT: I and D (bits 1 and 0 of id) follow the result,
   SI and SD collect them */
val fp_id : bits(2) -> unit
function fp_id (id) = {
  let i : bits(32) = if id[1] == bitone then 0x00020040 else 0x00000000;
  let d : bits(32) = if id[0] == bitone then 0x00010020 else 0x00000000;
  FCR31 = (FCR31 & 0xFFFCFFFF) | i | d
}

val fp_exp : bits(32) -> bits(8)
function fp_exp (x) = x[30 .. 23]

val fp_zero : bits(32) -> bool
function fp_zero (x) = x[30 .. 23] == 0x00

/* the 24-bit mantissa with its hidden one */
val fp_man : bits(32) -> bits(24)
function fp_man (x) = 0b1 @ x[22 .. 0]

/* a result from its sign, its exponent (bits(10), signed, biased) and its
   24-bit mantissa: +-Fmax with O above 255, +-0 with U below 1 */
val fp_pack : (bit, bits(10), bits(24)) -> bits(34)
function fp_pack (s, e, m) =
  if 0b0011111111 <_s e then 0b10 @ s @ 0x7FFFFFFF[30 .. 0]
  else if e <_s 0b0000000001 then 0b01 @ s @ sail_zeros(31)
  else 0b00 @ s @ e[7 .. 0] @ m[22 .. 0]

/* ---- the adder: a + b */
val fp_add : (bits(32), bits(32)) -> bits(34)
function fp_add (a, b) =
  if fp_zero(a) & fp_zero(b) then
    /* -0 only when both are negative */
    0b00 @ ((a & b) & 0x80000000)
  else if fp_zero(a) then 0b00 @ b
  else if fp_zero(b) then 0b00 @ a
  else {
    /* x has the larger exponent (a on a tie) */
    let sw = fp_exp(a) <_u fp_exp(b);
    let x = if sw then b else a;
    let y0 = if sw then a else b;
    let d : bits(8) = fp_exp(x) - fp_exp(y0);
    if 0x18 <_u d then 0b00 @ x
    else {
      /* the smaller operand loses its fraction bits below the larger's
         last place but one */
      let y = if d == 0x00 then y0 else y0 & sail_shiftleft(0xFFFFFFFF, unsigned(d) - 1);
      /* two's complement mantissas with six bits below the last place */
      let mx : bits(34) = zero_extend(fp_man(x) @ 0b000000);
      let my : bits(34) = zero_extend(fp_man(y) @ 0b000000);
      let sx = if x[31] == bitone then sail_zeros(34) - mx else mx;
      let sy = if y[31] == bitone then sail_zeros(34) - my else my;
      /* the smaller one shifted right arithmetically (toward -inf) */
      let ty = if sy[33] == bitone then ~(sail_shiftright(~(sy), unsigned(d))) else sail_shiftright(sy, unsigned(d));
      let m = sx + ty;
      if m == sail_zeros(34) then 0b00 @ 0x00000000
      else {
        let s = m[33];
        let mag = if s == bitone then sail_zeros(34) - m else m;
        let lz = count_leading_zeros(mag);
        let n = sail_shiftleft(mag, lz);
        /* the magnitude's top bit is bit 29 when lz is 4 */
        let e : bits(10) = (zero_extend(fp_exp(x)) + 0b0000000100) - to_bits(10, lz);
        fp_pack(s, e, n[33 .. 10])
      }
    }
  }

/* A symbol summary is a nibble per column. Its low bit records the
 * distinguished member of a quartet, and its other bits count the
 * remaining members. The intervening space keeps sums column-local. */
val fp_ee_spread : bits(16) -> bits(64)
function fp_ee_spread (v) = {
    let word : bits(64) = zero_extend(v);
    let bytes : bits(64) = (word | sail_shiftleft(word, 24)) & 0x000000ff000000ff;
    let quads : bits(64) = (bytes | sail_shiftleft(bytes, 12)) & 0x000f000f000f000f;
    let pairs : bits(64) = (quads | sail_shiftleft(quads, 6)) & 0x0303030303030303;
    (pairs | sail_shiftleft(pairs, 3)) & 0x1111111111111111
}

/* A five-bit window contains the current signed digit and the sign
 * information for the preceding digit. The initial window is padded
 * on the right by three zeros. */
val fp_ee_weighted_digit : (bits(32), bits(5), bits(32)) -> bits(64)
function fp_ee_weighted_digit (x, window, weight) = {
    let magnitude : bits(32) = if window[3] != window[2] then x else if window[4] != window[3] then sail_shiftleft(x, 1) else 0x00000000;
    let encoded : bits(32) = if (window[4] == bitone) & (window[3 .. 2] != 0b11) then ~magnitude else magnitude;
    let deferred : bits(32) = if (window[2] == bitone) & (window[1 .. 0] != 0b11) then sail_shiftright(weight, 2) else 0x00000000;
    let residue : bits(32) = mult_bits(encoded, weight) + deferred;
    fp_ee_spread(residue[15 .. 0])
}

val fp_ee_symbols : (bits(32), bits(32), bits(32)) -> bits(64)
function fp_ee_symbols (x, history, unit_weight) = {
    var symbols : bits(64) = fp_ee_weighted_digit(x, history[4 .. 0], unit_weight);
    foreach (i from 1 to 3) {
        let suffix : bits(32) = sail_shiftright(history, 2 * i);
        let weight : bits(32) = sail_shiftleft(unit_weight, 2 * i);
        let member : bits(64) = fp_ee_weighted_digit(x, suffix[4 .. 0], weight);
        symbols = symbols + sail_shiftleft(member, 1)
    };
    symbols
}

/* Each quartet consumes its pending bit and supplies a parity
 * bit plus a new two-bit state. The count of the ordinary members is
 * at most three, so its high bit is the first outgoing state bit. */
val fp_ee_quartet : (bits(4), bits(1)) -> bits(3)
function fp_ee_quartet (symbol, pending) = {
    let ordinary : bits(4) = sail_shiftright(symbol, 1);
    let distinguished : bits(4) = 0b000 @ symbol[0 .. 0];
    let count : bits(4) = ordinary + distinguished + (0b000 @ pending);
    let rest : bits(2) = count[2 .. 1] - (0b0 @ symbol[2 .. 2]);
    count[0 .. 0] @ rest[0 .. 0] @ symbol[2 .. 2]
}

/* Advance the five-bit transducer, emitting one bit above the state. */
val fp_ee_column : (bits(5), bits(4), bits(4)) -> bits(6)
function fp_ee_column (state, lo, hi) = {
    let left : bits(3) = fp_ee_quartet(lo, state[0 .. 0]);
    let right : bits(3) = fp_ee_quartet(hi, state[2 .. 2]);
    let shared : bits(2) = (0b0 @ state[1 .. 1]) + (0b0 @ state[3 .. 3]) + (0b0 @ right[2 .. 2]);
    let emitted : bits(1) = shared[0 .. 0] ^ left[2 .. 2] ^ state[4 .. 4];
    emitted @ shared[1 .. 1] @ right[1 .. 0] @ left[1 .. 0]
}

val fp_ee_residue : (bits(15), bits(16)) -> bits(15)
function fp_ee_residue (u, v) = {
    let x : bits(32) = zero_extend(u);
    let history : bits(32) = sail_zeros(13) @ v @ 0b000;
    let low_group : bits(64) = fp_ee_symbols(x, history, 0x00000001);
    let high_group : bits(64) = fp_ee_symbols(x, sail_shiftright(history, 8), 0x00000100);
    var state : bits(5) = 0b00000;
    var emitted : bits(15) = sail_zeros(15);
    foreach (j from 0 to 14) {
        let lo : bits(64) = sail_shiftright(low_group, 4 * j);
        let hi : bits(64) = sail_shiftright(high_group, 4 * j);
        let transition : bits(6) = fp_ee_column(state, lo[3 .. 0], hi[3 .. 0]);
        state = transition[4 .. 0];
        emitted = transition[5 .. 5] @ emitted[14 .. 1]
    };
    emitted
}

val fp_mul : (bits(32), bits(32)) -> bits(34)
function fp_mul (a, b) = {
    let polarity : bits(1) = a[31 .. 31] ^ b[31 .. 31];
    let ea : bits(12) = zero_extend(a[30 .. 23]);
    let eb : bits(12) = zero_extend(b[30 .. 23]);
    if (ea == 0x000) | (eb == 0x000) then 0b00 @ polarity @ sail_zeros(31)
    else {
        /* Subtracting the parity residue borrows exactly when the low
         * product residue is smaller. Bits below that borrow disappear
         * in either normalization, so no conditional fixup is needed. */
        let debit : bits(48) = zero_extend(fp_ee_residue(a[14 .. 0], b[15 .. 0]));
        let x : bits(24) = 0b1 @ a[22 .. 0];
        let y : bits(24) = 0b1 @ b[22 .. 0];
        let adjusted : bits(48) = mult_vec(x, y) - debit;
        let bias : bits(12) = if adjusted[47] == bitone then 0x07e else 0x07f;
        let biased : bits(12) = (ea + eb) - bias;
        let fraction : bits(23) = if adjusted[47] == bitone then adjusted[46 .. 24] else adjusted[45 .. 23];
        if signed(biased) <= 0 then 0b01 @ polarity @ sail_zeros(31)
        else if unsigned(biased) > 255 then 0b10 @ polarity @ 0b111 @ 0xfffffff
        else 0b00 @ polarity @ biased[7 .. 0] @ fraction
    }
}

/* Carry annotation for a non-stationary or stationary prefix extension.
 * The subtraction uses one's complement only in the parity expression:
 * the numerical residual always uses the full trial distance. */
val fp_ee_extend_mask : (bits(32), bits(32), bits(32)) -> bits(32)
function fp_ee_extend_mask (parity, tagged_delta, updated) = {
    let stripe : bits(32) = sail_shiftleft(parity ^ tagged_delta, 1);
    updated ^ stripe ^ (updated - stripe)
}

/* The prefix is measured in half units. A nonzero digit chooses one of
 * two trial distances, on opposite sides of the prefix for a root and
 * identical for a ratio. */
val fp_ee_digits : (bits(32), bits(32), bits(1)) -> bits(32)
function fp_ee_digits (seed, divisor, radical) = {
    var residual : bits(32) = seed;
    var carries : bits(32) = 0x00000000;
    var taps : bits(2) = 0b00;
    var prefix : bits(32) = 0x00000000;
    foreach (i from 0 to 24) {
        let step_size : bits(32) = sail_shiftright(0x01000000, i);
        let upper : bits(32) = if taps[0] == bitone then 0x01000000 else 0x00800000;
        let lower : bits(32) = if taps[1] == bitone then 0x00000000 else 0xff000000;
        let up = signed(residual) >= signed(upper);
        let down = signed(residual) < signed(lower);
        let center : bits(32) = if radical == 0b1 then prefix else divisor;
        let offset_trial : bits(32) = if radical == 0b1 then sail_shiftright(step_size, 1) else 0x00000000;
        let forward : bits(32) = center + offset_trial;
        let backward : bits(32) = center - offset_trial;
        let trial : bits(32) = if up then residual - forward else if down then residual + backward else residual;
        let updated : bits(32) = sail_shiftleft(trial, 1);
        let tag : bits(32) = if up then ~forward else if down then backward else 0x00000000;
        let mask_next : bits(32) = fp_ee_extend_mask(residual ^ carries, tag, updated);
        /* A stationary prefix keeps its old decision columns, rescaled. */
        taps = if up then mask_next[24 .. 23] else if down then mask_next[24 .. 23] else carries[23 .. 22];
        carries = mask_next;
        residual = updated;
        prefix = if up then prefix + step_size else if down then prefix - step_size else prefix
    };
    prefix
}

val fp_div : (bits(32), bits(32)) -> bits(34)
function fp_div (a, b) = {
    let polarity : bits(1) = a[31 .. 31] ^ b[31 .. 31];
    let ea : bits(12) = zero_extend(a[30 .. 23]);
    let eb : bits(12) = zero_extend(b[30 .. 23]);
    if eb == 0x000 then {
        let cause : bits(2) = if ea == 0x000 then 0b10 else 0b01;
        cause @ polarity @ 0b111 @ 0xfffffff
    } else if ea == 0x000 then 0b00 @ polarity @ sail_zeros(31)
    else {
        let x : bits(32) = 0x01 @ a[22 .. 0] @ 0b0;
        let y : bits(32) = 0x01 @ b[22 .. 0] @ 0b0;
        let q : bits(32) = fp_ee_digits(x, y, 0b0);
        let bias : bits(12) = if q[24] == bitone then 0x07f else 0x07e;
        let exponent_q : bits(12) = (ea + bias) - eb;
        let fraction_q : bits(23) = if q[24] == bitone then q[23 .. 1] else q[22 .. 0];
        if signed(exponent_q) <= 0 then 0b00 @ polarity @ sail_zeros(31)
        else if unsigned(exponent_q) > 255 then 0b00 @ polarity @ 0b111 @ 0xfffffff
        else 0b00 @ polarity @ exponent_q[7 .. 0] @ fraction_q
    }
}

val fp_sqrt : bits(32) -> bits(34)
function fp_sqrt (b) = {
    let header : bits(3) = b[31 .. 31] @ 0b00;
    let eb : bits(12) = zero_extend(b[30 .. 23]);
    if eb == 0x000 then header @ sail_zeros(31)
    else {
        let base : bits(32) = 0x00 @ 0b1 @ b[22 .. 0];
        let seed : bits(32) = if eb[0] == bitzero then sail_shiftleft(base, 1) else base;
        let q : bits(32) = fp_ee_digits(seed, 0x00000000, 0b1);
        let biased : bits(12) = eb + 0x07f;
        header @ biased[8 .. 1] @ q[23 .. 1]
    }
}

val fp_rsqrt : (bits(32), bits(32)) -> bits(34)
function fp_rsqrt (a, b) = {
    let root_word : bits(34) = fp_sqrt(b);
    let ratio : bits(34) = fp_div(a, root_word[31 .. 0]);
    if b[30 .. 23] == 0x00 then ratio else root_word[33 .. 32] @ ratio[31 .. 0]
}

/* ---- conversions */
/* CVT.W.S: toward zero, saturating at 0x7FFFFFFF and 0x80000000 */
val fp_cvt_ws : bits(32) -> bits(32)
function fp_cvt_ws (a) = {
  let e = fp_exp(a);
  if e == 0x00 then 0x00000000
  else if 0x9D <_u e then (if a[31] == bitone then 0x80000000 else 0x7FFFFFFF)
  else {
    let m : bits(64) = zero_extend(fp_man(a));
    /* the value is m * 2^(e - 150) */
    let v : bits(64) = if 0x96 <_u e then sail_shiftleft(m, unsigned(e) - 150)
                       else sail_shiftright(m, 150 - unsigned(e));
    let w = v[31 .. 0];
    if a[31] == bitone then 0x00000000 - w else w
  }
}

/* CVT.S.W: truncated to 24 bits */
val fp_cvt_sw : bits(32) -> bits(32)
function fp_cvt_sw (a) =
  if a == 0x00000000 then 0x00000000
  else {
    let s = a[31];
    let mag : bits(32) = if s == bitone then 0x00000000 - a else a;
    let lz = count_leading_zeros(mag);
    let n = sail_shiftleft(mag, lz);
    let e : bits(8) = 0x9E - to_bits(8, lz);
    s @ e @ n[30 .. 8]
  }

/* ---- MAX and MIN: sign-magnitude integer order (zero and denormals as
   they are); on a tie MAX takes the non-negative one and MIN the
   negative one */
val fp_key : bits(32) -> bits(33)
function fp_key (x) = {
  let m : bits(33) = zero_extend(x[30 .. 0]);
  if x[31] == bitone then sail_zeros(33) - m else m
}

val fp_max : (bits(32), bits(32)) -> bits(32)
function fp_max (a, b) = {
  let ka = fp_key(a);
  let kb = fp_key(b);
  if (kb <_s ka) | ((ka == kb) & (a[31] == bitzero)) then a else b
}

val fp_min : (bits(32), bits(32)) -> bits(32)
function fp_min (a, b) = {
  let ka = fp_key(a);
  let kb = fp_key(b);
  if (ka <_s kb) | ((ka == kb) & (a[31] == bitone)) then a else b
}

/* ---- compares: zero and denormals are 0, then sign-magnitude order */
val fp_ckey : bits(32) -> bits(33)
function fp_ckey (x) = if fp_zero(x) then sail_zeros(33) else fp_key(x)

/* ---- the multiply-add: ACC +- a * b. A product out of range wins over
   the sum: +-Fmax by the sign it is added with, and O */
val fp_madd : (bits(32), bits(32), bits(32), bool) -> bits(34)
function fp_madd (acc, a, b, sub) = {
  let p = fp_mul(a, b);
  let pv = if sub then p[31 .. 0] ^ 0x80000000 else p[31 .. 0];
  if p[33] == bitone then 0b10 @ pv[31] @ 0x7FFFFFFF[30 .. 0]
  else fp_add(acc, pv)
}

/* ---- instructions */

/* MFC1, CFC1, MTC1, CTC1 */
union clause ast = EE_COP1_Move : (bits(5), regno, regno)
function clause decode (0b010001 @ 0b00000 @ rt : regno @ fs : regno @ z : bits(11)) = Some(EE_COP1_Move(0b00000, rt, fs))
function clause decode (0b010001 @ 0b00010 @ rt : regno @ fs : regno @ z : bits(11)) = Some(EE_COP1_Move(0b00010, rt, fs))
function clause decode (0b010001 @ 0b00100 @ rt : regno @ fs : regno @ z : bits(11)) = Some(EE_COP1_Move(0b00100, rt, fs))
function clause decode (0b010001 @ 0b00110 @ rt : regno @ fs : regno @ z : bits(11)) = Some(EE_COP1_Move(0b00110, rt, fs))
function clause execute (EE_COP1_Move(op, rt, fs)) = {
  MIPS_Cop1Usable();
  match op {
    0b00000 => wGPR(rt) = sign_extend(fget(fs)),
    /* FCR0 to FCR15 read FCR0, FCR16 to FCR31 read FCR31 */
    0b00010 => wGPR(rt) = sign_extend(if fs[4] == bitone then FCR31 else 0x00002E30),
    0b00100 => fset(fs, rGPR(rt)[31 .. 0]),
    _ => if fs == 0b11111 then FCR31 = (rGPR(rt)[31 .. 0] & 0x0083C078) | 0x01000001
  }
}

/* coverage: ps2/modes ee.fpu.bc1f ee.fpu.bc1t ee.fpu.bc1fl ee.fpu.bc1tl */
/* BC1F, BC1T, BC1FL, BC1TL */
union clause ast = EE_COP1_BC : (bit, bool, imm16)
function clause decode (0b010001 @ 0b01000 @ 0b00000 @ imm : imm16) = Some(EE_COP1_BC(bitzero, false, imm))
function clause decode (0b010001 @ 0b01000 @ 0b00001 @ imm : imm16) = Some(EE_COP1_BC(bitone, false, imm))
function clause decode (0b010001 @ 0b01000 @ 0b00010 @ imm : imm16) = Some(EE_COP1_BC(bitzero, true, imm))
function clause decode (0b010001 @ 0b01000 @ 0b00011 @ imm : imm16) = Some(EE_COP1_BC(bitone, true, imm))
function clause execute (EE_COP1_BC(tf, likely, imm)) = {
  MIPS_Cop1Usable();
  let offset : bits(64) = sign_extend(imm @ 0b00) + 4;
  if FCR31[23] == tf then {
    execute_branch(PC + offset)
  } else if likely then {
    NextPC = PC + 8
  };
  NextInBranchDelay = 0b1
}

/* coverage: ps2/modes ee.fpu.lwc1 ee.fpu.swc1 */
/* LWC1 and SWC1 */
union clause ast = EE_COP1_Mem : (bool, regno, regno, imm16)
function clause decode (0b110001 @ base : regno @ ft : regno @ imm : imm16) = Some(EE_COP1_Mem(true, base, ft, imm))
function clause decode (0b111001 @ base : regno @ ft : regno @ imm : imm16) = Some(EE_COP1_Mem(false, base, ft, imm))
function clause execute (EE_COP1_Mem(ld, base, ft, imm)) = {
  MIPS_Cop1Usable();
  let va : bits(64) = rGPR(base) + sign_extend(imm);
  if va[1 .. 0] != 0b00 then
    SignalExceptionBadAddr(if ld then AdEL else AdES, va)
  else if ld then {
    let pa = TLBTranslate(va, LoadData);
    fset(ft, MEMr_wrapper(pa, 4))
  } else {
    let pa = TLBTranslate(va, StoreData);
    MEMw_wrapper(pa, 4, fget(ft))
  }
}

/* the arithmetic of format S: (funct, ft, fs, fd); a field an
   instruction does not use is ignored */
union clause ast = EE_COP1_S : (bits(6), regno, regno, regno)
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b000000) = Some(EE_COP1_S(0b000000, ft, fs, fd))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b000001) = Some(EE_COP1_S(0b000001, ft, fs, fd))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b000010) = Some(EE_COP1_S(0b000010, ft, fs, fd))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b000011) = Some(EE_COP1_S(0b000011, ft, fs, fd))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b000100) = Some(EE_COP1_S(0b000100, ft, fs, fd))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b000101) = Some(EE_COP1_S(0b000101, ft, fs, fd))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b000110) = Some(EE_COP1_S(0b000110, ft, fs, fd))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b000111) = Some(EE_COP1_S(0b000111, ft, fs, fd))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b010110) = Some(EE_COP1_S(0b010110, ft, fs, fd))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b011000) = Some(EE_COP1_S(0b011000, ft, fs, fd))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b011001) = Some(EE_COP1_S(0b011001, ft, fs, fd))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b011010) = Some(EE_COP1_S(0b011010, ft, fs, fd))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b011100) = Some(EE_COP1_S(0b011100, ft, fs, fd))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b011101) = Some(EE_COP1_S(0b011101, ft, fs, fd))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b011110) = Some(EE_COP1_S(0b011110, ft, fs, fd))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b011111) = Some(EE_COP1_S(0b011111, ft, fs, fd))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b100100) = Some(EE_COP1_S(0b100100, ft, fs, fd))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b101000) = Some(EE_COP1_S(0b101000, ft, fs, fd))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b101001) = Some(EE_COP1_S(0b101001, ft, fs, fd))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b110000) = Some(EE_COP1_S(0b110000, ft, fs, fd))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b110010) = Some(EE_COP1_S(0b110010, ft, fs, fd))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b110100) = Some(EE_COP1_S(0b110100, ft, fs, fd))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b110110) = Some(EE_COP1_S(0b110110, ft, fs, fd))
function clause execute (EE_COP1_S(funct, ft, fs, fd)) = {
  MIPS_Cop1Usable();
  let a = fget(fs);
  let b = fget(ft);
  match funct {
    0b000000 => { let r = fp_add(a, b); fp_ou(r); fset(fd, r[31 .. 0]) },
    0b000001 => { let r = fp_add(a, b ^ 0x80000000); fp_ou(r); fset(fd, r[31 .. 0]) },
    0b000010 => { let r = fp_mul(a, b); fp_ou(r); fset(fd, r[31 .. 0]) },
    0b000011 => { let r = fp_div(a, b); fp_id(r[33 .. 32]); fset(fd, r[31 .. 0]) },
    0b000100 => { let r = fp_sqrt(b); fp_id(r[33 .. 32]); fset(fd, r[31 .. 0]) },
    0b000101 => { fp_clear_ou(); fset(fd, a & 0x7FFFFFFF) },
    0b000110 => fset(fd, a),
    0b000111 => { fp_clear_ou(); fset(fd, a ^ 0x80000000) },
    0b010110 => { let r = fp_rsqrt(a, b); fp_id(r[33 .. 32]); fset(fd, r[31 .. 0]) },
    0b011000 => { let r = fp_add(a, b); fp_ou(r); FACC = r[31 .. 0] },
    0b011001 => { let r = fp_add(a, b ^ 0x80000000); fp_ou(r); FACC = r[31 .. 0] },
    0b011010 => { let r = fp_mul(a, b); fp_ou(r); FACC = r[31 .. 0] },
    0b011100 => { let r = fp_madd(FACC, a, b, false); fp_ou(r); fset(fd, r[31 .. 0]) },
    0b011101 => { let r = fp_madd(FACC, a, b, true); fp_ou(r); fset(fd, r[31 .. 0]) },
    0b011110 => { let r = fp_madd(FACC, a, b, false); fp_ou(r); FACC = r[31 .. 0] },
    0b011111 => { let r = fp_madd(FACC, a, b, true); fp_ou(r); FACC = r[31 .. 0] },
    0b100100 => fset(fd, fp_cvt_ws(a)),
    0b101000 => { fp_clear_ou(); fset(fd, fp_max(a, b)) },
    0b101001 => { fp_clear_ou(); fset(fd, fp_min(a, b)) },
    _ => {
      /* C.F, C.EQ, C.LT, C.LE */
      let ka = fp_ckey(a);
      let kb = fp_ckey(b);
      let c = match funct {
        0b110000 => false,
        0b110010 => ka == kb,
        0b110100 => ka <_s kb,
        _ => (ka <_s kb) | (ka == kb)
      };
      FCR31 = if c then FCR31 | 0x00800000 else FCR31 & 0xFF7FFFFF
    }
  }
}

/* CVT.S.W */
union clause ast = EE_COP1_W : (regno, regno)
function clause decode (0b010001 @ 0b10100 @ ft : regno @ fs : regno @ fd : regno @ 0b100000) = Some(EE_COP1_W(fs, fd))
function clause execute (EE_COP1_W(fs, fd)) = {
  MIPS_Cop1Usable();
  fset(fd, fp_cvt_sw(fget(fs)))
}