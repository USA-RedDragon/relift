/** The Allegrex VFPU (the PSP's COP2 vector unit), part A: an overlay of
 * our own, loaded after gen/allegrex-fpu.sail, whose single-precision
 * circuits (fq, fp_key and the classes) it uses lane by lane. No Sail VFPU
 * model exists anywhere; this is the first.
 *
 * Copyright (c) relift contributors, MIT. Facts only: the encodings are
 * those pspdev's binutils assembles for -march=allegrex (branch
 * allegrex-v2.44), the register, prefix and condition layouts are the PSP
 * developer wiki's VFPU pages, and the behaviors at the edges are the
 * results the console records in pspautotests' cpu/vfpu expected files
 * (numbers only; nothing of that suite is copied). Known answers:
 * cpus/mips/tests/allegrex_vfpu.rs.
 *
 * State: 128 single-precision registers, the cut functions rVR and wVR
 * (slot m * 16 + c * 4 + r for matrix m, column c, row r: lv.q C000 fills
 * slots 0 to 3), the prefix registers VFPU_PFXS, VFPU_PFXT and VFPU_PFXD
 * (control registers 128 to 130), and the condition code VFPU_CC (131,
 * six bits: one per lane, then any and all). VFPU_PFXS and VFPU_PFXT hold
 * the prefix xor 0xE4, its reset value, so a zeroed context is the reset
 * state.
 *
 * Register fields are 7 bits: bits 4..2 the matrix, 1..0 the column of a
 * single (the row it starts from in a row vector), 6..5 the row of a
 * single; for a vector bit 5 says row vector and bit 6 the start (row or
 * column 2 for a pair, 1 for a triple). The size is bits 15 and 7 of the
 * word (S, P, T, Q for 1 to 4 lanes). Every operation reads all of its
 * inputs before it writes, so a destination that overlaps a source sees
 * the old values.
 *
 * Prefixes: VPFXS and VPFXT give each lane a swizzle (bits 2i+1..2i), abs
 * (8+i), constant (12+i: the value abs @ swizzle picks one of 0, 1, 2,
 * 1/2, 3, 1/3, 1/4, 1/6) and negate (16+i); VPFXD a saturation (bits
 * 2i+1..2i: 1 clamps to 0..1, 3 to -1..1) and a write mask (8+i). A
 * prefix stays pending until an arithmetic instruction consumes it,
 * across branches and calls; after it the registers read 0xE4, 0xE4 and
 * 0. Loads, stores, moves, MFVC, MTVC and the VSYNC group leave them.
 *
 * The transcendentals, the conversions and packing, the matrix
 * operations, VROT and VRND are part B, gen/vfpu-b.sail. VRND's state is
 * VFPU_RCX0 to VFPU_RCX7 (control registers 136 to 143): 20 bits each,
 * read as 0x3F800000 or them.
 */

val rVR : bits(7) -> bits(32)
val wVR : (bits(7), bits(32)) -> unit
val MIPS_Cop2Usable : unit -> unit

register VFPU_PFXS : bits(32)
register VFPU_PFXT : bits(32)
register VFPU_PFXD : bits(32)
register VFPU_CC : bits(32)
register VFPU_RCX0 : bits(32)
register VFPU_RCX1 : bits(32)
register VFPU_RCX2 : bits(32)
register VFPU_RCX3 : bits(32)
register VFPU_RCX4 : bits(32)
register VFPU_RCX5 : bits(32)
register VFPU_RCX6 : bits(32)
register VFPU_RCX7 : bits(32)

/** ---- lanes: lane i of a vector is bits 32i+31..32i */
val vfl : (bits(128), int) -> bits(32)
function vfl (v, i) = v[32 * i + 31 .. 32 * i]

/** lane sel of v, chosen by a dynamic value */
val vf_sel : (bits(128), bits(2)) -> bits(32)
function vf_sel (v, sel) =
  if sel == 0b00 then vfl(v, 0) else if sel == 0b01 then vfl(v, 1) else if sel == 0b10 then vfl(v, 2) else vfl(v, 3)

/** ---- addressing: the register of lane i of an n-lane operand v */
val vr_lane : (bits(7), int, int) -> bits(7)
function vr_lane (v, n, i) = {
  let m = v[4 .. 2];
  let a = v[1 .. 0];
  let hi : bits(2) = v[6 .. 5];
  if n == 1 then m @ a @ hi
  else {
    let b6 : bits(2) = zero_extend(v[6 .. 6]);
    let st : bits(2) = if n == 2 then sail_shiftleft(b6, 1) else if n == 3 then b6 else 0b00;
    let k : bits(2) = st + to_bits(2, i);
    let row : bits(2) = zero_extend(v[5 .. 5]);
    if row == 0b01 then m @ k @ a else m @ a @ k
  }
}

val vr_read : (bits(7), int) -> bits(128)
function vr_read (v, n) = {
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to n - 1) {
    r[32 * i + 31 .. 32 * i] = rVR(vr_lane(v, n, i))
  };
  r
}

/** ---- the source prefixes */
val vp_const : bits(3) -> bits(32)
function vp_const (k) =
  if k == 0b000 then 0x00000000
  else if k == 0b001 then 0x3F800000
  else if k == 0b010 then 0x40000000
  else if k == 0b011 then 0x3F000000
  else if k == 0b100 then 0x40400000
  else if k == 0b101 then 0x3EAAAAAB
  else if k == 0b110 then 0x3E800000
  else 0x3E2AAAAB

