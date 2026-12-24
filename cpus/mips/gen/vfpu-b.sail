/** The Allegrex VFPU, part B: an overlay of our own, loaded after
 * gen/vfpu.sail, whose lanes, addressing, prefixes and lane arithmetic it
 * uses. It adds the transcendental unit, the conversions and packing, the
 * matrix operations and VROT.
 *
 * Copyright (c) relift contributors, MIT. Facts only: the encodings are
 * those pspdev's binutils assembles for -march=allegrex, and the results
 * at the edges are those the console records in pspautotests' cpu/vfpu
 * expected files (numbers only; nothing of that suite is copied). Known
 * answers: cpus/mips/tests/allegrex_vfpu_b.rs.
 *
 * The transcendentals are not IEEE operations on the console. This model
 * computes each in double precision (a reduction to a short interval and
 * a series there) and rounds once to single, so it gives the nearest
 * single of the exact value; the console's results differ from it in the
 * last bits for some inputs (README, Allegrex).
 *
 * A matrix register names its first vector and the size: the matrix's
 * vector j is the register with the column (or for a transposed matrix,
 * the row) bits 1..0 plus j, so M100 is the columns C100 to C130 and E100
 * the rows R100 to R103.
 */

/** ---- double precision through the cut */
val vt_ds : bits(64) -> bits(32)
function vt_ds (d) = MIPS_Fp(0b100000, 0b10001, d, sail_zeros(64))[31 .. 0]

val vt_wd : bits(32) -> bits(64)
function vt_wd (k) = fw(fq(0b100000, 0b10100, k, 0x00000000))

val vt_psin : bits(64) -> bits(64)
function vt_psin (z) = {
  var a : bits(64) = 0xBE06FADB9F155740;
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3E6E8F434D018D5F);
  a = fd2(0b000000, fd2(0b000010, a, z), 0xBECE3074FDE8871C);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3F250783487EE77F);
  a = fd2(0b000000, fd2(0b000010, a, z), 0xBF732D2CCE62BD84);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3FB466BC6775AAE1);
  a = fd2(0b000000, fd2(0b000010, a, z), 0xBFE4ABBCE625BE52);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3FF921FB54442D18);
  a
}

val vt_pcos : bits(64) -> bits(64)
function vt_pcos (z) = {
  var a : bits(64) = 0x3DD20C62C2F2D7F1;
  a = fd2(0b000000, fd2(0b000010, a, z), 0xBE3B6E24F44B128B);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3E9F9D38A3763CBE);
  a = fd2(0b000000, fd2(0b000010, a, z), 0xBEFA6D1F2A204A89);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3F4E1F506891BAB8);
  a = fd2(0b000000, fd2(0b000010, a, z), 0xBF955D3C7E3CBFF9);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3FD03C1F081B5AC3);
  a = fd2(0b000000, fd2(0b000010, a, z), 0xBFF3BD3CC9BE45DE);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3FF0000000000000);
  a
}

val vt_pexp : bits(64) -> bits(64)
function vt_pexp (z) = {
  var a : bits(64) = 0x3C598444B41C25A3;
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3CA38E89AE79F8B1);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3CEC36E843B0401E);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3D3314964D5878A7);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3D7816193166D0F7);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3DBC3BD650FC2983);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3DFE8CAC7351BB22);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3E3E4CF5158B8EC7);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3E7B5253D395E7C1);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3EB62C0223A5C822);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3EEFFCBFC588B0C5);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3F2430912F86C786);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3F55D87FE78A6730);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3F83B2AB6FBA4E77);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3FAC6B08D704A0BF);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3FCEBFBDFF82C58E);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3FE62E42FEFA39EF);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3FF0000000000000);
  a
}

val vt_plog : bits(64) -> bits(64)
function vt_plog (z) = {
  var a : bits(64) = 0x3FC00ECD7E080215;
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3FC1964EC6FC9491);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3FC3703C1F4D0FFE);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3FC5B9AC9B743F0D);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3FC89F3B1694CFFE);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3FCC68F568D31761);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3FD0C9A84994022D);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3FD484B13D7C02A9);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3FDA61762A7ADED9);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3FE2776C50EF9BFF);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3FEEC709DC3A03FD);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x40071547652B82FE);
  a
}

val vt_pasin : bits(64) -> bits(64)
function vt_pasin (z) = {
  var a : bits(64) = 0x3F59F744ABF9B8FC;
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3F5BB8FC1343C257);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3F5DAFCCB91CAB8E);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3F5FE4ECB2C65247);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3F6131DDB1ACBA69);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3F629D346F2EEC95);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3F643D6E4DD8535F);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3F661DFC69C06DEA);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3F684DB422286E1F);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3F6AE01FC6CCD2AA);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3F6DEF75375537E7);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3F70CFCC45FCA89C);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3F73116F30E47F5D);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3F75E0EB8D6EAA83);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3F79744E53B48524);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3F7E1F567DA15CE4);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3F8235134885F19C);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3F869FDE663C674D);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3F8D2B33E303D376);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3F93CE52A3A09F63);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3F9D1A452F204304);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3FA8723A1D588A36);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3FBB2995E7B7B603);
  a = fd2(0b000000, fd2(0b000010, a, z), 0x3FE45F306DC9C883);
  a
}


/** the transcendental unit's precision: the double d cut toward zero to
   22 mantissa bits, and with fix also to a multiple of 2^-28; a result
   in the denormal range is zero of its sign */
