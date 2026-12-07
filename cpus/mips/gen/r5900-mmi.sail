/* The R5900 multimedia instructions (MMI), the second multiply/divide
 * pipeline and the shift amount register: a Sail model of our own, loaded
 * after gen/r5900.sail. sail-cheri-mips has none of it.
 *
 * Copyright (c) relift contributors, MIT. Written from the EE Core
 * Instruction Set Manual. Where the manual leaves a result undefined or a
 * reference interpreter (PCSX2, GPL, read for facts only) reports a
 * different hardware result, the choice made here is named in
 * .work/design/ps2-ee.md; the known answers are cpus/mips/tests/r5900.rs.
 *
 * - The general registers are 128 bits: rGPRq and wGPRq read and write all
 *   of one (cut functions); rGPR and wGPR are its low 64 bits.
 * - HI and LO are 128 bits for the MMI: the model's HI and LO are bits
 *   63..0 (pipeline 0) and HI1 and LO1 bits 127..64 (pipeline 1, the
 *   MULT1, DIV1 and MADD1 family).
 * - SA holds the byte count QFSRV shifts by (MTSAB, MTSAH); QFSRV uses its
 *   low 4 bits.
 * - An instruction's decode ignores the register and sa fields it does
 *   not use, as the reference interpreter does.
 * - Lane i of a register is bits w*(i+1)-1 .. w*i: byte 0, halfword 0 and
 *   word 0 are the least significant.
 */

val rGPRq : bits(5) -> bits(128)
val wGPRq : (bits(5), bits(128)) -> unit

register HI1 : bits(64)
register LO1 : bits(64)
register SA : bits(32)

/* ---- lanes */
val b8 : (bits(128), int) -> bits(8)
function b8 (x, i) = x[8 * i + 7 .. 8 * i]

val h16 : (bits(128), int) -> bits(16)
function h16 (x, i) = x[16 * i + 15 .. 16 * i]

val w32 : (bits(128), int) -> bits(32)
function w32 (x, i) = x[32 * i + 31 .. 32 * i]

val d64 : (bits(128), int) -> bits(64)
function d64 (x, i) = x[64 * i + 63 .. 64 * i]

val sx64 : bits(32) -> bits(64)
function sx64 (x) = sign_extend(x)

/* ---- saturating lane arithmetic */
val sat_add_s32 : (bits(32), bits(32)) -> bits(32)
function sat_add_s32 (x, y) = {
  let s : bits(64) = sign_extend(x) + sign_extend(y);
  if 0x000000007FFFFFFF <_s s then 0x7FFFFFFF
  else if s <_s 0xFFFFFFFF80000000 then 0x80000000
  else s[31 .. 0]
}
val sat_sub_s32 : (bits(32), bits(32)) -> bits(32)
function sat_sub_s32 (x, y) = {
  let s : bits(64) = sign_extend(x) - sign_extend(y);
  if 0x000000007FFFFFFF <_s s then 0x7FFFFFFF
  else if s <_s 0xFFFFFFFF80000000 then 0x80000000
  else s[31 .. 0]
}
val sat_add_s16 : (bits(16), bits(16)) -> bits(16)
function sat_add_s16 (x, y) = {
  let s : bits(32) = sign_extend(x) + sign_extend(y);
  if 0x00007FFF <_s s then 0x7FFF else if s <_s 0xFFFF8000 then 0x8000 else s[15 .. 0]
}
val sat_sub_s16 : (bits(16), bits(16)) -> bits(16)
function sat_sub_s16 (x, y) = {
  let s : bits(32) = sign_extend(x) - sign_extend(y);
  if 0x00007FFF <_s s then 0x7FFF else if s <_s 0xFFFF8000 then 0x8000 else s[15 .. 0]
}
val sat_add_s8 : (bits(8), bits(8)) -> bits(8)
function sat_add_s8 (x, y) = {
  let s : bits(16) = sign_extend(x) + sign_extend(y);
  if 0x007F <_s s then 0x7F else if s <_s 0xFF80 then 0x80 else s[7 .. 0]
}
val sat_sub_s8 : (bits(8), bits(8)) -> bits(8)
function sat_sub_s8 (x, y) = {
  let s : bits(16) = sign_extend(x) - sign_extend(y);
  if 0x007F <_s s then 0x7F else if s <_s 0xFF80 then 0x80 else s[7 .. 0]
}
val sat_add_u32 : (bits(32), bits(32)) -> bits(32)
function sat_add_u32 (x, y) = {
  let s : bits(33) = zero_extend(x) + zero_extend(y);
  if s[32] == bitone then 0xFFFFFFFF else s[31 .. 0]
}
val sat_add_u16 : (bits(16), bits(16)) -> bits(16)
function sat_add_u16 (x, y) = {
  let s : bits(17) = zero_extend(x) + zero_extend(y);
  if s[16] == bitone then 0xFFFF else s[15 .. 0]
}
val sat_add_u8 : (bits(8), bits(8)) -> bits(8)
function sat_add_u8 (x, y) = {
  let s : bits(9) = zero_extend(x) + zero_extend(y);
  if s[8] == bitone then 0xFF else s[7 .. 0]
}

/* absolute value; the most negative value saturates */
val abs_sat32 : bits(32) -> bits(32)
function abs_sat32 (x) =
  if x == 0x80000000 then 0x7FFFFFFF else if x[31] == bitone then 0x00000000 - x else x
val abs_sat16 : bits(16) -> bits(16)
function abs_sat16 (x) =
  if x == 0x8000 then 0x7FFF else if x[15] == bitone then 0x0000 - x else x

/* 1-5-5-5 colour words: PEXT5 spreads each field to the top of a byte,
   PPAC5 packs them back */
val pext5 : bits(32) -> bits(32)
function pext5 (x) =
  ((x & 0x0000001F) << 3) | ((x & 0x000003E0) << 6) | ((x & 0x00007C00) << 9) | ((x & 0x00008000) << 16)
val ppac5 : bits(32) -> bits(32)
function ppac5 (x) =
  ((x >> 3) & 0x0000001F) | ((x >> 6) & 0x000003E0) | ((x >> 9) & 0x00007C00) | ((x >> 16) & 0x00008000)

/* PLZCW: the leading bits equal to the sign bit, the sign bit not counted */
val lzc : bits(32) -> bits(32)
function lzc (x) = {
  let y = if x[31] == bitone then ~(x) else x;
  to_bits(32, count_leading_zeros(y) - 1)
}