val vp_src : (bits(32), bits(128), int) -> bits(128)
function vp_src (p, x, n) = {
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to n - 1) {
    let sw = p[2 * i + 1 .. 2 * i];
    let ab = p[8 + i];
    let v0 = vf_sel(x, sw);
    let v1 = if ab == bitone then v0 & 0x7FFFFFFF else v0;
    let v2 = if p[12 + i] == bitone then vp_const(ab @ sw) else v1;
    let v3 = if p[16 + i] == bitone then v2 ^ 0x80000000 else v2;
    r[32 * i + 31 .. 32 * i] = v3
  };
  r
}

/** a swizzle that names a lane past the operation's size, in a lane that
   is not a constant, makes the whole result zero (cpu/vfpu/prefix_ctrl) */
val vp_bad : (bits(32), int) -> bool
function vp_bad (p, n) = {
  var bad : bool = false;
  foreach (i from 0 to n - 1) {
    if (p[12 + i] == bitzero) & (n <= unsigned(p[2 * i + 1 .. 2 * i])) then bad = true
  };
  bad
}

/** ---- the destination prefix: saturation and write mask; a NaN passes
   a saturation unchanged */
val vp_sat : (bits(2), bits(32)) -> bits(32)
function vp_sat (k, x) =
  if fp_nan(x) then x
  else if k == 0b01 then {
    if x[31] == bitone then 0x00000000
    else if 0x3F800000 <_u x then 0x3F800000
    else x
  } else if k == 0b11 then {
    if 0x3F800000 <_u (x & 0x7FFFFFFF) then (x & 0x80000000) | 0x3F800000 else x
  } else x

val vr_write : (bits(7), int, bits(128), bits(32)) -> unit
function vr_write (v, n, x, p) = {
  foreach (i from 0 to n - 1) {
    if p[8 + i] == bitzero then wVR(vr_lane(v, n, i), vp_sat(p[2 * i + 1 .. 2 * i], vfl(x, i)))
  }
}

/** an arithmetic instruction consumes the prefixes */
val vp_done : unit -> unit
function vp_done () = {
  VFPU_PFXS = 0x00000000;
  VFPU_PFXT = 0x00000000;
  VFPU_PFXD = 0x00000000
}

/** ---- one lane's arithmetic: IEEE single precision through the cut, a
   denormal operand or result is zero of its sign, and every NaN result is
   0x7F800001, negative for a product or quotient of operands of unlike
   signs (cpu/vfpu/nan_gen) */
val vf_dz : bits(32) -> bits(32)
function vf_dz (x) = if x[30 .. 23] == 0x00 then x & 0x80000000 else x

val vf : (bits(6), bits(32), bits(32)) -> bits(32)
function vf (op, a, b) = {
  let r = vf_dz(fq(op, 0b10000, vf_dz(a), vf_dz(b)));
  let sg : bits(32) = if (op == 0b000010) | (op == 0b000011) then (a ^ b) & 0x80000000 else 0x00000000;
  if fp_nan(r) then sg | 0x7F800001 else r
}

val vf_add : (bits(32), bits(32)) -> bits(32)
function vf_add (a, b) = vf(0b000000, a, b)

val vf_mul : (bits(32), bits(32)) -> bits(32)
function vf_mul (a, b) = vf(0b000010, a, b)

/** VMIN and VMAX order by sign and magnitude (fp_key: a NaN is past the
   infinity of its sign), with a denormal as zero; on a tie, the two zeros
   included, the result is t (cpu/vfpu/minmax_tie) */
val vf_lt : (bits(32), bits(32)) -> bool
function vf_lt (a, b) = (~(fp_nan(a) | fp_nan(b))) & (fp_key(a) <_s fp_key(b))

val vf_eq : (bits(32), bits(32)) -> bool
function vf_eq (a, b) = (~(fp_nan(a) | fp_nan(b))) & (fp_key(a) == fp_key(b))

/** VCMP's condition c over a and b: 0 FL, 1 EQ, 2 LT, 3 LE, 4 TR, 5 NE, 6
   GE, 7 GT, 8 EZ, 9 EN, 10 EI, 11 ES, 12 NZ, 13 NN, 14 NI, 15 NS */
val vf_cmp : (bits(4), bits(32), bits(32)) -> bool
function vf_cmp (c, a, b) = {
  let r : bool =
    if c[3] == bitzero then {
      if c[1 .. 0] == 0b00 then false
      else if c[1 .. 0] == 0b01 then vf_eq(a, b)
      else if c[1 .. 0] == 0b10 then vf_lt(a, b)
      else vf_lt(a, b) | vf_eq(a, b)
    } else {
      if c[1 .. 0] == 0b00 then fp_zero(a)
      else if c[1 .. 0] == 0b01 then fp_nan(a)
      else if c[1 .. 0] == 0b10 then fp_inf(a)
      else fp_nan(a) | fp_inf(a)
    };
  if c[2] == bitone then ~(r) else r
}