val vt_cut : (bits(64), bool) -> bits(32)
function vt_cut (d, fix) = {
  let e : bits(64) = zero_extend(d[62 .. 52]);
  let n : int = if fix & (e <_u 0x00000000000003F9) then 1047 - unsigned(e) else 31;
  let c = if fix & (e <_u 0x00000000000003E3) then d & 0x8000000000000000 else d & (0xFFFFFFFFFFFFFFFF << n);
  vf_dz(vt_ds(c))
}

/** sin of x quarter turns, or with c its cosine: the nearest integer k
   of x leaves r = x - k in -1/2..1/2, cut toward zero to a multiple of
   2^-23; k's low bits pick sin or cos of r and the sign. From 2^23 up x
   is an integer and r its sign's zero */
val vt_sin : (bits(32), bool) -> bits(32)
function vt_sin (x0, c) = {
  let x = vf_dz(x0);
  let big = ~(x[30 .. 23] <_u 0x96);
  let k0 = fq(0b001100, 0b10000, x, 0x00000000);
  let kb : bits(2) =
    if x[30 .. 23] == 0x96 then x[1 .. 0]
    else if x[30 .. 23] == 0x97 then x[0 .. 0] @ 0b0
    else 0b00;
  let k2 : bits(2) = if big then (if x[31] == bitone then 0b00 - kb else kb) else k0[1 .. 0];
  let r0 = fq(0b000001, 0b10000, x, fq(0b100000, 0b10100, k0, 0x00000000));
  let rq = vf_mul(fq(0b100000, 0b10100, fq(0b001101, 0b10000, vf_mul(r0, 0x4B000000), 0x00000000), 0x00000000), 0x34000000);
  let r = if big | fp_zero(rq) then x & 0x80000000 else rq;
  let q : bits(2) = k2 + (if c then 0b01 else 0b00);
  let rd = fw(r);
  let z = fd2(0b000010, rd, rd);
  let v = if q[0] == bitone then vt_pcos(z) else fd2(0b000010, rd, vt_psin(z));
  let w = if q[1] == bitone then v ^ 0x8000000000000000 else v;
  vt_cut(w, true)
}

/** 2 to the x: x's floor k and the fraction f in 0..1, 2^f by its series,
   k added to the double's exponent */
val vt_exp2 : bits(32) -> bits(32)
function vt_exp2 (x) = {
  let k = fq(0b001111, 0b10000, x, 0x00000000);
  let f = fq(0b000001, 0b10000, x, fq(0b100000, 0b10100, k, 0x00000000));
  let p = vt_pexp(fw(f));
  let k64 : bits(64) = sign_extend(k);
  if ~(k <_s 0x00000080) then 0x7F800000
  else if k <_s 0xFFFFFF6A then 0x00000000
  else vt_cut(p + sail_shiftleft(k64, 52), false)
}

/** log 2 of x: the exponent e and the mantissa m in 1/sqrt 2..sqrt 2, log2
   m = 2 atanh(z) / ln 2 for z = (m - 1) / (m + 1) */
val vt_log2 : bits(32) -> bits(32)
function vt_log2 (x) = {
  let e0 : bits(32) = zero_extend(x[30 .. 23]) - 0x0000007F;
  let m0 : bits(32) = (x & 0x007FFFFF) | 0x3F800000;
  let big = 0x3FB504F3 <_u m0;
  let m = if big then m0 - 0x00800000 else m0;
  let e = if big then e0 + 0x00000001 else e0;
  let md = fw(m);
  let z = fd2(0b000011, fd2(0b000001, md, 0x3FF0000000000000), fd2(0b000000, md, 0x3FF0000000000000));
  let l = fd2(0b000010, z, vt_plog(fd2(0b000010, z, z)));
  vt_cut(fd2(0b000000, vt_wd(e), l), false)
}

/** asin(x) in quarter turns: the series up to 1/2, above it
   asin y = pi/2 - 2 asin(sqrt((1 - y) / 2)) */
val vt_asin : bits(32) -> bits(32)
function vt_asin (x) = {
  let y = fw(x & 0x7FFFFFFF);
  let hi = 0x3F000000 <_u (x & 0x7FFFFFFF);
  let t = if hi then fd2(0b000100, fd2(0b000010, fd2(0b000001, 0x3FF0000000000000, y), 0x3FE0000000000000), 0x0000000000000000) else y;
  let a = fd2(0b000010, t, vt_pasin(fd2(0b000010, t, t)));
  let b = if hi then fd2(0b000001, 0x3FF0000000000000, fd2(0b000000, a, a)) else a;
  vt_cut(b, true) | (x & 0x80000000)
}

/** ---- one lane of the unary group. A denormal operand is zero of its
   sign; a NaN result is 0x7F800001 with the sign the console gives it
   (that of x for VRCP, VRSQ, VSIN and VASIN, the other one for VNRCP and
   VNSIN, positive for the rest) */