/* ---- multiply and divide, pipeline 0 (HI, LO) or 1 (HI1, LO1) */
val madd : (bits(5), bits(5), bits(5), bool, bool) -> unit
function madd (rs, rt, rd, sgn, one) = {
  let x = rGPR(rs)[31 .. 0];
  let y = rGPR(rt)[31 .. 0];
  let p : bits(64) = if sgn then x *_s y else x *_u y;
  let acc : bits(64) = if one then HI1[31 .. 0] @ LO1[31 .. 0] else HI[31 .. 0] @ LO[31 .. 0];
  let t = acc + p;
  if one then { LO1 = sx64(t[31 .. 0]); HI1 = sx64(t[63 .. 32]) }
  else { LO = sx64(t[31 .. 0]); HI = sx64(t[63 .. 32]) };
  wGPR(rd) = sx64(t[31 .. 0])
}

val mult : (bits(5), bits(5), bits(5), bool) -> unit
function mult (rs, rt, rd, sgn) = {
  let x = rGPR(rs)[31 .. 0];
  let y = rGPR(rt)[31 .. 0];
  let p : bits(64) = if sgn then x *_s y else x *_u y;
  LO1 = sx64(p[31 .. 0]);
  HI1 = sx64(p[63 .. 32]);
  wGPR(rd) = sx64(p[31 .. 0])
}

/* quotient and remainder of 32-bit words, rounded toward zero; a zero
   divisor gives -1 (1 for a negative signed dividend) and the dividend,
   0x80000000 / -1 gives 0x80000000 and 0 */
val divw : (bits(32), bits(32), bool) -> (bits(32), bits(32))
function divw (n, d, sgn) =
  if d == 0x00000000 then ((if sgn & (n[31] == bitone) then 0x00000001 else 0xFFFFFFFF), n)
  else if sgn then (get_slice_int(32, quot_round_zero(signed(n), signed(d)), 0),
                    get_slice_int(32, rem_round_zero(signed(n), signed(d)), 0))
  else (get_slice_int(32, quot_round_zero(unsigned(n), unsigned(d)), 0),
        get_slice_int(32, rem_round_zero(unsigned(n), unsigned(d)), 0))

/* ---- the word-pair MMI multiplies: words 0 and 2 of rs and rt, word 0's
   result in pipeline 0 (HI, LO) and word 2's in pipeline 1 */
val pmult_w : (bits(5), bits(5), bits(5), bool) -> unit
function pmult_w (rs, rt, rd, sgn) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  let p0 : bits(64) = if sgn then w32(a, 0) *_s w32(b, 0) else w32(a, 0) *_u w32(b, 0);
  let p1 : bits(64) = if sgn then w32(a, 2) *_s w32(b, 2) else w32(a, 2) *_u w32(b, 2);
  LO = sx64(p0[31 .. 0]);
  HI = sx64(p0[63 .. 32]);
  LO1 = sx64(p1[31 .. 0]);
  HI1 = sx64(p1[63 .. 32]);
  wGPRq(rd, p1 @ p0)
}

/* PMADDW, PMSUBW and PMADDUW: the 64-bit sum or difference of HI:LO and
   the product, per pipeline */
val pmadd_w : (bits(5), bits(5), bits(5), bool, bool) -> unit
function pmadd_w (rs, rt, rd, sgn, sub) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  let p0 : bits(64) = if sgn then w32(a, 0) *_s w32(b, 0) else w32(a, 0) *_u w32(b, 0);
  let p1 : bits(64) = if sgn then w32(a, 2) *_s w32(b, 2) else w32(a, 2) *_u w32(b, 2);
  let c0 : bits(64) = HI[31 .. 0] @ LO[31 .. 0];
  let c1 : bits(64) = HI1[31 .. 0] @ LO1[31 .. 0];
  let t0 = if sub then c0 - p0 else c0 + p0;
  let t1 = if sub then c1 - p1 else c1 + p1;
  LO = sx64(t0[31 .. 0]);
  HI = sx64(t0[63 .. 32]);
  LO1 = sx64(t1[31 .. 0]);
  HI1 = sx64(t1[63 .. 32]);
  wGPRq(rd, t1 @ t0)
}

val pdiv_w : (bits(5), bits(5), bool) -> unit
function pdiv_w (rs, rt, sgn) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  let (q0, r0) = divw(w32(a, 0), w32(b, 0), sgn);
  let (q1, r1) = divw(w32(a, 2), w32(b, 2), sgn);
  LO = sx64(q0);
  HI = sx64(r0);
  LO1 = sx64(q1);
  HI1 = sx64(r1)
}

/* PDIVBW: each word of rs by halfword 0 of rt; quotients to the words of
   the 128-bit LO, remainders to HI */
val pdiv_bw : (bits(5), bits(5)) -> unit
function pdiv_bw (rs, rt) = {
  let a = rGPRq(rs);
  let d : bits(32) = sign_extend(h16(rGPRq(rt), 0));
  let (q0, r0) = divw(w32(a, 0), d, true);
  let (q1, r1) = divw(w32(a, 1), d, true);
  let (q2, r2) = divw(w32(a, 2), d, true);
  let (q3, r3) = divw(w32(a, 3), d, true);
  LO = q1 @ q0;
  LO1 = q3 @ q2;
  HI = r1 @ r0;
  HI1 = r3 @ r2
}

/* PMULTH (mode 0), PMADDH (1) and PMSUBH (2): the eight halfword products
   go to the words of the 128-bit LO and HI in the order LO0 LO1 HI0 HI1
   LO2 LO3 HI2 HI3; rd gets LO0 HI0 LO2 HI2 */
val macc : (bits(32), bits(32), int) -> bits(32)
function macc (old, p, mode) = if mode == 0 then p else if mode == 1 then old + p else old - p

val pmadd_h : (bits(5), bits(5), bits(5), int) -> unit
function pmadd_h (rs, rt, rd, mode) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  let lo = LO1 @ LO;
  let hi = HI1 @ HI;
  var nl : bits(128) = lo;
  var nh : bits(128) = hi;
  foreach (m from 0 to 3) {
    let k = if m < 2 then m else m + 2;
    nl[32 * m + 31 .. 32 * m] = macc(w32(lo, m), h16(a, k) *_s h16(b, k), mode);
    nh[32 * m + 31 .. 32 * m] = macc(w32(hi, m), h16(a, k + 2) *_s h16(b, k + 2), mode)
  };
  LO = nl[63 .. 0];
  LO1 = nl[127 .. 64];
  HI = nh[63 .. 0];
  HI1 = nh[127 .. 64];
  wGPRq(rd, w32(nh, 2) @ w32(nl, 2) @ w32(nh, 0) @ w32(nl, 0))
}