/** ---- VCST's constants */
val vf_cst : bits(5) -> bits(32)
function vf_cst (k) = match k {
  0b00001 => 0x7F7FFFFF,
  0b00010 => 0x3FB504F3,
  0b00011 => 0x3F3504F3,
  0b00100 => 0x3F906EBB,
  0b00101 => 0x3F22F983,
  0b00110 => 0x3EA2F983,
  0b00111 => 0x3F490FDB,
  0b01000 => 0x3FC90FDB,
  0b01001 => 0x40490FDB,
  0b01010 => 0x402DF854,
  0b01011 => 0x3FB8AA3B,
  0b01100 => 0x3EDE5BD9,
  0b01101 => 0x3F317218,
  0b01110 => 0x40135D8E,
  0b01111 => 0x40C90FDB,
  0b10000 => 0x3F060A92,
  0b10001 => 0x3E9A209B,
  0b10010 => 0x40549A78,
  0b10011 => 0x3F5DB3D7,
  _ => 0x00000000
}

/** ---- VFIM's half: a denormal half is zero of its sign, an infinity or
   NaN keeps the half's mantissa bits as they are */
val vf_half : bits(16) -> bits(32)
function vf_half (h) = {
  let s : bits(32) = if h[15] == bitone then 0x80000000 else 0x00000000;
  let e = h[14 .. 10];
  let m : bits(32) = zero_extend(h[9 .. 0]);
  if e == 0b00000 then s
  else if e == 0b11111 then s | 0x7F800000 | m
  else {
    let fe : bits(32) = zero_extend(e) + 0x00000070;
    s | sail_shiftleft(fe, 23) | sail_shiftleft(m, 13)
  }
}

/** ---- loads and stores (op: 0 LV.S, 1 SV.S, 2 LV.Q, 3 SV.Q, 4 LVL.Q, 5
   LVR.Q, 6 SVL.Q, 7 SVR.Q); the offset counts words */
union clause ast = AL_VMem : (bits(3), regno, bits(7), bits(14))
function clause decode (0b110010 @ base : regno @ vl : bits(5) @ imm : bits(14) @ vh : bits(2)) = Some(AL_VMem(0b000, base, vh @ vl, imm))
function clause decode (0b111010 @ base : regno @ vl : bits(5) @ imm : bits(14) @ vh : bits(2)) = Some(AL_VMem(0b001, base, vh @ vl, imm))
function clause decode (0b110110 @ base : regno @ vl : bits(5) @ imm : bits(14) @ 0b0 @ vh : bits(1)) = Some(AL_VMem(0b010, base, 0b0 @ vh @ vl, imm))
function clause decode (0b111110 @ base : regno @ vl : bits(5) @ imm : bits(14) @ 0b0 @ vh : bits(1)) = Some(AL_VMem(0b011, base, 0b0 @ vh @ vl, imm))
function clause decode (0b111110 @ base : regno @ vl : bits(5) @ imm : bits(14) @ 0b1 @ vh : bits(1)) = Some(AL_VMem(0b011, base, 0b0 @ vh @ vl, imm))
function clause decode (0b110101 @ base : regno @ vl : bits(5) @ imm : bits(14) @ 0b0 @ vh : bits(1)) = Some(AL_VMem(0b100, base, 0b0 @ vh @ vl, imm))
function clause decode (0b110101 @ base : regno @ vl : bits(5) @ imm : bits(14) @ 0b1 @ vh : bits(1)) = Some(AL_VMem(0b101, base, 0b0 @ vh @ vl, imm))
function clause decode (0b111101 @ base : regno @ vl : bits(5) @ imm : bits(14) @ 0b0 @ vh : bits(1)) = Some(AL_VMem(0b110, base, 0b0 @ vh @ vl, imm))
function clause decode (0b111101 @ base : regno @ vl : bits(5) @ imm : bits(14) @ 0b1 @ vh : bits(1)) = Some(AL_VMem(0b111, base, 0b0 @ vh @ vl, imm))
function clause execute (AL_VMem(op, base, vt, imm)) = {
  MIPS_Cop2Usable();
  let va : bits(64) = rGPR(base) + sign_extend(imm @ 0b00);
  if op == 0b000 then {
    if va[1 .. 0] != 0b00 then SignalExceptionBadAddr(AdEL, va)
    else {
      let pa = TLBTranslate(va, LoadData);
      wVR(vr_lane(vt, 1, 0), MEMr_wrapper(pa, 4))
    }
  } else if op == 0b001 then {
    if va[1 .. 0] != 0b00 then SignalExceptionBadAddr(AdES, va)
    else {
      let pa = TLBTranslate(va, StoreData);
      MEMw_wrapper(pa, 4, rVR(vr_lane(vt, 1, 0)))
    }
  } else if op == 0b010 then {
    if va[3 .. 0] != 0b0000 then SignalExceptionBadAddr(AdEL, va)
    else {
      let pa = TLBTranslate(va, LoadData);
      let x0 = MEMr_wrapper(pa, 4);
      let x1 = MEMr_wrapper(pa + 4, 4);
      let x2 = MEMr_wrapper(pa + 8, 4);
      let x3 = MEMr_wrapper(pa + 12, 4);
      wVR(vr_lane(vt, 4, 0), x0);
      wVR(vr_lane(vt, 4, 1), x1);
      wVR(vr_lane(vt, 4, 2), x2);
      wVR(vr_lane(vt, 4, 3), x3)
    }
  } else if op == 0b011 then {
    if va[3 .. 0] != 0b0000 then SignalExceptionBadAddr(AdES, va)
    else {
      let pa = TLBTranslate(va, StoreData);
      let x = vr_read(vt, 4);
      MEMw_wrapper(pa, 4, vfl(x, 0));
      MEMw_wrapper(pa + 4, 4, vfl(x, 1));
      MEMw_wrapper(pa + 8, 4, vfl(x, 2));
      MEMw_wrapper(pa + 12, 4, vfl(x, 3))
    }
  } else if va[1 .. 0] != 0b00 then
    SignalExceptionBadAddr(if (op == 0b100) | (op == 0b101) then AdEL else AdES, va)
  else {
    /** j is the word of the address in its quadword: LVL.Q fills lanes
       3-j..3 from the quadword's words 0..j, LVR.Q lanes 0..3-j from
       words j..3; SVL.Q and SVR.Q store the same lanes back */
    let j = va[3 .. 2];
    let ld = (op == 0b100) | (op == 0b101);
    let pa = TLBTranslate(va & 0xFFFFFFFFFFFFFFF0, if ld then LoadData else StoreData);
    let left = (op == 0b100) | (op == 0b110);
    foreach (i from 0 to 3) {
      let w : bits(2) = to_bits(2, i);
      let lane : bits(2) = if left then w + (0b11 - j) else w - j;
      let on = if left then ~(j <_u w) else ~(w <_u j);
      if on then {
        let wo : bits(64) = zero_extend(w);
        let p = pa + sail_shiftleft(wo, 2);
        if ld then {
          let x = MEMr_wrapper(p, 4);
          if lane == 0b00 then wVR(vr_lane(vt, 4, 0), x)
          else if lane == 0b01 then wVR(vr_lane(vt, 4, 1), x)
          else if lane == 0b10 then wVR(vr_lane(vt, 4, 2), x)
          else wVR(vr_lane(vt, 4, 3), x)
        } else MEMw_wrapper(p, 4, vf_sel(vr_read(vt, 4), lane))
      }
    }
  }
}