val vt_un : (bits(8), bits(32)) -> bits(32)
function vt_un (op, a) = {
  let one = 0x3F800000;
  let x = vf_dz(a);
  let s = x & 0x80000000;
  let nan = 0x7F800001;
  let xd = fw(x);
  let neg = (x[31] == bitone) & ~(fp_zero(x));
  if (op == 0x10) | (op == 0x18) then {
    let r =
      if fp_nan(x) then s | nan
      else if fp_zero(x) then s | 0x7F800000
      else if fp_inf(x) then s
      else vt_cut(fd2(0b000011, 0x3FF0000000000000, xd), false);
    if op == 0x18 then r ^ 0x80000000 else r
  } else if op == 0x11 then {
    if fp_nan(x) then s | nan
    else if fp_zero(x) then s | 0x7F800000
    else if neg then 0xFF800001
    else if fp_inf(x) then 0x00000000
    else vt_cut(fd2(0b000011, 0x3FF0000000000000, fd2(0b000100, xd, 0x0000000000000000)), false)
  } else if op == 0x16 then {
    if fp_nan(x) | neg then nan
    else if fp_zero(x) then 0x00000000
    else if fp_inf(x) then x
    else vt_cut(fd2(0b000100, xd, 0x0000000000000000), false)
  } else if (op == 0x12) | (op == 0x1A) then {
    let r = if fp_nan(x) | fp_inf(x) then s | nan else vt_sin(x, false);
    if op == 0x1A then r ^ 0x80000000 else r
  } else if op == 0x13 then {
    if fp_nan(x) | fp_inf(x) then nan else vt_sin(x, true)
  } else if (op == 0x14) | (op == 0x1C) then {
    let y = if op == 0x1C then x ^ 0x80000000 else x;
    if fp_nan(y) then nan
    else if fp_inf(y) then (if y[31] == bitone then 0x00000000 else y)
    else vt_exp2(y)
  } else if op == 0x15 then {
    if fp_nan(x) | neg then nan
    else if fp_zero(x) then 0xFF800000
    else if fp_inf(x) then x
    else vt_log2(x)
  } else if op == 0x17 then {
    if fp_nan(x) | (one <_u (x & 0x7FFFFFFF)) then s | nan else vt_asin(x)
  } else if op == 0x44 then vf_add(one, a)
  else a
}

/** ---- packing: the 8-bit and 16-bit integers, the half (VF2H cuts toward
   zero, a NaN keeps the low 10 bits of its mantissa), the colors */
val vt_half : bits(32) -> bits(16)
function vt_half (x) = {
  let s : bits(16) = if x[31] == bitone then 0x8000 else 0x0000;
  let e : bits(32) = zero_extend(x[30 .. 23]);
  let m : bits(32) = zero_extend(x[22 .. 0]);
  let he : bits(32) = e - 0x00000070;
  let v : bits(32) = sail_shiftleft(he, 10) + sail_shiftright(m, 13);
  if x[30 .. 23] == 0xFF then s | 0x7C00 | (m[15 .. 0] & 0x03FF)
  else if e <_u 0x00000071 then s
  else if ~(v <_u 0x00007C00) then s | 0x7C00
  else s | v[15 .. 0]
}

val vt_color : (bits(8), bits(32)) -> bits(16)
function vt_color (op, c) = {
  let r : bits(16) = zero_extend(c[7 .. 0]);
  let g : bits(16) = zero_extend(c[15 .. 8]);
  let b : bits(16) = zero_extend(c[23 .. 16]);
  let a : bits(16) = zero_extend(c[31 .. 24]);
  if op == 0x59 then sail_shiftright(r, 4) | sail_shiftleft(sail_shiftright(g, 4), 4) | sail_shiftleft(sail_shiftright(b, 4), 8) | sail_shiftleft(sail_shiftright(a, 4), 12)
  else if op == 0x5A then sail_shiftright(r, 3) | sail_shiftleft(sail_shiftright(g, 3), 5) | sail_shiftleft(sail_shiftright(b, 3), 10) | sail_shiftleft(sail_shiftright(a, 7), 15)
  else sail_shiftright(r, 3) | sail_shiftleft(sail_shiftright(g, 2), 5) | sail_shiftleft(sail_shiftright(b, 3), 11)
}

/** the 8 (u) or 16 (not u) bits an integer packs to: VI2UC and VI2US take
   bits 30 down of a non-negative value, VI2C and VI2S the top bits */
val vt_narrow : (bits(8), bits(32)) -> bits(16)
function vt_narrow (op, x) =
  if op == 0x3C then (if x[31] == bitone then 0x0000 else zero_extend(x[30 .. 23]))
  else if op == 0x3D then zero_extend(x[31 .. 24])
  else if op == 0x3E then (if x[31] == bitone then 0x0000 else x[30 .. 15])
  else x[31 .. 16]