/* PHMADH and PHMSBH: for each halfword pair j the sum (difference) of the
   two products goes to the even word of its destination and the odd
   word gets the upper product (its complement for PHMSBH); pairs 0 and 2
   go to LO, 1 and 3 to HI */
val phmadd_h : (bits(5), bits(5), bits(5), bool) -> unit
function phmadd_h (rs, rt, rd, sub) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var s : bits(128) = sail_zeros(128);
  var o : bits(128) = sail_zeros(128);
  foreach (j from 0 to 3) {
    let pl : bits(32) = h16(a, 2 * j) *_s h16(b, 2 * j);
    let ph : bits(32) = h16(a, 2 * j + 1) *_s h16(b, 2 * j + 1);
    s[32 * j + 31 .. 32 * j] = if sub then ph - pl else ph + pl;
    o[32 * j + 31 .. 32 * j] = if sub then ~(ph) else ph
  };
  LO = w32(o, 0) @ w32(s, 0);
  HI = w32(o, 1) @ w32(s, 1);
  LO1 = w32(o, 2) @ w32(s, 2);
  HI1 = w32(o, 3) @ w32(s, 3);
  wGPRq(rd, s)
}

/* ---- PMFHL: the five formats */
val pmfhl_lw : (bits(128), bits(128)) -> bits(128)
function pmfhl_lw (hi, lo) = w32(hi, 2) @ w32(lo, 2) @ w32(hi, 0) @ w32(lo, 0)
val pmfhl_uw : (bits(128), bits(128)) -> bits(128)
function pmfhl_uw (hi, lo) = w32(hi, 3) @ w32(lo, 3) @ w32(hi, 1) @ w32(lo, 1)

/* a 64-bit HI:LO pair saturated to a signed word, sign-extended */
val sat_pair : (bits(32), bits(32)) -> bits(64)
function sat_pair (h, l) = {
  let v : bits(64) = h @ l;
  if 0x000000007FFFFFFF <_s v then 0x000000007FFFFFFF
  else if v <_s 0xFFFFFFFF80000000 then 0xFFFFFFFF80000000
  else v
}
val pmfhl_slw : (bits(128), bits(128)) -> bits(128)
function pmfhl_slw (hi, lo) = sat_pair(w32(hi, 2), w32(lo, 2)) @ sat_pair(w32(hi, 0), w32(lo, 0))
val pmfhl_lh : (bits(128), bits(128)) -> bits(128)
function pmfhl_lh (hi, lo) =
  h16(hi, 6) @ h16(hi, 4) @ h16(lo, 6) @ h16(lo, 4) @ h16(hi, 2) @ h16(hi, 0) @ h16(lo, 2) @ h16(lo, 0)

/* a word saturated to a signed halfword */
val sat_h : bits(32) -> bits(16)
function sat_h (x) = if 0x00007FFF <_s x then 0x7FFF else if x <_s 0xFFFF8000 then 0x8000 else x[15 .. 0]
val pmfhl_sh : (bits(128), bits(128)) -> bits(128)
function pmfhl_sh (hi, lo) =
  sat_h(w32(hi, 3)) @ sat_h(w32(hi, 2)) @ sat_h(w32(lo, 3)) @ sat_h(w32(lo, 2)) @
  sat_h(w32(hi, 1)) @ sat_h(w32(hi, 0)) @ sat_h(w32(lo, 1)) @ sat_h(w32(lo, 0))

/* ---- the instructions */
union clause ast = MADD_EE : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ _sa : bits(5) @ 0b000000) = Some(MADD_EE(rs, rt, rd))
/* coverage: ps2/modes ee.cpu.mmi-misc */
function clause execute (MADD_EE(rs, rt, rd)) = {
  madd(rs, rt, rd, true, false)
}

union clause ast = MADDU_EE : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ _sa : bits(5) @ 0b000001) = Some(MADDU_EE(rs, rt, rd))
function clause execute (MADDU_EE(rs, rt, rd)) = {
  madd(rs, rt, rd, false, false)
}

union clause ast = PLZCW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ _sa : bits(5) @ 0b000100) = Some(PLZCW(rs, rt, rd))
function clause execute (PLZCW(rs, rt, rd)) = {
  let x = rGPR(rs);
  wGPR(rd) = lzc(x[63 .. 32]) @ lzc(x[31 .. 0])
}

union clause ast = MFHI1 : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ _sa : bits(5) @ 0b010000) = Some(MFHI1(rs, rt, rd))
function clause execute (MFHI1(rs, rt, rd)) = {
  wGPR(rd) = HI1
}

union clause ast = MTHI1 : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ _sa : bits(5) @ 0b010001) = Some(MTHI1(rs, rt, rd))
function clause execute (MTHI1(rs, rt, rd)) = {
  HI1 = rGPR(rs)
}

union clause ast = MFLO1 : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ _sa : bits(5) @ 0b010010) = Some(MFLO1(rs, rt, rd))
function clause execute (MFLO1(rs, rt, rd)) = {
  wGPR(rd) = LO1
}

union clause ast = MTLO1 : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ _sa : bits(5) @ 0b010011) = Some(MTLO1(rs, rt, rd))
function clause execute (MTLO1(rs, rt, rd)) = {
  LO1 = rGPR(rs)
}

union clause ast = MULT1 : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ _sa : bits(5) @ 0b011000) = Some(MULT1(rs, rt, rd))
function clause execute (MULT1(rs, rt, rd)) = {
  mult(rs, rt, rd, true)
}

union clause ast = MULTU1 : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ _sa : bits(5) @ 0b011001) = Some(MULTU1(rs, rt, rd))
function clause execute (MULTU1(rs, rt, rd)) = {
  mult(rs, rt, rd, false)
}

union clause ast = DIV1 : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ _sa : bits(5) @ 0b011010) = Some(DIV1(rs, rt, rd))
function clause execute (DIV1(rs, rt, rd)) = {
  let (q, r) = divw(rGPR(rs)[31 .. 0], rGPR(rt)[31 .. 0], true);
  LO1 = sx64(q);
  HI1 = sx64(r)
}