/** ---- MFV, MFVC, MTV and MTVC: rt and a register, or with bit 7 set a
   control register (128 + the low bits) */
val vc_read : bits(7) -> bits(32)
function vc_read (c) =
  if c == 0b0000000 then VFPU_PFXS ^ 0x000000E4
  else if c == 0b0000001 then VFPU_PFXT ^ 0x000000E4
  else if c == 0b0000010 then VFPU_PFXD
  else if c == 0b0000011 then VFPU_CC
  else if c == 0b0001000 then 0x3F800000 | VFPU_RCX0
  else if c == 0b0001001 then 0x3F800000 | VFPU_RCX1
  else if c == 0b0001010 then 0x3F800000 | VFPU_RCX2
  else if c == 0b0001011 then 0x3F800000 | VFPU_RCX3
  else if c == 0b0001100 then 0x3F800000 | VFPU_RCX4
  else if c == 0b0001101 then 0x3F800000 | VFPU_RCX5
  else if c == 0b0001110 then 0x3F800000 | VFPU_RCX6
  else if c == 0b0001111 then 0x3F800000 | VFPU_RCX7
  else 0x00000000

val vc_write : (bits(7), bits(32)) -> unit
function vc_write (c, v) =
  if c == 0b0000000 then VFPU_PFXS = (v & 0x000FFFFF) ^ 0x000000E4
  else if c == 0b0000001 then VFPU_PFXT = (v & 0x000FFFFF) ^ 0x000000E4
  else if c == 0b0000010 then VFPU_PFXD = v & 0x00000FFF
  else if c == 0b0000011 then VFPU_CC = v & 0x0000003F
  else if c == 0b0001000 then VFPU_RCX0 = v & 0x000FFFFF
  else if c == 0b0001001 then VFPU_RCX1 = v & 0x000FFFFF
  else if c == 0b0001010 then VFPU_RCX2 = v & 0x000FFFFF
  else if c == 0b0001011 then VFPU_RCX3 = v & 0x000FFFFF
  else if c == 0b0001100 then VFPU_RCX4 = v & 0x000FFFFF
  else if c == 0b0001101 then VFPU_RCX5 = v & 0x000FFFFF
  else if c == 0b0001110 then VFPU_RCX6 = v & 0x000FFFFF
  else if c == 0b0001111 then VFPU_RCX7 = v & 0x000FFFFF

union clause ast = AL_VMove : (bits(2), regno, bits(7))
function clause decode (0b010010 @ 0b00011 @ rt : regno @ 0x00 @ 0b0 @ v : bits(7)) = Some(AL_VMove(0b00, rt, v))
function clause decode (0b010010 @ 0b00011 @ rt : regno @ 0x00 @ 0b1 @ v : bits(7)) = Some(AL_VMove(0b01, rt, v))
function clause decode (0b010010 @ 0b00111 @ rt : regno @ 0x00 @ 0b0 @ v : bits(7)) = Some(AL_VMove(0b10, rt, v))
function clause decode (0b010010 @ 0b00111 @ rt : regno @ 0x00 @ 0b1 @ v : bits(7)) = Some(AL_VMove(0b11, rt, v))
function clause execute (AL_VMove(op, rt, v)) = {
  MIPS_Cop2Usable();
  match op {
    0b00 => wGPR(rt) = sign_extend(rVR(vr_lane(v, 1, 0))),
    0b01 => wGPR(rt) = sign_extend(vc_read(v)),
    0b10 => wVR(vr_lane(v, 1, 0), rGPR(rt)[31 .. 0]),
    _ => vc_write(v, rGPR(rt)[31 .. 0])
  }
}