/** ---- the unary group: (operation, vs, vd, size) */
union clause ast = AL_VUn : (bits(8), bits(7), bits(7), bits(2))
function clause decode (0b110100 @ 0b00 @ 0x10 @ 0b0 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x10, vs, vd, 0b0 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x10 @ 0b0 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x10, vs, vd, 0b0 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x10 @ 0b1 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x10, vs, vd, 0b1 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x10 @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x10, vs, vd, 0b1 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x11 @ 0b0 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x11, vs, vd, 0b0 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x11 @ 0b0 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x11, vs, vd, 0b0 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x11 @ 0b1 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x11, vs, vd, 0b1 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x11 @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x11, vs, vd, 0b1 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x12 @ 0b0 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x12, vs, vd, 0b0 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x12 @ 0b0 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x12, vs, vd, 0b0 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x12 @ 0b1 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x12, vs, vd, 0b1 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x12 @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x12, vs, vd, 0b1 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x13 @ 0b0 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x13, vs, vd, 0b0 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x13 @ 0b0 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x13, vs, vd, 0b0 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x13 @ 0b1 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x13, vs, vd, 0b1 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x13 @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x13, vs, vd, 0b1 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x14 @ 0b0 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x14, vs, vd, 0b0 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x14 @ 0b0 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x14, vs, vd, 0b0 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x14 @ 0b1 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x14, vs, vd, 0b1 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x14 @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x14, vs, vd, 0b1 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x15 @ 0b0 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x15, vs, vd, 0b0 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x15 @ 0b0 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x15, vs, vd, 0b0 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x15 @ 0b1 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x15, vs, vd, 0b1 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x15 @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x15, vs, vd, 0b1 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x16 @ 0b0 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x16, vs, vd, 0b0 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x16 @ 0b0 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x16, vs, vd, 0b0 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x16 @ 0b1 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x16, vs, vd, 0b1 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x16 @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x16, vs, vd, 0b1 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x17 @ 0b0 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x17, vs, vd, 0b0 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x17 @ 0b0 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x17, vs, vd, 0b0 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x17 @ 0b1 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x17, vs, vd, 0b1 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x17 @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x17, vs, vd, 0b1 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x18 @ 0b0 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x18, vs, vd, 0b0 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x18 @ 0b0 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x18, vs, vd, 0b0 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x18 @ 0b1 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x18, vs, vd, 0b1 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x18 @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x18, vs, vd, 0b1 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x1A @ 0b0 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x1A, vs, vd, 0b0 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x1A @ 0b0 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x1A, vs, vd, 0b0 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x1A @ 0b1 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x1A, vs, vd, 0b1 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x1A @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x1A, vs, vd, 0b1 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x1C @ 0b0 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x1C, vs, vd, 0b0 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x1C @ 0b0 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x1C, vs, vd, 0b0 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x1C @ 0b1 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x1C, vs, vd, 0b1 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x1C @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x1C, vs, vd, 0b1 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x32 @ 0b0 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x32, vs, vd, 0b0 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x32 @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x32, vs, vd, 0b1 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x33 @ 0b0 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x33, vs, vd, 0b0 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x33 @ 0b0 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x33, vs, vd, 0b0 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x36 @ 0b0 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x36, vs, vd, 0b0 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x37 @ 0b0 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x37, vs, vd, 0b0 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x38 @ 0b0 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x38, vs, vd, 0b0 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x38 @ 0b0 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x38, vs, vd, 0b0 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x38 @ 0b1 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x38, vs, vd, 0b1 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x38 @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x38, vs, vd, 0b1 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x39 @ 0b0 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x39, vs, vd, 0b0 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x39 @ 0b0 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x39, vs, vd, 0b0 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x39 @ 0b1 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x39, vs, vd, 0b1 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x39 @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x39, vs, vd, 0b1 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x3A @ 0b0 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x3A, vs, vd, 0b0 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x3A @ 0b0 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x3A, vs, vd, 0b0 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x3B @ 0b0 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x3B, vs, vd, 0b0 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x3B @ 0b0 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x3B, vs, vd, 0b0 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x3C @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x3C, vs, vd, 0b1 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x3D @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x3D, vs, vd, 0b1 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x3E @ 0b0 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x3E, vs, vd, 0b0 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x3E @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x3E, vs, vd, 0b1 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x3F @ 0b0 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x3F, vs, vd, 0b0 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x3F @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x3F, vs, vd, 0b1 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x40 @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x40, vs, vd, 0b1 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x41 @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x41, vs, vd, 0b1 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x42 @ 0b0 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x42, vs, vd, 0b0 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x42 @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x42, vs, vd, 0b1 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x43 @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x43, vs, vd, 0b1 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x44 @ 0b0 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x44, vs, vd, 0b0 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x44 @ 0b0 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x44, vs, vd, 0b0 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x44 @ 0b1 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x44, vs, vd, 0b1 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x44 @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x44, vs, vd, 0b1 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x45 @ 0b0 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VUn(0x45, vs, vd, 0b0 @ 0b0))
function clause decode (0b110100 @ 0b00 @ 0x45 @ 0b0 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x45, vs, vd, 0b0 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x48 @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x48, vs, vd, 0b1 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x49 @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x49, vs, vd, 0b1 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x59 @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x59, vs, vd, 0b1 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x5A @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x5A, vs, vd, 0b1 @ 0b1))
function clause decode (0b110100 @ 0b00 @ 0x5B @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VUn(0x5B, vs, vd, 0b1 @ 0b1))
function clause execute (AL_VUn(op, vs, vd, sz)) = {
  MIPS_Cop2Usable();
  let n = unsigned(sz) + 1;
  /** the transcendental unit (VRCP to VREXP2) reads its source without
     the S prefix and writes without the D prefix; VOCP is 1 + s with the
     negate bits of the S prefix set; the packing results take the D
     prefix's saturation as if they were singles (cpu/vfpu/prefix_consume) */
  let tr = ~(op <_u 0x10) & (op <_u 0x1D);
  let ps0 = VFPU_PFXS ^ 0x000000E4;
  let ps = if tr then 0x000000E4 else if op == 0x44 then ps0 | 0x000F0000 else ps0;
  let pd = if tr then 0x00000000 else VFPU_PFXD;
  let s = vp_src(ps, vr_read(vs, n), n);
  let one = 0x3F800000;
  var r : bits(128) = sail_zeros(128);
  var m : int = n;
  if (op == 0x40) | (op == 0x41) | (op == 0x48) | (op == 0x49) then {
    /** VSRT1 and VSRT3 order the pairs (x, y) and (z, w), VSRT2 and VSRT4
       the pairs (x, w) and (y, z) outside in; VSRT3 and VSRT4 descending */
    let outer = (op == 0x41) | (op == 0x49);
    let up = (op == 0x40) | (op == 0x41);
    let a0 = vfl(s, 0);
    let a1 = if outer then vfl(s, 3) else vfl(s, 1);
    let b0 = if outer then vfl(s, 1) else vfl(s, 2);
    let b1 = if outer then vfl(s, 2) else vfl(s, 3);
    let alt = fp_key(vf_dz(a0)) <_s fp_key(vf_dz(a1));
    let agt = fp_key(vf_dz(a1)) <_s fp_key(vf_dz(a0));
    let blt = fp_key(vf_dz(b0)) <_s fp_key(vf_dz(b1));
    let bgt = fp_key(vf_dz(b1)) <_s fp_key(vf_dz(b0));
    /** a tie keeps the pair's first value when ascending and its second
       when descending, in both places (cpu/vfpu/specials) */
    let a_lo = if up then (if agt then a1 else a0) else (if agt then a0 else a1);
    let a_hi = if up then (if alt then a1 else a0) else (if alt then a0 else a1);
    let b_lo = if up then (if bgt then b1 else b0) else (if bgt then b0 else b1);
    let b_hi = if up then (if blt then b1 else b0) else (if blt then b0 else b1);
    r = if outer then a_hi @ b_hi @ b_lo @ a_lo else b_hi @ b_lo @ a_hi @ a_lo
  } else if op == 0x42 then {
    r[31 .. 0] = vf_add(vfl(s, 0), vfl(s, 1));
    r[63 .. 32] = vf(0b000001, vfl(s, 0), vfl(s, 1));
    r[95 .. 64] = vf_add(vfl(s, 2), vfl(s, 3));
    r[127 .. 96] = vf(0b000001, vfl(s, 2), vfl(s, 3))
  } else if op == 0x43 then {
    r[31 .. 0] = vf_add(vfl(s, 0), vfl(s, 2));
    r[63 .. 32] = vf_add(vfl(s, 1), vfl(s, 3));
    r[95 .. 64] = vf(0b000001, vfl(s, 0), vfl(s, 2));
    r[127 .. 96] = vf(0b000001, vfl(s, 1), vfl(s, 3))
  } else if op == 0x45 then {
    /** VSOCP: 1 - x and x for each lane, both clamped to 0..1 */
    m = 2 * n;
    foreach (i from 0 to n - 1) {
      r[64 * i + 31 .. 64 * i] = vp_sat(0b01, vf(0b000001, one, vfl(s, i)));
      let x = vf_dz(vfl(s, i));
      r[64 * i + 63 .. 64 * i + 32] = if fp_nan(x) then 0x7F800001 else vp_sat(0b01, x)
    }
  } else if op == 0x32 then {
    m = n / 2;
    foreach (i from 0 to 1) {
      r[32 * i + 31 .. 32 * i] = vt_half(vfl(s, 2 * i + 1)) @ vt_half(vfl(s, 2 * i))
    }
  } else if op == 0x33 then {
    m = 2 * n;
    foreach (i from 0 to n - 1) {
      r[64 * i + 31 .. 64 * i] = vf_half(vfl(s, i)[15 .. 0]);
      r[64 * i + 63 .. 64 * i + 32] = vf_half(vfl(s, i)[31 .. 16])
    }
  } else if (op == 0x38) | (op == 0x39) then {
    m = 4;
    foreach (i from 0 to 3) {
      let b : bits(32) = zero_extend(vfl(s, 0)[8 * i + 7 .. 8 * i]);
      r[32 * i + 31 .. 32 * i] = if op == 0x38 then sail_shiftright(sail_shiftleft(b, 24) | sail_shiftleft(b, 16) | sail_shiftleft(b, 8) | b, 1) else sail_shiftleft(b, 24)
    }
  } else if (op == 0x3A) | (op == 0x3B) then {
    m = 2 * n;
    foreach (i from 0 to 2 * n - 1) {
      let w = vf_sel(s, to_bits(2, i / 2));
      let h : bits(32) = if i % 2 == 0 then zero_extend(w[15 .. 0]) else zero_extend(w[31 .. 16]);
      r[32 * i + 31 .. 32 * i] = sail_shiftleft(h, if op == 0x3A then 15 else 16)
    }
  } else if (op == 0x3C) | (op == 0x3D) then {
    m = 1;
    r[31 .. 0] = vt_narrow(op, vfl(s, 3))[7 .. 0] @ vt_narrow(op, vfl(s, 2))[7 .. 0] @ vt_narrow(op, vfl(s, 1))[7 .. 0] @ vt_narrow(op, vfl(s, 0))[7 .. 0]
  } else if (op == 0x3E) | (op == 0x3F) then {
    m = n / 2;
    foreach (i from 0 to 1) {
      r[32 * i + 31 .. 32 * i] = vt_narrow(op, vfl(s, 2 * i + 1)) @ vt_narrow(op, vfl(s, 2 * i))
    }
  } else if (op == 0x59) | (op == 0x5A) | (op == 0x5B) then {
    m = 2;
    foreach (i from 0 to 1) {
      r[32 * i + 31 .. 32 * i] = vt_color(op, vfl(s, 2 * i + 1)) @ vt_color(op, vfl(s, 2 * i))
    }
  } else if op == 0x36 then {
    /** VSBZ: the mantissa, with the exponent of 1 */
    let a = vfl(s, 0);
    r[31 .. 0] = if fp_zero(vf_dz(a)) | fp_nan(a) | fp_inf(a) then a else (a & 0x807FFFFF) | one
  } else if op == 0x37 then {
    /** VLGB: the unbiased exponent as a float */
    let a = vfl(s, 0);
    let e : bits(32) = zero_extend(a[30 .. 23]) - 0x0000007F;
    r[31 .. 0] = if fp_zero(vf_dz(a)) then 0xFF800000 else if a[30 .. 23] == 0xFF then 0x7F800001 else fq(0b100000, 0b10100, e, 0x00000000)
  } else foreach (i from 0 to n - 1) {
    r[32 * i + 31 .. 32 * i] = vt_un(op, vfl(s, i))
  };
  let bad = vp_bad(ps, n);
  vr_write(vd, m, if bad then sail_zeros(128) else r, pd);
  vp_done()
}