union clause ast = DIVU1 : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ _sa : bits(5) @ 0b011011) = Some(DIVU1(rs, rt, rd))
function clause execute (DIVU1(rs, rt, rd)) = {
  let (q, r) = divw(rGPR(rs)[31 .. 0], rGPR(rt)[31 .. 0], false);
  LO1 = sx64(q);
  HI1 = sx64(r)
}

union clause ast = MADD1 : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ _sa : bits(5) @ 0b100000) = Some(MADD1(rs, rt, rd))
function clause execute (MADD1(rs, rt, rd)) = {
  madd(rs, rt, rd, true, true)
}

union clause ast = MADDU1 : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ _sa : bits(5) @ 0b100001) = Some(MADDU1(rs, rt, rd))
function clause execute (MADDU1(rs, rt, rd)) = {
  madd(rs, rt, rd, false, true)
}

union clause ast = PMFHL_LW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b00000 @ 0b110000) = Some(PMFHL_LW(rs, rt, rd))
function clause execute (PMFHL_LW(rs, rt, rd)) = {
  wGPRq(rd, pmfhl_lw(HI1 @ HI, LO1 @ LO))
}

union clause ast = PMFHL_UW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b00001 @ 0b110000) = Some(PMFHL_UW(rs, rt, rd))
function clause execute (PMFHL_UW(rs, rt, rd)) = {
  wGPRq(rd, pmfhl_uw(HI1 @ HI, LO1 @ LO))
}

union clause ast = PMFHL_SLW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b00010 @ 0b110000) = Some(PMFHL_SLW(rs, rt, rd))
function clause execute (PMFHL_SLW(rs, rt, rd)) = {
  wGPRq(rd, pmfhl_slw(HI1 @ HI, LO1 @ LO))
}

union clause ast = PMFHL_LH : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b00011 @ 0b110000) = Some(PMFHL_LH(rs, rt, rd))
function clause execute (PMFHL_LH(rs, rt, rd)) = {
  wGPRq(rd, pmfhl_lh(HI1 @ HI, LO1 @ LO))
}

union clause ast = PMFHL_SH : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b00100 @ 0b110000) = Some(PMFHL_SH(rs, rt, rd))
function clause execute (PMFHL_SH(rs, rt, rd)) = {
  wGPRq(rd, pmfhl_sh(HI1 @ HI, LO1 @ LO))
}

union clause ast = PMTHL_LW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b00000 @ 0b110001) = Some(PMTHL_LW(rs, rt, rd))
function clause execute (PMTHL_LW(rs, rt, rd)) = {
  let a = rGPRq(rs);
  LO = LO[63 .. 32] @ w32(a, 0);
  HI = HI[63 .. 32] @ w32(a, 1);
  LO1 = LO1[63 .. 32] @ w32(a, 2);
  HI1 = HI1[63 .. 32] @ w32(a, 3)
}

union clause ast = PSLLH : (bits(5), bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ sa : bits(5) @ 0b110100) = Some(PSLLH(rs, rt, rd, sa))
function clause execute (PSLLH(rs, rt, rd, sa)) = {
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 7) {
    r[16 * i + 15 .. 16 * i] = h16(b, i) << sa[3 .. 0]
  };
  wGPRq(rd, r)
}

union clause ast = PSRLH : (bits(5), bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ sa : bits(5) @ 0b110110) = Some(PSRLH(rs, rt, rd, sa))
function clause execute (PSRLH(rs, rt, rd, sa)) = {
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 7) {
    r[16 * i + 15 .. 16 * i] = h16(b, i) >> sa[3 .. 0]
  };
  wGPRq(rd, r)
}

union clause ast = PSRAH : (bits(5), bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ sa : bits(5) @ 0b110111) = Some(PSRAH(rs, rt, rd, sa))
function clause execute (PSRAH(rs, rt, rd, sa)) = {
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 7) {
    r[16 * i + 15 .. 16 * i] = h16(b, i) >>_s sa[3 .. 0]
  };
  wGPRq(rd, r)
}

union clause ast = PSLLW : (bits(5), bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ sa : bits(5) @ 0b111100) = Some(PSLLW(rs, rt, rd, sa))
function clause execute (PSLLW(rs, rt, rd, sa)) = {
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 3) {
    r[32 * i + 31 .. 32 * i] = w32(b, i) << sa
  };
  wGPRq(rd, r)
}

union clause ast = PSRLW : (bits(5), bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ sa : bits(5) @ 0b111110) = Some(PSRLW(rs, rt, rd, sa))
function clause execute (PSRLW(rs, rt, rd, sa)) = {
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 3) {
    r[32 * i + 31 .. 32 * i] = w32(b, i) >> sa
  };
  wGPRq(rd, r)
}

union clause ast = PSRAW : (bits(5), bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ sa : bits(5) @ 0b111111) = Some(PSRAW(rs, rt, rd, sa))
function clause execute (PSRAW(rs, rt, rd, sa)) = {
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 3) {
    r[32 * i + 31 .. 32 * i] = w32(b, i) >>_s sa
  };
  wGPRq(rd, r)
}

union clause ast = PADDW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b00000 @ 0b001000) = Some(PADDW(rs, rt, rd))
/* coverage: ps2/modes ee.cpu.mmi0 */
function clause execute (PADDW(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 3) {
    r[32 * i + 31 .. 32 * i] = w32(a, i) + w32(b, i)
  };
  wGPRq(rd, r)
}

union clause ast = PSUBW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b00001 @ 0b001000) = Some(PSUBW(rs, rt, rd))
function clause execute (PSUBW(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 3) {
    r[32 * i + 31 .. 32 * i] = w32(a, i) - w32(b, i)
  };
  wGPRq(rd, r)
}

union clause ast = PCGTW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b00010 @ 0b001000) = Some(PCGTW(rs, rt, rd))
function clause execute (PCGTW(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 3) {
    r[32 * i + 31 .. 32 * i] = if w32(b, i) <_s w32(a, i) then 0xFFFFFFFF else 0x00000000
  };
  wGPRq(rd, r)
}

union clause ast = PMAXW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b00011 @ 0b001000) = Some(PMAXW(rs, rt, rd))
function clause execute (PMAXW(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 3) {
    r[32 * i + 31 .. 32 * i] = if w32(b, i) <_s w32(a, i) then w32(a, i) else w32(b, i)
  };
  wGPRq(rd, r)
}