/** ---- VMFVC vd, control and VMTVC control, vs: a single register and a
   control register, inside the VFPU */
union clause ast = AL_VMvc : (bool, bits(8), bits(7))
function clause decode (0b110100 @ 0b00 @ 0x50 @ c : bits(8) @ 0b0 @ vd : bits(7)) = Some(AL_VMvc(false, c, vd))
function clause decode (0b110100 @ 0b00 @ 0x51 @ 0b0 @ vs : bits(7) @ c : bits(8)) = Some(AL_VMvc(true, c, vs))
function clause execute (AL_VMvc(to_ctrl, c, v)) = {
  MIPS_Cop2Usable();
  if to_ctrl then {
    if c[7] == bitone then vc_write(c[6 .. 0], rVR(vr_lane(v, 1, 0)))
  } else wVR(vr_lane(v, 1, 0), if c[7] == bitone then vc_read(c[6 .. 0]) else 0x00000000)
}

/** ---- BVF, BVT, BVFL and BVTL: CC bit imm3 (bits 6 and 7 read 0) */
union clause ast = AL_VBC : (bits(3), bit, bool, imm16)
function clause decode (0b010010 @ 0b01000 @ cc : bits(3) @ 0b00 @ imm : imm16) = Some(AL_VBC(cc, bitzero, false, imm))
function clause decode (0b010010 @ 0b01000 @ cc : bits(3) @ 0b01 @ imm : imm16) = Some(AL_VBC(cc, bitone, false, imm))
function clause decode (0b010010 @ 0b01000 @ cc : bits(3) @ 0b10 @ imm : imm16) = Some(AL_VBC(cc, bitzero, true, imm))
function clause decode (0b010010 @ 0b01000 @ cc : bits(3) @ 0b11 @ imm : imm16) = Some(AL_VBC(cc, bitone, true, imm))
function clause execute (AL_VBC(cc, tf, likely, imm)) = {
  MIPS_Cop2Usable();
  if (InBranchDelay) then SignalException(ResI);
  let c : bits(8) = VFPU_CC[7 .. 0] & 0x3F;
  if (c[unsigned(cc)] == tf) then {
    let offset : bits(64) = (sign_extend(imm @ 0b00) + 4) in
    execute_branch(PC + offset)
  } else {
    if (likely) then NextPC = PC + 8 else NextInBranchDelay = 0b1
  }
}

/** ---- VPFXS, VPFXT and VPFXD */
union clause ast = AL_VPfx : (bits(2), bits(24))
function clause decode (0b110111 @ 0b00 @ imm : bits(24)) = Some(AL_VPfx(0b00, imm))
function clause decode (0b110111 @ 0b01 @ imm : bits(24)) = Some(AL_VPfx(0b01, imm))
function clause decode (0b110111 @ 0b10 @ imm : bits(24)) = Some(AL_VPfx(0b10, imm))
function clause execute (AL_VPfx(k, imm)) = {
  MIPS_Cop2Usable();
  let v : bits(32) = zero_extend(imm);
  if k == 0b00 then VFPU_PFXS = (v & 0x000FFFFF) ^ 0x000000E4
  else if k == 0b01 then VFPU_PFXT = (v & 0x000FFFFF) ^ 0x000000E4
  else VFPU_PFXD = v & 0x00000FFF
}

/** ---- VIIM and VFIM: a 16-bit integer or half to a single register */
union clause ast = AL_VImm : (bool, bits(7), bits(16))
function clause decode (0b110111 @ 0b11 @ 0b0 @ vt : bits(7) @ imm : bits(16)) = Some(AL_VImm(false, vt, imm))
function clause decode (0b110111 @ 0b11 @ 0b1 @ vt : bits(7) @ imm : bits(16)) = Some(AL_VImm(true, vt, imm))
function clause execute (AL_VImm(half, vt, imm)) = {
  MIPS_Cop2Usable();
  let pd = VFPU_PFXD;
  let x : bits(32) = if half then vf_half(imm) else fq(0b100000, 0b10100, sign_extend(imm), 0x00000000);
  vr_write(vt, 1, zero_extend(x), pd);
  vp_done()
}

/** ---- VSYNC, VNOP and VFLUSH: no effect on this model */
union clause ast = AL_VSync : bits(16)
function clause decode (0b111111 @ 0b1111111111 @ imm : bits(16)) = Some(AL_VSync(imm))
function clause execute (AL_VSync(imm)) = ()

/** ---- the arithmetic: (operation, vt, vs, vd, size) with size bits 15 and
   7 of the word; VCMP's condition is in vd, VCST's constant in vt, and
   VCMOV's true-false bit and CC bit in vt */