/** ---- VF2IN, VF2IZ, VF2IU, VF2ID (s * 2^imm to an integer, rounded to
   nearest even, toward zero, up or down, saturated, a NaN to 0x7FFFFFFF)
   and VI2F (an integer over 2^imm) */
union clause ast = AL_VCvt : (bits(3), bits(5), bits(7), bits(7), bits(2))
function clause decode (0b110100 @ 0b10 @ 0b000 @ imm : bits(5) @ s1 : bits(1) @ vs : bits(7) @ s0 : bits(1) @ vd : bits(7)) = Some(AL_VCvt(0b000, imm, vs, vd, s1 @ s0))
function clause decode (0b110100 @ 0b10 @ 0b001 @ imm : bits(5) @ s1 : bits(1) @ vs : bits(7) @ s0 : bits(1) @ vd : bits(7)) = Some(AL_VCvt(0b001, imm, vs, vd, s1 @ s0))
function clause decode (0b110100 @ 0b10 @ 0b010 @ imm : bits(5) @ s1 : bits(1) @ vs : bits(7) @ s0 : bits(1) @ vd : bits(7)) = Some(AL_VCvt(0b010, imm, vs, vd, s1 @ s0))
function clause decode (0b110100 @ 0b10 @ 0b011 @ imm : bits(5) @ s1 : bits(1) @ vs : bits(7) @ s0 : bits(1) @ vd : bits(7)) = Some(AL_VCvt(0b011, imm, vs, vd, s1 @ s0))
function clause decode (0b110100 @ 0b10 @ 0b100 @ imm : bits(5) @ s1 : bits(1) @ vs : bits(7) @ s0 : bits(1) @ vd : bits(7)) = Some(AL_VCvt(0b100, imm, vs, vd, s1 @ s0))
function clause execute (AL_VCvt(op, imm, vs, vd, sz)) = {
  MIPS_Cop2Usable();
  let n = unsigned(sz) + 1;
  let ps = VFPU_PFXS ^ 0x000000E4;
  let pd = VFPU_PFXD;
  let s = vp_src(ps, vr_read(vs, n), n);
  let e : bits(32) = zero_extend(imm);
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to n - 1) {
    let a = vfl(s, i);
    let x : bits(32) =
      if op == 0b100 then vf_mul(fq(0b100000, 0b10100, a, 0x00000000), sail_shiftleft(0x0000007F - e, 23))
      else {
        let y = vf_dz(vf_mul(a, sail_shiftleft(0x0000007F + e, 23)));
        let k = if op == 0b000 then fq(0b001100, 0b10000, y, 0x00000000)
          else if op == 0b001 then fq(0b001101, 0b10000, y, 0x00000000)
          else if op == 0b010 then fq(0b001110, 0b10000, y, 0x00000000)
          else fq(0b001111, 0b10000, y, 0x00000000);
        if fp_nan(a) then 0x7FFFFFFF else k
      };
    r[32 * i + 31 .. 32 * i] = x
  };
  let bad = vp_bad(ps, n);
  vr_write(vd, n, if bad then sail_zeros(128) else r, pd);
  vp_done()
}