union clause ast = PADDH : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b00100 @ 0b001000) = Some(PADDH(rs, rt, rd))
function clause execute (PADDH(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 7) {
    r[16 * i + 15 .. 16 * i] = h16(a, i) + h16(b, i)
  };
  wGPRq(rd, r)
}

union clause ast = PSUBH : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b00101 @ 0b001000) = Some(PSUBH(rs, rt, rd))
function clause execute (PSUBH(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 7) {
    r[16 * i + 15 .. 16 * i] = h16(a, i) - h16(b, i)
  };
  wGPRq(rd, r)
}

union clause ast = PCGTH : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b00110 @ 0b001000) = Some(PCGTH(rs, rt, rd))
function clause execute (PCGTH(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 7) {
    r[16 * i + 15 .. 16 * i] = if h16(b, i) <_s h16(a, i) then 0xFFFF else 0x0000
  };
  wGPRq(rd, r)
}

union clause ast = PMAXH : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b00111 @ 0b001000) = Some(PMAXH(rs, rt, rd))
function clause execute (PMAXH(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 7) {
    r[16 * i + 15 .. 16 * i] = if h16(b, i) <_s h16(a, i) then h16(a, i) else h16(b, i)
  };
  wGPRq(rd, r)
}

union clause ast = PADDB : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b01000 @ 0b001000) = Some(PADDB(rs, rt, rd))
function clause execute (PADDB(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 15) {
    r[8 * i + 7 .. 8 * i] = b8(a, i) + b8(b, i)
  };
  wGPRq(rd, r)
}

union clause ast = PSUBB : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b01001 @ 0b001000) = Some(PSUBB(rs, rt, rd))
function clause execute (PSUBB(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 15) {
    r[8 * i + 7 .. 8 * i] = b8(a, i) - b8(b, i)
  };
  wGPRq(rd, r)
}

union clause ast = PCGTB : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b01010 @ 0b001000) = Some(PCGTB(rs, rt, rd))
function clause execute (PCGTB(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 15) {
    r[8 * i + 7 .. 8 * i] = if b8(b, i) <_s b8(a, i) then 0xFF else 0x00
  };
  wGPRq(rd, r)
}

union clause ast = PADDSW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b10000 @ 0b001000) = Some(PADDSW(rs, rt, rd))
function clause execute (PADDSW(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 3) {
    r[32 * i + 31 .. 32 * i] = sat_add_s32(w32(a, i), w32(b, i))
  };
  wGPRq(rd, r)
}

union clause ast = PSUBSW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b10001 @ 0b001000) = Some(PSUBSW(rs, rt, rd))
function clause execute (PSUBSW(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 3) {
    r[32 * i + 31 .. 32 * i] = sat_sub_s32(w32(a, i), w32(b, i))
  };
  wGPRq(rd, r)
}

union clause ast = PEXTLW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b10010 @ 0b001000) = Some(PEXTLW(rs, rt, rd))
function clause execute (PEXTLW(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 1) {
    r[64 * i + 31 .. 64 * i] = w32(b, i);
    r[64 * i + 63 .. 64 * i + 32] = w32(a, i)
  };
  wGPRq(rd, r)
}

union clause ast = PPACW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b10011 @ 0b001000) = Some(PPACW(rs, rt, rd))
function clause execute (PPACW(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 1) {
    r[32 * i + 31 .. 32 * i] = w32(b, 2 * i);
    r[32 * i + 95 .. 32 * i + 64] = w32(a, 2 * i)
  };
  wGPRq(rd, r)
}

union clause ast = PADDSH : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b10100 @ 0b001000) = Some(PADDSH(rs, rt, rd))
function clause execute (PADDSH(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 7) {
    r[16 * i + 15 .. 16 * i] = sat_add_s16(h16(a, i), h16(b, i))
  };
  wGPRq(rd, r)
}

union clause ast = PSUBSH : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b10101 @ 0b001000) = Some(PSUBSH(rs, rt, rd))
function clause execute (PSUBSH(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 7) {
    r[16 * i + 15 .. 16 * i] = sat_sub_s16(h16(a, i), h16(b, i))
  };
  wGPRq(rd, r)
}

union clause ast = PEXTLH : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b10110 @ 0b001000) = Some(PEXTLH(rs, rt, rd))
function clause execute (PEXTLH(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 3) {
    r[32 * i + 15 .. 32 * i] = h16(b, i);
    r[32 * i + 31 .. 32 * i + 16] = h16(a, i)
  };
  wGPRq(rd, r)
}

union clause ast = PPACH : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b10111 @ 0b001000) = Some(PPACH(rs, rt, rd))
function clause execute (PPACH(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 3) {
    r[16 * i + 15 .. 16 * i] = h16(b, 2 * i);
    r[16 * i + 79 .. 16 * i + 64] = h16(a, 2 * i)
  };
  wGPRq(rd, r)
}

union clause ast = PADDSB : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b11000 @ 0b001000) = Some(PADDSB(rs, rt, rd))
function clause execute (PADDSB(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 15) {
    r[8 * i + 7 .. 8 * i] = sat_add_s8(b8(a, i), b8(b, i))
  };
  wGPRq(rd, r)
}

union clause ast = PSUBSB : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b11001 @ 0b001000) = Some(PSUBSB(rs, rt, rd))
function clause execute (PSUBSB(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 15) {
    r[8 * i + 7 .. 8 * i] = sat_sub_s8(b8(a, i), b8(b, i))
  };
  wGPRq(rd, r)
}

union clause ast = PEXTLB : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b11010 @ 0b001000) = Some(PEXTLB(rs, rt, rd))
function clause execute (PEXTLB(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 7) {
    r[16 * i + 7 .. 16 * i] = b8(b, i);
    r[16 * i + 15 .. 16 * i + 8] = b8(a, i)
  };
  wGPRq(rd, r)
}

union clause ast = PPACB : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b11011 @ 0b001000) = Some(PPACB(rs, rt, rd))
function clause execute (PPACB(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 7) {
    r[8 * i + 7 .. 8 * i] = b8(b, 2 * i);
    r[8 * i + 71 .. 8 * i + 64] = b8(a, 2 * i)
  };
  wGPRq(rd, r)
}