union clause ast = AL_VOp : (bits(6), bits(7), bits(7), bits(7), bits(2))
function clause decode (0b011000 @ 0b000 @ vt : bits(7) @ s1 : bits(1) @ vs : bits(7) @ s0 : bits(1) @ vd : bits(7)) = Some(AL_VOp(0b000000, vt, vs, vd, s1 @ s0))
function clause decode (0b011000 @ 0b001 @ vt : bits(7) @ s1 : bits(1) @ vs : bits(7) @ s0 : bits(1) @ vd : bits(7)) = Some(AL_VOp(0b000001, vt, vs, vd, s1 @ s0))
function clause decode (0b011000 @ 0b111 @ vt : bits(7) @ s1 : bits(1) @ vs : bits(7) @ s0 : bits(1) @ vd : bits(7)) = Some(AL_VOp(0b000010, vt, vs, vd, s1 @ s0))
function clause decode (0b011001 @ 0b000 @ vt : bits(7) @ s1 : bits(1) @ vs : bits(7) @ s0 : bits(1) @ vd : bits(7)) = Some(AL_VOp(0b000011, vt, vs, vd, s1 @ s0))
function clause decode (0b011001 @ 0b001 @ vt : bits(7) @ s1 : bits(1) @ vs : bits(7) @ s0 : bits(1) @ vd : bits(7)) = Some(AL_VOp(0b000100, vt, vs, vd, s1 @ s0))
function clause decode (0b011001 @ 0b010 @ vt : bits(7) @ s1 : bits(1) @ vs : bits(7) @ s0 : bits(1) @ vd : bits(7)) = Some(AL_VOp(0b000101, vt, vs, vd, s1 @ s0))
function clause decode (0b011001 @ 0b100 @ vt : bits(7) @ s1 : bits(1) @ vs : bits(7) @ s0 : bits(1) @ vd : bits(7)) = Some(AL_VOp(0b000110, vt, vs, vd, s1 @ s0))
function clause decode (0b011001 @ 0b101 @ vt : bits(7) @ 0b1 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VOp(0b000111, vt, vs, vd, 0b10))
function clause decode (0b011001 @ 0b110 @ vt : bits(7) @ 0b0 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VOp(0b001000, vt, vs, vd, 0b01))
function clause decode (0b011011 @ 0b000 @ vt : bits(7) @ s1 : bits(1) @ vs : bits(7) @ s0 : bits(1) @ 0b000 @ c : bits(4)) = Some(AL_VOp(0b001001, vt, vs, 0b000 @ c, s1 @ s0))
function clause decode (0b011011 @ 0b010 @ vt : bits(7) @ s1 : bits(1) @ vs : bits(7) @ s0 : bits(1) @ vd : bits(7)) = Some(AL_VOp(0b001010, vt, vs, vd, s1 @ s0))
function clause decode (0b011011 @ 0b011 @ vt : bits(7) @ s1 : bits(1) @ vs : bits(7) @ s0 : bits(1) @ vd : bits(7)) = Some(AL_VOp(0b001011, vt, vs, vd, s1 @ s0))
function clause decode (0b011011 @ 0b101 @ vt : bits(7) @ s1 : bits(1) @ vs : bits(7) @ s0 : bits(1) @ vd : bits(7)) = Some(AL_VOp(0b001100, vt, vs, vd, s1 @ s0))
function clause decode (0b011011 @ 0b110 @ vt : bits(7) @ s1 : bits(1) @ vs : bits(7) @ s0 : bits(1) @ vd : bits(7)) = Some(AL_VOp(0b001101, vt, vs, vd, s1 @ s0))
function clause decode (0b011011 @ 0b111 @ vt : bits(7) @ s1 : bits(1) @ vs : bits(7) @ s0 : bits(1) @ vd : bits(7)) = Some(AL_VOp(0b001110, vt, vs, vd, s1 @ s0))
function clause decode (0b110100 @ 0b00 @ 0x00 @ s1 : bits(1) @ vs : bits(7) @ s0 : bits(1) @ vd : bits(7)) = Some(AL_VOp(0b010000, 0b0000000, vs, vd, s1 @ s0))
function clause decode (0b110100 @ 0b00 @ 0x01 @ s1 : bits(1) @ vs : bits(7) @ s0 : bits(1) @ vd : bits(7)) = Some(AL_VOp(0b010001, 0b0000000, vs, vd, s1 @ s0))
function clause decode (0b110100 @ 0b00 @ 0x02 @ s1 : bits(1) @ vs : bits(7) @ s0 : bits(1) @ vd : bits(7)) = Some(AL_VOp(0b010010, 0b0000000, vs, vd, s1 @ s0))
function clause decode (0b110100 @ 0b00 @ 0x03 @ s1 : bits(1) @ 0b0000000 @ s0 : bits(1) @ vd : bits(7)) = Some(AL_VOp(0b010011, 0b0000000, 0b0000000, vd, s1 @ s0))
function clause decode (0b110100 @ 0b00 @ 0x04 @ s1 : bits(1) @ vs : bits(7) @ s0 : bits(1) @ vd : bits(7)) = Some(AL_VOp(0b010100, 0b0000000, vs, vd, s1 @ s0))
function clause decode (0b110100 @ 0b00 @ 0x05 @ s1 : bits(1) @ vs : bits(7) @ s0 : bits(1) @ vd : bits(7)) = Some(AL_VOp(0b010101, 0b0000000, vs, vd, s1 @ s0))
function clause decode (0b110100 @ 0b00 @ 0x06 @ s1 : bits(1) @ 0b0000000 @ s0 : bits(1) @ vd : bits(7)) = Some(AL_VOp(0b010110, 0b0000000, 0b0000000, vd, s1 @ s0))
function clause decode (0b110100 @ 0b00 @ 0x07 @ s1 : bits(1) @ 0b0000000 @ s0 : bits(1) @ vd : bits(7)) = Some(AL_VOp(0b010111, 0b0000000, 0b0000000, vd, s1 @ s0))
function clause decode (0b110100 @ 0b00 @ 0x4A @ s1 : bits(1) @ vs : bits(7) @ s0 : bits(1) @ vd : bits(7)) = Some(AL_VOp(0b011000, 0b0000000, vs, vd, s1 @ s0))
function clause decode (0b110100 @ 0b00 @ 0x46 @ s1 : bits(1) @ vs : bits(7) @ s0 : bits(1) @ vd : bits(7)) = Some(AL_VOp(0b011001, 0b0000000, vs, vd, s1 @ s0))
function clause decode (0b110100 @ 0b00 @ 0x47 @ s1 : bits(1) @ vs : bits(7) @ s0 : bits(1) @ vd : bits(7)) = Some(AL_VOp(0b011010, 0b0000000, vs, vd, s1 @ s0))
function clause decode (0b110100 @ 0b00 @ 0b011 @ k : bits(5) @ s1 : bits(1) @ 0b0000000 @ s0 : bits(1) @ vd : bits(7)) = Some(AL_VOp(0b011011, 0b00 @ k, 0b0000000, vd, s1 @ s0))
function clause decode (0b110100 @ 0b10 @ 0b1010 @ tf : bits(1) @ cc : bits(3) @ s1 : bits(1) @ vs : bits(7) @ s0 : bits(1) @ vd : bits(7)) = Some(AL_VOp(0b011100, 0b000 @ tf @ cc, vs, vd, s1 @ s0))
function clause decode (0b111100 @ 0b101 @ vt : bits(7) @ 0b1 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VOp(0b011101, vt, vs, vd, 0b10))
function clause execute (AL_VOp(op, vt, vs, vd, sz)) = {
  MIPS_Cop2Usable();
  let n = unsigned(sz) + 1;
  let ps0 = VFPU_PFXS ^ 0x000000E4;
  let pt0 = VFPU_PFXT ^ 0x000000E4;
  let pd = VFPU_PFXD;
  /** the prefixes an operation forces or ignores: VDIV and VCRSP read
     their sources plain, VCRS swizzles s by y, z, x and t by z, x, y,
     VSCL swizzles t by x in every lane, VABS and VNEG set the abs or the
     negate bits of s, VCRSP and VSAT0 and VSAT1 saturate as they are
     (cpu/vfpu/prefix_consume) */
  let plain = (op == 0b000010) | (op == 0b011101);
  let ps : bits(32) =
    if plain then 0x000000E4
    else if op == 0b000111 then (ps0 & 0xFFFFFF00) | 0x00000009
    else if op == 0b010001 then ps0 | 0x00000F00
    else if op == 0b010010 then ps0 | 0x000F0000
    else ps0;
  let pt : bits(32) =
    if plain then 0x000000E4
    else if op == 0b000111 then (pt0 & 0xFFFFFF00) | 0x00000012
    else if op == 0b000101 then pt0 & 0xFFFFFF00
    else pt0;
  let pd2 : bits(32) =
    if op == 0b011101 then 0x00000000
    else if (op == 0b010100) | (op == 0b010101) then pd & 0x00000F00
    else pd;
  let one = 0x3F800000;
  if op == 0b001001 then {
    /** VCMP: CC bit i per lane, bit 4 any, bit 5 all */
    let s = vp_src(ps, vr_read(vs, n), n);
    let t = vp_src(pt, vr_read(vt, n), n);
    var cc : bits(6) = 0b000000;
    var any : bool = false;
    var all : bool = true;
    foreach (i from 0 to n - 1) {
      let c = vf_cmp(vd[3 .. 0], vfl(s, i), vfl(t, i));
      if c then cc[i] = bitone;
      any = any | c;
      all = all & c
    };
    if any then cc[4] = bitone;
    if all then cc[5] = bitone;
    VFPU_CC = zero_extend(cc)
  } else if op == 0b011100 then {
    /** VCMOVT and VCMOVF: CC bit imm3, or with imm3 6 bit i per lane */
    let s = vp_src(ps, vr_read(vs, n), n);
    let d = vr_read(vd, n);
    let tf = vt[3];
    let cb = vt[2 .. 0];
    let c = VFPU_CC;
    var r : bits(128) = d;
    foreach (i from 0 to n - 1) {
      let b = if cb == 0b110 then c[i] else if cb == 0b111 then bitzero else c[unsigned(cb)];
      if b != tf then r[32 * i + 31 .. 32 * i] = vfl(s, i)
    };
    vr_write(vd, n, r, pd)
  } else if (op == 0b010011) | (op == 0b010110) | (op == 0b010111) | (op == 0b011011) then {
    /** VIDT, VZERO, VONE and VCST; the first three pass their constants
       through the source prefix */
    var r : bits(128) = sail_zeros(128);
    foreach (i from 0 to n - 1) {
      let x : bits(32) =
        if op == 0b010011 then (if to_bits(2, i) == (vd[1 .. 0] & (if n == 2 then 0b01 else 0b11)) then one else 0x00000000)
        else if op == 0b010110 then 0x00000000
        else if op == 0b010111 then one
        else vf_cst(vt[4 .. 0]);
      r[32 * i + 31 .. 32 * i] = x
    };
    let rs = if op == 0b011011 then r else vp_src(ps, r, n);
    vr_write(vd, n, rs, pd)
  } else if (op == 0b000100) | (op == 0b000110) | (op == 0b001000) | (op == 0b011001) | (op == 0b011010) then {
    /** VDOT, VHDP, VDET, VFAD and VAVG: a single result. A lane past the
       size takes part when the S prefix makes it a constant (and the T
       prefix too, but for VFAD and VAVG): its product, or for the sums
       its value, is added (cpu/vfpu/prefix_lanes) */
    let sum = (op == 0b011001) | (op == 0b011010);
    let s0 = vp_src(ps, vr_read(vs, n), 4);
    let s = if op == 0b000110 then {
      var h = s0;
      h[32 * (n - 1) + 31 .. 32 * (n - 1)] = one;
      h
    } else s0;
    let t = if sum then sail_zeros(128) else vp_src(pt, vr_read(vt, n), 4);
    var acc : bits(32) = 0x00000000;
    if op == 0b001000 then
      acc = vf(0b000001, vf_mul(vfl(s, 0), vfl(t, 1)), vf_mul(vfl(s, 1), vfl(t, 0)))
    else if sum then {
      acc = vfl(s, 0);
      foreach (i from 1 to n - 1) { acc = vf_add(acc, vfl(s, i)) }
    } else {
      acc = vf_mul(vfl(s, 0), vfl(t, 0));
      foreach (i from 1 to n - 1) { acc = vf_add(acc, vf_mul(vfl(s, i), vfl(t, i))) }
    };
    foreach (i from n to 3) {
      if (ps[12 + i] == bitone) & (sum | (pt[12 + i] == bitone)) then
        acc = vf_add(acc, if sum then vfl(s, i) else vf_mul(vfl(s, i), vfl(t, i)))
    };
    if op == 0b011010 then acc = vf(0b000011, acc, fq(0b100000, 0b10100, to_bits(32, n), 0x00000000));
    vr_write(vd, 1, zero_extend(acc), pd)
  } else {
    let s = vp_src(ps, vr_read(vs, n), n);
    let tv = if op == 0b000101 then {
      let t1 = vr_read(vt, 1);
      vfl(t1, 0) @ vfl(t1, 0) @ vfl(t1, 0) @ vfl(t1, 0)
    } else vr_read(vt, n);
    let t = vp_src(pt, tv, n);
    var r : bits(128) = sail_zeros(128);
    if op == 0b011101 then {
      r[31 .. 0] = vf(0b000001, vf_mul(vfl(s, 1), vfl(t, 2)), vf_mul(vfl(s, 2), vfl(t, 1)));
      r[63 .. 32] = vf(0b000001, vf_mul(vfl(s, 2), vfl(t, 0)), vf_mul(vfl(s, 0), vfl(t, 2)));
      r[95 .. 64] = vf(0b000001, vf_mul(vfl(s, 0), vfl(t, 1)), vf_mul(vfl(s, 1), vfl(t, 0)))
    } else foreach (i from 0 to n - 1) {
      let a = vfl(s, i);
      let b = vfl(t, i);
      let x : bits(32) =
        if op == 0b000000 then vf_add(a, b)
        else if op == 0b000001 then vf(0b000001, a, b)
        else if op == 0b000010 then vf(0b000011, a, b)
        else if (op == 0b000011) | (op == 0b000101) | (op == 0b000111) then vf_mul(a, b)
        else if op == 0b001010 then (if fp_key(vf_dz(a)) <_s fp_key(vf_dz(b)) then a else b)
        else if op == 0b001011 then (if fp_key(vf_dz(b)) <_s fp_key(vf_dz(a)) then a else b)
        else if op == 0b001100 then (if vf_lt(a, b) then 0xBF800000 else if vf_lt(b, a) then one else 0x00000000)
        else if op == 0b001101 then (if vf_lt(a, b) | fp_nan(a) | fp_nan(b) then 0x00000000 else one)
        else if op == 0b001110 then (if vf_lt(a, b) then one else 0x00000000)
        else if op == 0b010000 then a
        else if op == 0b010001 then a
        else if op == 0b010010 then a
        else if op == 0b010100 then vp_sat(0b01, a)
        else if op == 0b010101 then vp_sat(0b11, a)
        else (if fp_zero(vf_dz(a)) then 0x00000000 else (a & 0x80000000) | one);
      r[32 * i + 31 .. 32 * i] = x
    };
    let bad = vp_bad(ps, n) | ((op != 0b010000) & (op != 0b010001) & (op != 0b010010) & (op != 0b010100) & (op != 0b010101) & (op != 0b011000) & vp_bad(pt, n));
    vr_write(vd, n, if bad then sail_zeros(128) else r, pd2)
  };
  vp_done()
}