/** ---- the matrices: (operation, vt, vs, vd, size); 0 VMMUL, 1 VTFMn,
   2 VHTFMn, 3 VMSCL, 4 VQMUL, 5 VMMOV, 6 VMIDT, 7 VMZERO, 8 VMONE */
val vm_vec : (bits(7), int) -> bits(7)
function vm_vec (v, j) = v[6 .. 2] @ (v[1 .. 0] + to_bits(2, j))

val vm_dot : (bits(128), bits(128), int) -> bits(32)
function vm_dot (s, t, n) = {
  var acc = vf_mul(vfl(s, 0), vfl(t, 0));
  foreach (i from 1 to n - 1) { acc = vf_add(acc, vf_mul(vfl(s, i), vfl(t, i))) };
  acc
}

union clause ast = AL_VMat : (bits(4), bits(7), bits(7), bits(7), bits(2))
function clause decode (0b111100 @ 0b000 @ vt : bits(7) @ 0b0 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VMat(0x0, vt, vs, vd, 0b0 @ 0b1))
function clause decode (0b111100 @ 0b000 @ vt : bits(7) @ 0b1 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VMat(0x0, vt, vs, vd, 0b1 @ 0b0))
function clause decode (0b111100 @ 0b000 @ vt : bits(7) @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VMat(0x0, vt, vs, vd, 0b1 @ 0b1))
function clause decode (0b111100 @ 0b001 @ vt : bits(7) @ 0b0 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VMat(0x1, vt, vs, vd, 0b0 @ 0b1))
function clause decode (0b111100 @ 0b001 @ vt : bits(7) @ 0b0 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VMat(0x2, vt, vs, vd, 0b0 @ 0b0))
function clause decode (0b111100 @ 0b010 @ vt : bits(7) @ 0b1 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VMat(0x1, vt, vs, vd, 0b1 @ 0b0))
function clause decode (0b111100 @ 0b010 @ vt : bits(7) @ 0b0 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VMat(0x2, vt, vs, vd, 0b0 @ 0b1))
function clause decode (0b111100 @ 0b011 @ vt : bits(7) @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VMat(0x1, vt, vs, vd, 0b1 @ 0b1))
function clause decode (0b111100 @ 0b011 @ vt : bits(7) @ 0b1 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VMat(0x2, vt, vs, vd, 0b1 @ 0b0))
function clause decode (0b111100 @ 0b100 @ vt : bits(7) @ 0b0 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VMat(0x3, vt, vs, vd, 0b0 @ 0b1))
function clause decode (0b111100 @ 0b100 @ vt : bits(7) @ 0b1 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VMat(0x3, vt, vs, vd, 0b1 @ 0b0))
function clause decode (0b111100 @ 0b100 @ vt : bits(7) @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VMat(0x3, vt, vs, vd, 0b1 @ 0b1))
function clause decode (0b111100 @ 0b101 @ vt : bits(7) @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VMat(0x4, vt, vs, vd, 0b11))
function clause decode (0b111100 @ 0b111 @ 0b0000000 @ 0b0 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VMat(0x5, 0b0000000, vs, vd, 0b0 @ 0b1))
function clause decode (0b111100 @ 0b111 @ 0b0000000 @ 0b1 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VMat(0x5, 0b0000000, vs, vd, 0b1 @ 0b0))
function clause decode (0b111100 @ 0b111 @ 0b0000000 @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VMat(0x5, 0b0000000, vs, vd, 0b1 @ 0b1))
function clause decode (0b111100 @ 0b111 @ 0b0000011 @ 0b0 @ 0b0000000 @ 0b1 @ vd : bits(7)) = Some(AL_VMat(0x6, 0b0000000, 0b0000000, vd, 0b0 @ 0b1))
function clause decode (0b111100 @ 0b111 @ 0b0000011 @ 0b1 @ 0b0000000 @ 0b0 @ vd : bits(7)) = Some(AL_VMat(0x6, 0b0000000, 0b0000000, vd, 0b1 @ 0b0))
function clause decode (0b111100 @ 0b111 @ 0b0000011 @ 0b1 @ 0b0000000 @ 0b1 @ vd : bits(7)) = Some(AL_VMat(0x6, 0b0000000, 0b0000000, vd, 0b1 @ 0b1))
function clause decode (0b111100 @ 0b111 @ 0b0000110 @ 0b0 @ 0b0000000 @ 0b1 @ vd : bits(7)) = Some(AL_VMat(0x7, 0b0000000, 0b0000000, vd, 0b0 @ 0b1))
function clause decode (0b111100 @ 0b111 @ 0b0000110 @ 0b1 @ 0b0000000 @ 0b0 @ vd : bits(7)) = Some(AL_VMat(0x7, 0b0000000, 0b0000000, vd, 0b1 @ 0b0))
function clause decode (0b111100 @ 0b111 @ 0b0000110 @ 0b1 @ 0b0000000 @ 0b1 @ vd : bits(7)) = Some(AL_VMat(0x7, 0b0000000, 0b0000000, vd, 0b1 @ 0b1))
function clause decode (0b111100 @ 0b111 @ 0b0000111 @ 0b0 @ 0b0000000 @ 0b1 @ vd : bits(7)) = Some(AL_VMat(0x8, 0b0000000, 0b0000000, vd, 0b0 @ 0b1))
function clause decode (0b111100 @ 0b111 @ 0b0000111 @ 0b1 @ 0b0000000 @ 0b0 @ vd : bits(7)) = Some(AL_VMat(0x8, 0b0000000, 0b0000000, vd, 0b1 @ 0b0))
function clause decode (0b111100 @ 0b111 @ 0b0000111 @ 0b1 @ 0b0000000 @ 0b1 @ vd : bits(7)) = Some(AL_VMat(0x8, 0b0000000, 0b0000000, vd, 0b1 @ 0b1))
function clause execute (AL_VMat(op, vt, vs, vd, sz)) = {
  MIPS_Cop2Usable();
  let n = unsigned(sz) + 1;
  let one = 0x3F800000;
  /** the matrix's size: VHTFMn's vector has n - 1 lanes and a 1 */
  let k = if op == 0x2 then n + 1 else n;
  /** VTFMn and VHTFMn take the rows of vs: lane j is row j of vs times
     vt. VMMUL takes vs's vectors as the word names them (the assembler
     writes M000 as E000), so lane j of the result's vector i is vector j
     of vs times vector i of vt (cpu/vfpu/matrix) */
  let rows = (op == 0x1) | (op == 0x2);
  let vsr = if rows then vs ^ 0b0100000 else vs;
  let s0 = vr_read(vm_vec(vsr, 0), k);
  let s1 = vr_read(vm_vec(vsr, 1), k);
  let s2 = if 3 <= k then vr_read(vm_vec(vsr, 2), k) else sail_zeros(128);
  let s3 = if k == 4 then vr_read(vm_vec(vsr, 3), k) else sail_zeros(128);
  let t0 = vr_read(vm_vec(vt, 0), n);
  let t1 = vr_read(vm_vec(vt, 1), n);
  let t2 = if 3 <= n then vr_read(vm_vec(vt, 2), n) else sail_zeros(128);
  let t3 = if n == 4 then vr_read(vm_vec(vt, 3), n) else sail_zeros(128);
  if (op == 0x1) | (op == 0x2) | (op == 0x4) then {
    let t = if op == 0x2 then {
      var h = t0;
      h[32 * n + 31 .. 32 * n] = one;
      h
    } else t0;
    var r : bits(128) = sail_zeros(128);
    if op == 0x4 then {
      let sx = vfl(s0, 0);
      let sy = vfl(s0, 1);
      let sz2 = vfl(s0, 2);
      let sw = vfl(s0, 3);
      let tx = vfl(t0, 0);
      let ty = vfl(t0, 1);
      let tz = vfl(t0, 2);
      let tw = vfl(t0, 3);
      let ng = 0x80000000;
      r = vm_dot((sw @ (sz2 ^ ng) @ (sy ^ ng) @ (sx ^ ng)), (tw @ tz @ ty @ tx), 4)
        @ vm_dot((sw @ sz2 @ (sy ^ ng) @ sx), (tz @ tw @ tx @ ty), 4)
        @ vm_dot((sw @ sz2 @ sy @ (sx ^ ng)), (ty @ tx @ tw @ tz), 4)
        @ vm_dot((sw @ (sz2 ^ ng) @ sy @ sx), (tx @ ty @ tz @ tw), 4)
    } else {
      r[31 .. 0] = vm_dot(s0, t, k);
      r[63 .. 32] = vm_dot(s1, t, k);
      if 3 <= k then r[95 .. 64] = vm_dot(s2, t, k);
      if k == 4 then r[127 .. 96] = vm_dot(s3, t, k)
    };
    vr_write(vd, k, r, 0x00000000)
  } else {
    foreach (i from 0 to n - 1) {
      let ti = if i == 0 then t0 else if i == 1 then t1 else if i == 2 then t2 else t3;
      let si = if i == 0 then s0 else if i == 1 then s1 else if i == 2 then s2 else s3;
      var r : bits(128) = sail_zeros(128);
      foreach (j from 0 to n - 1) {
        let x : bits(32) =
          if op == 0x0 then vm_dot(if j == 0 then s0 else if j == 1 then s1 else if j == 2 then s2 else s3, ti, n)
          else if op == 0x3 then vf_mul(vfl(si, j), vfl(t0, 0))
          else if op == 0x5 then vfl(si, j)
          else if op == 0x6 then (if i == j then one else 0x00000000)
          else if op == 0x7 then 0x00000000
          else one;
        r[32 * j + 31 .. 32 * j] = x
      };
      vr_write(vm_vec(vd, i), n, r, 0x00000000)
    }
  };
  vp_done()
}