union clause ast = PEXT5 : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b11110 @ 0b001000) = Some(PEXT5(rs, rt, rd))
function clause execute (PEXT5(rs, rt, rd)) = {
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 3) {
    r[32 * i + 31 .. 32 * i] = pext5(w32(b, i))
  };
  wGPRq(rd, r)
}

union clause ast = PPAC5 : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b11111 @ 0b001000) = Some(PPAC5(rs, rt, rd))
function clause execute (PPAC5(rs, rt, rd)) = {
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 3) {
    r[32 * i + 31 .. 32 * i] = ppac5(w32(b, i))
  };
  wGPRq(rd, r)
}

union clause ast = PABSW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b00001 @ 0b101000) = Some(PABSW(rs, rt, rd))
/* coverage: ps2/modes ee.cpu.mmi1 */
function clause execute (PABSW(rs, rt, rd)) = {
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 3) {
    r[32 * i + 31 .. 32 * i] = abs_sat32(w32(b, i))
  };
  wGPRq(rd, r)
}

union clause ast = PCEQW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b00010 @ 0b101000) = Some(PCEQW(rs, rt, rd))
function clause execute (PCEQW(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 3) {
    r[32 * i + 31 .. 32 * i] = if w32(a, i) == w32(b, i) then 0xFFFFFFFF else 0x00000000
  };
  wGPRq(rd, r)
}

union clause ast = PMINW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b00011 @ 0b101000) = Some(PMINW(rs, rt, rd))
function clause execute (PMINW(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 3) {
    r[32 * i + 31 .. 32 * i] = if w32(a, i) <_s w32(b, i) then w32(a, i) else w32(b, i)
  };
  wGPRq(rd, r)
}

union clause ast = PADSBH : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b00100 @ 0b101000) = Some(PADSBH(rs, rt, rd))
function clause execute (PADSBH(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 7) {
    r[16 * i + 15 .. 16 * i] = if i < 4 then h16(a, i) - h16(b, i) else h16(a, i) + h16(b, i)
  };
  wGPRq(rd, r)
}

union clause ast = PABSH : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b00101 @ 0b101000) = Some(PABSH(rs, rt, rd))
function clause execute (PABSH(rs, rt, rd)) = {
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 7) {
    r[16 * i + 15 .. 16 * i] = abs_sat16(h16(b, i))
  };
  wGPRq(rd, r)
}

union clause ast = PCEQH : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b00110 @ 0b101000) = Some(PCEQH(rs, rt, rd))
function clause execute (PCEQH(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 7) {
    r[16 * i + 15 .. 16 * i] = if h16(a, i) == h16(b, i) then 0xFFFF else 0x0000
  };
  wGPRq(rd, r)
}

union clause ast = PMINH : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b00111 @ 0b101000) = Some(PMINH(rs, rt, rd))
function clause execute (PMINH(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 7) {
    r[16 * i + 15 .. 16 * i] = if h16(a, i) <_s h16(b, i) then h16(a, i) else h16(b, i)
  };
  wGPRq(rd, r)
}

union clause ast = PCEQB : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b01010 @ 0b101000) = Some(PCEQB(rs, rt, rd))
function clause execute (PCEQB(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 15) {
    r[8 * i + 7 .. 8 * i] = if b8(a, i) == b8(b, i) then 0xFF else 0x00
  };
  wGPRq(rd, r)
}

union clause ast = PADDUW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b10000 @ 0b101000) = Some(PADDUW(rs, rt, rd))
function clause execute (PADDUW(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 3) {
    r[32 * i + 31 .. 32 * i] = sat_add_u32(w32(a, i), w32(b, i))
  };
  wGPRq(rd, r)
}

union clause ast = PSUBUW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b10001 @ 0b101000) = Some(PSUBUW(rs, rt, rd))
function clause execute (PSUBUW(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 3) {
    r[32 * i + 31 .. 32 * i] = if w32(a, i) <_u w32(b, i) then 0x00000000 else w32(a, i) - w32(b, i)
  };
  wGPRq(rd, r)
}

union clause ast = PEXTUW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b10010 @ 0b101000) = Some(PEXTUW(rs, rt, rd))
function clause execute (PEXTUW(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 1) {
    r[64 * i + 31 .. 64 * i] = w32(b, i + 2);
    r[64 * i + 63 .. 64 * i + 32] = w32(a, i + 2)
  };
  wGPRq(rd, r)
}

union clause ast = PADDUH : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b10100 @ 0b101000) = Some(PADDUH(rs, rt, rd))
function clause execute (PADDUH(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 7) {
    r[16 * i + 15 .. 16 * i] = sat_add_u16(h16(a, i), h16(b, i))
  };
  wGPRq(rd, r)
}

union clause ast = PSUBUH : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b10101 @ 0b101000) = Some(PSUBUH(rs, rt, rd))
function clause execute (PSUBUH(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 7) {
    r[16 * i + 15 .. 16 * i] = if h16(a, i) <_u h16(b, i) then 0x0000 else h16(a, i) - h16(b, i)
  };
  wGPRq(rd, r)
}

union clause ast = PEXTUH : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b10110 @ 0b101000) = Some(PEXTUH(rs, rt, rd))
function clause execute (PEXTUH(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 3) {
    r[32 * i + 15 .. 32 * i] = h16(b, i + 4);
    r[32 * i + 31 .. 32 * i + 16] = h16(a, i + 4)
  };
  wGPRq(rd, r)
}

union clause ast = PADDUB : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b11000 @ 0b101000) = Some(PADDUB(rs, rt, rd))
function clause execute (PADDUB(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 15) {
    r[8 * i + 7 .. 8 * i] = sat_add_u8(b8(a, i), b8(b, i))
  };
  wGPRq(rd, r)
}

union clause ast = PSUBUB : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b11001 @ 0b101000) = Some(PSUBUB(rs, rt, rd))
function clause execute (PSUBUB(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 15) {
    r[8 * i + 7 .. 8 * i] = if b8(a, i) <_u b8(b, i) then 0x00 else b8(a, i) - b8(b, i)
  };
  wGPRq(rd, r)
}

union clause ast = PEXTUB : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b11010 @ 0b101000) = Some(PEXTUB(rs, rt, rd))
function clause execute (PEXTUB(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 7) {
    r[16 * i + 7 .. 16 * i] = b8(b, i + 8);
    r[16 * i + 15 .. 16 * i + 8] = b8(a, i + 8)
  };
  wGPRq(rd, r)
}

union clause ast = QFSRV : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b11011 @ 0b101000) = Some(QFSRV(rs, rt, rd))
function clause execute (QFSRV(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  let n : bits(8) = zero_extend(SA[3 .. 0]);
  let s = n << 3;
  wGPRq(rd, if s == 0x00 then b else (b >> s) | (a << (0x80 - s)))
}

union clause ast = PMADDW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b00000 @ 0b001001) = Some(PMADDW(rs, rt, rd))
/* coverage: ps2/modes ee.cpu.mmi2 */
function clause execute (PMADDW(rs, rt, rd)) = {
  pmadd_w(rs, rt, rd, true, false)
}

union clause ast = PSLLVW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b00010 @ 0b001001) = Some(PSLLVW(rs, rt, rd))
function clause execute (PSLLVW(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  wGPRq(rd, sx64(w32(b, 2) << w32(a, 2)[4 .. 0]) @ sx64(w32(b, 0) << w32(a, 0)[4 .. 0]))
}

union clause ast = PSRLVW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b00011 @ 0b001001) = Some(PSRLVW(rs, rt, rd))
function clause execute (PSRLVW(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  wGPRq(rd, sx64(w32(b, 2) >> w32(a, 2)[4 .. 0]) @ sx64(w32(b, 0) >> w32(a, 0)[4 .. 0]))
}

union clause ast = PMSUBW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b00100 @ 0b001001) = Some(PMSUBW(rs, rt, rd))
function clause execute (PMSUBW(rs, rt, rd)) = {
  pmadd_w(rs, rt, rd, true, true)
}

union clause ast = PMFHI : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b01000 @ 0b001001) = Some(PMFHI(rs, rt, rd))
function clause execute (PMFHI(rs, rt, rd)) = {
  wGPRq(rd, HI1 @ HI)
}

union clause ast = PMFLO : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b01001 @ 0b001001) = Some(PMFLO(rs, rt, rd))
function clause execute (PMFLO(rs, rt, rd)) = {
  wGPRq(rd, LO1 @ LO)
}

union clause ast = PINTH : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b01010 @ 0b001001) = Some(PINTH(rs, rt, rd))
function clause execute (PINTH(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 3) {
    r[32 * i + 15 .. 32 * i] = h16(b, i);
    r[32 * i + 31 .. 32 * i + 16] = h16(a, i + 4)
  };
  wGPRq(rd, r)
}

union clause ast = PMULTW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b01100 @ 0b001001) = Some(PMULTW(rs, rt, rd))
function clause execute (PMULTW(rs, rt, rd)) = {
  pmult_w(rs, rt, rd, true)
}

union clause ast = PDIVW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b01101 @ 0b001001) = Some(PDIVW(rs, rt, rd))
function clause execute (PDIVW(rs, rt, rd)) = {
  pdiv_w(rs, rt, true)
}

union clause ast = PCPYLD : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b01110 @ 0b001001) = Some(PCPYLD(rs, rt, rd))
function clause execute (PCPYLD(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  wGPRq(rd, d64(a, 0) @ d64(b, 0))
}

union clause ast = PMADDH : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b10000 @ 0b001001) = Some(PMADDH(rs, rt, rd))
function clause execute (PMADDH(rs, rt, rd)) = {
  pmadd_h(rs, rt, rd, 1)
}

union clause ast = PHMADH : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b10001 @ 0b001001) = Some(PHMADH(rs, rt, rd))
function clause execute (PHMADH(rs, rt, rd)) = {
  phmadd_h(rs, rt, rd, false)
}

union clause ast = PAND : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b10010 @ 0b001001) = Some(PAND(rs, rt, rd))
function clause execute (PAND(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  wGPRq(rd, a & b)
}

union clause ast = PXOR : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b10011 @ 0b001001) = Some(PXOR(rs, rt, rd))
function clause execute (PXOR(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  wGPRq(rd, a ^ b)
}

union clause ast = PMSUBH : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b10100 @ 0b001001) = Some(PMSUBH(rs, rt, rd))
function clause execute (PMSUBH(rs, rt, rd)) = {
  pmadd_h(rs, rt, rd, 2)
}

union clause ast = PHMSBH : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b10101 @ 0b001001) = Some(PHMSBH(rs, rt, rd))
function clause execute (PHMSBH(rs, rt, rd)) = {
  phmadd_h(rs, rt, rd, true)
}

union clause ast = PEXEH : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b11010 @ 0b001001) = Some(PEXEH(rs, rt, rd))
function clause execute (PEXEH(rs, rt, rd)) = {
  let b = rGPRq(rt);
  wGPRq(rd, h16(b, 7) @ h16(b, 4) @ h16(b, 5) @ h16(b, 6) @ h16(b, 3) @ h16(b, 0) @ h16(b, 1) @ h16(b, 2))
}

union clause ast = PREVH : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b11011 @ 0b001001) = Some(PREVH(rs, rt, rd))
function clause execute (PREVH(rs, rt, rd)) = {
  let b = rGPRq(rt);
  wGPRq(rd, h16(b, 4) @ h16(b, 5) @ h16(b, 6) @ h16(b, 7) @ h16(b, 0) @ h16(b, 1) @ h16(b, 2) @ h16(b, 3))
}

union clause ast = PMULTH : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b11100 @ 0b001001) = Some(PMULTH(rs, rt, rd))
function clause execute (PMULTH(rs, rt, rd)) = {
  pmadd_h(rs, rt, rd, 0)
}

union clause ast = PDIVBW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b11101 @ 0b001001) = Some(PDIVBW(rs, rt, rd))
function clause execute (PDIVBW(rs, rt, rd)) = {
  pdiv_bw(rs, rt)
}

union clause ast = PEXEW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b11110 @ 0b001001) = Some(PEXEW(rs, rt, rd))
function clause execute (PEXEW(rs, rt, rd)) = {
  let b = rGPRq(rt);
  wGPRq(rd, w32(b, 3) @ w32(b, 0) @ w32(b, 1) @ w32(b, 2))
}

union clause ast = PROT3W : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b11111 @ 0b001001) = Some(PROT3W(rs, rt, rd))
function clause execute (PROT3W(rs, rt, rd)) = {
  let b = rGPRq(rt);
  wGPRq(rd, w32(b, 3) @ w32(b, 0) @ w32(b, 2) @ w32(b, 1))
}