/** ---- VROT: imm bits 1..0 the lane of the cosine, 3..2 the lane of the
   sine, 4 negates the sine; when the two lanes are the same every lane
   but the cosine's gets the sine. The console writes the sines and zeros
   to every lane, the cosine's included, and then reads the angle again
   for the cosine, so an angle in the destination sees them
   (cpu/vfpu/vrot) */
union clause ast = AL_VRot : (bits(5), bits(7), bits(7), bits(2))
function clause decode (0b111100 @ 0b111 @ 0b01 @ imm : bits(5) @ 0b0 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VRot(imm, vs, vd, 0b0 @ 0b1))
function clause decode (0b111100 @ 0b111 @ 0b01 @ imm : bits(5) @ 0b1 @ vs : bits(7) @ 0b0 @ vd : bits(7)) = Some(AL_VRot(imm, vs, vd, 0b1 @ 0b0))
function clause decode (0b111100 @ 0b111 @ 0b01 @ imm : bits(5) @ 0b1 @ vs : bits(7) @ 0b1 @ vd : bits(7)) = Some(AL_VRot(imm, vs, vd, 0b1 @ 0b1))
function clause execute (AL_VRot(imm, vs, vd, sz)) = {
  MIPS_Cop2Usable();
  let n = unsigned(sz) + 1;
  let ps = VFPU_PFXS ^ 0x000000E4;
  let pd = VFPU_PFXD;
  let a = vfl(vp_src(ps, vr_read(vs, 1), 1), 0);
  let sn0 = vt_un(0x12, a);
  let sn = if imm[4] == bitone then sn0 ^ 0x80000000 else sn0;
  let ci = imm[1 .. 0];
  let si = imm[3 .. 2];
  var r : bits(128) = sail_zeros(128);
  foreach (i from 0 to n - 1) {
    let l = to_bits(2, i);
    r[32 * i + 31 .. 32 * i] = if (si == ci) | (l == si) then sn else 0x00000000
  };
  vr_write(vd, n, r, pd);
  let a2 = vfl(vp_src(ps, vr_read(vs, 1), 1), 0);
  let cs = vt_un(0x13, a2);
  var keep : bits(32) = 0x00000F00;
  keep[8 + unsigned(ci)] = bitzero;
  vr_write(vd, n, cs @ cs @ cs @ cs, pd | keep);
  vp_done()
}