union clause ast = PMADDUW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b00000 @ 0b101001) = Some(PMADDUW(rs, rt, rd))
/* coverage: ps2/modes ee.cpu.mmi3 */
function clause execute (PMADDUW(rs, rt, rd)) = {
  pmadd_w(rs, rt, rd, false, false)
}

union clause ast = PSRAVW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b00011 @ 0b101001) = Some(PSRAVW(rs, rt, rd))
function clause execute (PSRAVW(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  wGPRq(rd, sx64(w32(b, 2) >>_s w32(a, 2)[4 .. 0]) @ sx64(w32(b, 0) >>_s w32(a, 0)[4 .. 0]))
}

union clause ast = PMTHI : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b01000 @ 0b101001) = Some(PMTHI(rs, rt, rd))
function clause execute (PMTHI(rs, rt, rd)) = {
  let a = rGPRq(rs);
  HI = a[63 .. 0];
  HI1 = a[127 .. 64]
}

union clause ast = PMTLO : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b01001 @ 0b101001) = Some(PMTLO(rs, rt, rd))
function clause execute (PMTLO(rs, rt, rd)) = {
  let a = rGPRq(rs);
  LO = a[63 .. 0];
  LO1 = a[127 .. 64]
}

union clause ast = PINTEH : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b01010 @ 0b101001) = Some(PINTEH(rs, rt, rd))
function clause execute (PINTEH(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to 3) {
    r[32 * i + 15 .. 32 * i] = h16(b, 2 * i);
    r[32 * i + 31 .. 32 * i + 16] = h16(a, 2 * i)
  };
  wGPRq(rd, r)
}

union clause ast = PMULTUW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b01100 @ 0b101001) = Some(PMULTUW(rs, rt, rd))
function clause execute (PMULTUW(rs, rt, rd)) = {
  pmult_w(rs, rt, rd, false)
}

union clause ast = PDIVUW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b01101 @ 0b101001) = Some(PDIVUW(rs, rt, rd))
function clause execute (PDIVUW(rs, rt, rd)) = {
  pdiv_w(rs, rt, false)
}

union clause ast = PCPYUD : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b01110 @ 0b101001) = Some(PCPYUD(rs, rt, rd))
function clause execute (PCPYUD(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  wGPRq(rd, d64(b, 1) @ d64(a, 1))
}

union clause ast = POR : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b10010 @ 0b101001) = Some(POR(rs, rt, rd))
function clause execute (POR(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  wGPRq(rd, a | b)
}

union clause ast = PNOR : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b10011 @ 0b101001) = Some(PNOR(rs, rt, rd))
function clause execute (PNOR(rs, rt, rd)) = {
  let a = rGPRq(rs);
  let b = rGPRq(rt);
  wGPRq(rd, ~(a | b))
}

union clause ast = PEXCH : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b11010 @ 0b101001) = Some(PEXCH(rs, rt, rd))
function clause execute (PEXCH(rs, rt, rd)) = {
  let b = rGPRq(rt);
  wGPRq(rd, h16(b, 7) @ h16(b, 5) @ h16(b, 6) @ h16(b, 4) @ h16(b, 3) @ h16(b, 1) @ h16(b, 2) @ h16(b, 0))
}

union clause ast = PCPYH : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b11011 @ 0b101001) = Some(PCPYH(rs, rt, rd))
function clause execute (PCPYH(rs, rt, rd)) = {
  let b = rGPRq(rt);
  wGPRq(rd, h16(b, 4) @ h16(b, 4) @ h16(b, 4) @ h16(b, 4) @ h16(b, 0) @ h16(b, 0) @ h16(b, 0) @ h16(b, 0))
}

union clause ast = PEXCW : (bits(5), bits(5), bits(5))
function clause decode (0b011100 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ 0b11110 @ 0b101001) = Some(PEXCW(rs, rt, rd))
function clause execute (PEXCW(rs, rt, rd)) = {
  let b = rGPRq(rt);
  wGPRq(rd, w32(b, 3) @ w32(b, 1) @ w32(b, 2) @ w32(b, 0))
}

union clause ast = MFSA : (bits(5), bits(5), bits(5))
function clause decode (0b000000 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ _sa : bits(5) @ 0b101000) = Some(MFSA(rs, rt, rd))
function clause execute (MFSA(rs, rt, rd)) = {
  wGPR(rd) = zero_extend(SA)
}

union clause ast = MTSA : (bits(5), bits(5), bits(5))
function clause decode (0b000000 @ rs : bits(5) @ rt : bits(5) @ rd : bits(5) @ _sa : bits(5) @ 0b101001) = Some(MTSA(rs, rt, rd))
function clause execute (MTSA(rs, rt, rd)) = {
  SA = rGPR(rs)[31 .. 0]
}

union clause ast = MTSAB : (bits(5), bits(16))
function clause decode (0b000001 @ rs : bits(5) @ 0b11000 @ imm : bits(16)) = Some(MTSAB(rs, imm))
function clause execute (MTSAB(rs, imm)) = {
  SA = zero_extend(rGPR(rs)[3 .. 0] ^ imm[3 .. 0])
}

union clause ast = MTSAH : (bits(5), bits(16))
function clause decode (0b000001 @ rs : bits(5) @ 0b11001 @ imm : bits(16)) = Some(MTSAH(rs, imm))
function clause execute (MTSAH(rs, imm)) = {
  SA = zero_extend((rGPR(rs)[2 .. 0] ^ imm[2 .. 0]) @ 0b0)
}

/* coverage: ps2/modes ee.cpu.ldst */
/* ---- LQ and SQ: 128 bits at the address with its low 4 bits cleared
   (no address error) */
union clause ast = LQSQ : (bool, bits(5), bits(5), bits(16))
function clause decode (0b011110 @ base : bits(5) @ rt : bits(5) @ imm : bits(16)) = Some(LQSQ(true, base, rt, imm))
function clause decode (0b011111 @ base : bits(5) @ rt : bits(5) @ imm : bits(16)) = Some(LQSQ(false, base, rt, imm))
function clause execute (LQSQ(ld, base, rt, imm)) = {
  let va : bits(64) = (rGPR(base) + sign_extend(imm)) & 0xFFFFFFFFFFFFFFF0;
  if ld then {
    let pa = TLBTranslate(va, LoadData);
    wGPRq(rt, MEMr_wrapper(pa, 16))
  } else {
    let pa = TLBTranslate(va, StoreData);
    MEMw_wrapper(pa, 16, rGPRq(rt))
  }
}
