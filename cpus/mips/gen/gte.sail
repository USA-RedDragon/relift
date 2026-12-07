/* The GTE (COP2 of the PlayStation CPU), an overlay for the R3000A.
 *
 * Copyright (c) relift contributors, MIT. Written from psx-spx (the GTE
 * chapters) and checked against the hardware-verified known answers of
 * JaCzekanski/ps1-tests (gte/test-all, MIT). Facts taken from
 * DuckStation (CC BY-NC-ND) are limited to hardware behavior and named
 * where they are used.
 *
 * The 32 data and 32 control registers are the lifter's slots GD0..GD31
 * and GC0..GC31 (cut functions rGDraw, wGDraw, rGCraw and wGCraw). FLAG
 * (control register 31) is kept as written masked to bits 30..12; bit 31
 * is computed on read. Data registers hold their raw words: reads apply
 * the sign or zero extension the register has (gte_read), writes apply
 * the FIFO push and the IRGB conversion (gte_write). A command works on
 * 64-bit values: the MAC1..3 sums are checked to 44 bits at every step
 * and the other results saturate to their register's range, each setting
 * its FLAG bit.
 */

val rGDraw : bits(5) -> bits(32)
val wGDraw : (bits(5), bits(32)) -> unit
val rGCraw : bits(5) -> bits(32)
val wGCraw : (bits(5), bits(32)) -> unit

val gd : int -> bits(32)
function gd (n) = rGDraw(to_bits(5, n))

val gc : int -> bits(32)
function gc (n) = rGCraw(to_bits(5, n))

val setgd : (int, bits(32)) -> unit
function setgd (n, v) = wGDraw(to_bits(5, n), v)

val setgc : (int, bits(32)) -> unit
function setgc (n, v) = wGCraw(to_bits(5, n), v)

val sx32 : bits(64) -> bits(64)
function sx32 (x) = sign_extend(x[31 .. 0])

val sx44 : bits(64) -> bits(64)
function sx44 (x) = sign_extend(x[43 .. 0])

val sx32w : bits(32) -> bits(64)
function sx32w (x) = sign_extend(x)

val s64 : bits(32) -> bits(64)
function s64 (x) = sign_extend(x)

val u64 : bits(32) -> bits(64)
function u64 (x) = zero_extend(x)

val lo16s : bits(32) -> bits(64)
function lo16s (x) = sign_extend(x[15 .. 0])

val hi16s : bits(32) -> bits(64)
function hi16s (x) = sign_extend(x[31 .. 16])

val lo16u : bits(32) -> bits(64)
function lo16u (x) = zero_extend(x[15 .. 0])

val mul : (bits(64), bits(64)) -> bits(64)
function mul (a, b) = (a *_s b)[63 .. 0]

val sar : (bits(64), int) -> bits(64)
function sar (x, n) = x >>_s to_bits(7, n)

val sfsh : bool -> int
function sfsh (sf) = if sf then 12 else 0

/* ---- FLAG */
val setf : bits(32) -> unit
// coverage: ps1/modes gte.flag
function setf (m) = setgc(31, gc(31) | m)

/* a sum checked to 44 bits: the MAC1..3 flags, the value sign-extended
   from bit 43 */
val chk44 : (bits(64), bits(32), bits(32)) -> bits(64)
function chk44 (x, pos, neg) = {
  if 0x000007FFFFFFFFFF <_s x then setf(pos);
  if x <_s 0xFFFFF80000000000 then setf(neg);
  sx44(x)
}

/* MAC0: a sum checked to 32 bits */
val chk32 : bits(64) -> bits(64)
function chk32 (x) = {
  if 0x000000007FFFFFFF <_s x then setf(0x00010000);
  if x <_s 0xFFFFFFFF80000000 then setf(0x00008000);
  sx32(x)
}

val pos_flag : int -> bits(32)
function pos_flag (i) = match i { 1 => 0x40000000, 2 => 0x20000000, _ => 0x10000000 }

val neg_flag : int -> bits(32)
function neg_flag (i) = match i { 1 => 0x08000000, 2 => 0x04000000, _ => 0x02000000 }

val ir_flag : int -> bits(32)
function ir_flag (i) = match i { 1 => 0x01000000, 2 => 0x00800000, _ => 0x00400000 }

val col_flag : int -> bits(32)
function col_flag (i) = match i { 1 => 0x00200000, 2 => 0x00100000, _ => 0x00080000 }

val a44 : (int, bits(64)) -> bits(64)
function a44 (i, x) = chk44(x, pos_flag(i), neg_flag(i))

/* IRn from a 32-bit MAC value: -8000h..7FFFh, or 0..7FFFh with lm */
val sat_ir : (int, bits(64), bool) -> bits(64)
function sat_ir (i, v, lm) = {
  let lo : bits(64) = if lm then 0x0000000000000000 else 0xFFFFFFFFFFFF8000;
  if 0x0000000000007FFF <_s v then { setf(ir_flag(i)); 0x0000000000007FFF }
  else if v <_s lo then { setf(ir_flag(i)); lo }
  else v
}

val set_ir : (int, bits(64)) -> unit
function set_ir (i, v) = setgd(8 + i, v[31 .. 0])

val set_mac : (int, bits(64)) -> unit
function set_mac (i, v) = setgd(24 + i, v[31 .. 0])

val ir : int -> bits(64)
function ir (i) = lo16s(gd(8 + i))

val mac : int -> bits(64)
function mac (i) = s64(gd(24 + i))

/* ---- registers as the CPU sees them */
val count_sign : bits(32) -> int
function count_sign (x) = {
  let y : bits(32) = if x[31] == bitone then ~(x) else x;
  count_leading_zeros(y)
}

val gte_read : int -> bits(32)
function gte_read (n) = match n {
  1 => sign_extend(gd(1)[15 .. 0]),
  3 => sign_extend(gd(3)[15 .. 0]),
  5 => sign_extend(gd(5)[15 .. 0]),
  7 => zero_extend(gd(7)[15 .. 0]),
  8 => sign_extend(gd(8)[15 .. 0]),
  9 => sign_extend(gd(9)[15 .. 0]),
  10 => sign_extend(gd(10)[15 .. 0]),
  11 => sign_extend(gd(11)[15 .. 0]),
  15 => gd(14),
  16 => zero_extend(gd(16)[15 .. 0]),
  17 => zero_extend(gd(17)[15 .. 0]),
  18 => zero_extend(gd(18)[15 .. 0]),
  19 => zero_extend(gd(19)[15 .. 0]),
  28 => orgb(),
  29 => orgb(),
  31 => to_bits(32, count_sign(gd(30))),
  _ => gd(n)
}

val orgb_comp : int -> bits(32)
function orgb_comp (i) = {
  let v : bits(64) = sar(ir(i), 7);
  let c : bits(64) = if v <_s 0x0000000000000000 then 0x0000000000000000
    else if 0x000000000000001F <_s v then 0x000000000000001F else v;
  c[31 .. 0]
}

val orgb : unit -> bits(32)
function orgb () = orgb_comp(1) | (orgb_comp(2) << 5) | (orgb_comp(3) << 10)

val gte_write : (int, bits(32)) -> unit
function gte_write (n, v) = match n {
  15 => {
    setgd(12, gd(13));
    setgd(13, gd(14));
    setgd(14, v)
  },
  28 => {
    setgd(9, 0x00000 @ v[4 .. 0] @ 0b0000000);
    setgd(10, 0x00000 @ v[9 .. 5] @ 0b0000000);
    setgd(11, 0x00000 @ v[14 .. 10] @ 0b0000000)
  },
  29 => (),
  31 => (),
  _ => setgd(n, v)
}

val gtec_read : int -> bits(32)
function gtec_read (n) = match n {
  4 => sign_extend(gc(4)[15 .. 0]),
  12 => sign_extend(gc(12)[15 .. 0]),
  20 => sign_extend(gc(20)[15 .. 0]),
  26 => sign_extend(gc(26)[15 .. 0]),
  27 => sign_extend(gc(27)[15 .. 0]),
  29 => sign_extend(gc(29)[15 .. 0]),
  30 => sign_extend(gc(30)[15 .. 0]),
  31 => {
    let f = gc(31);
    if (f & 0x7F87E000) != 0x00000000 then f | 0x80000000 else f
  },
  _ => gc(n)
}

val gtec_write : (int, bits(32)) -> unit
function gtec_write (n, v) = match n {
  31 => setgc(31, v & 0x7FFFF000),
  _ => setgc(n, v)
}

/* ---- FIFOs */
val push_sz : bits(64) -> unit
function push_sz (z) = {
  setgd(16, gd(17));
  setgd(17, gd(18));
  setgd(18, gd(19));
  let c : bits(64) = if z <_s 0x0000000000000000 then 0x0000000000000000
    else if 0x000000000000FFFF <_s z then 0x000000000000FFFF else z;
  if c != z then setf(0x00040000);
  setgd(19, c[31 .. 0])
}

val color_comp : (int, bits(64)) -> bits(32)
function color_comp (i, m) = {
  let v : bits(64) = sar(m, 4);
  let c : bits(64) = if v <_s 0x0000000000000000 then 0x0000000000000000
    else if 0x00000000000000FF <_s v then 0x00000000000000FF else v;
  if c != v then setf(col_flag(i));
  c[31 .. 0]
}

val push_color : unit -> unit
function push_color () = {
  setgd(20, gd(21));
  setgd(21, gd(22));
  let r = color_comp(1, mac(1));
  let g = color_comp(2, mac(2));
  let b = color_comp(3, mac(3));
  setgd(22, (gd(6) & 0xFF000000) | (b << 16) | (g << 8) | r)
}

/* ---- the matrices, vectors and translation vectors */
val garbage : (int, int) -> bits(64)
function garbage (r, c) = {
  let red : bits(64) = zero_extend(gd(6)[7 .. 0]);
  match (r, c) {
    (0, 0) => 0x0000000000000000 - (red << 4),
    (0, 1) => red << 4,
    (0, _) => ir(0),
    (1, _) => lo16s(gc(1)),
    _ => lo16s(gc(2))
  }
}

val mat_elem : (int, int, int) -> bits(64)
function mat_elem (mx, r, c) = {
  let k = 3 * r + c;
  if mx == 3 then garbage(r, c)
  else {
    let w = gc(8 * mx + (k / 2));
    if (k % 2) == 1 then hi16s(w) else lo16s(w)
  }
}

val vec : (int, int) -> bits(64)
function vec (vs, i) = {
  if vs == 3 then ir(i + 1)
  else {
    let w = gd(2 * vs);
    match i { 0 => lo16s(w), 1 => hi16s(w), _ => lo16s(gd(2 * vs + 1)) }
  }
}

val trans : (int, int) -> bits(64)
function trans (cv, r) = match cv {
  0 => s64(gc(5 + r)) << 12,
  1 => s64(gc(13 + r)) << 12,
  2 => s64(gc(21 + r)) << 12,
  _ => 0x0000000000000000
}

/* a row of MX*V plus the translation, sums checked at every step; with
   the far color (cv = 2) hardware checks only the first sum and
   saturates it for the IR flag, then adds the rest without it */
val row : (int, int, int, int, bool, bool) -> bits(64)
function row (r, mx, vs, cv, sf, lm) = {
  let i = r + 1;
  let p1 = mul(mat_elem(mx, r, 0), vec(vs, 0));
  let p2 = mul(mat_elem(mx, r, 1), vec(vs, 1));
  let p3 = mul(mat_elem(mx, r, 2), vec(vs, 2));
  if cv == 2 then {
    let first = a44(i, trans(cv, r) + p1);
    let sh = sfsh(sf);
    let lowered = sar(first, sh);
    let _ = sat_ir(i, sx32(lowered), false);
    let second = a44(i, p2);
    a44(i, second + p3)
  } else {
    let s1 = a44(i, trans(cv, r) + p1);
    let s2 = a44(i, s1 + p2);
    a44(i, s2 + p3)
  }
}

/* MVMVA and the lighting steps: MAC = (T*1000h + MX*V) >> sf*12, IR = MAC */
val mvmva : (int, int, int, bool, bool) -> unit
function mvmva (mx, vs, cv, sf, lm) = {
  let sh = sfsh(sf);
  let t1 = row(0, mx, vs, cv, sf, lm);
  let t2 = row(1, mx, vs, cv, sf, lm);
  let t3 = row(2, mx, vs, cv, sf, lm);
  let m1 = sx32(sar(t1, sh));
  let m2 = sx32(sar(t2, sh));
  let m3 = sx32(sar(t3, sh));
  set_mac(1, m1);
  set_mac(2, m2);
  set_mac(3, m3);
  set_ir(1, sat_ir(1, m1, lm));
  set_ir(2, sat_ir(2, m2, lm));
  set_ir(3, sat_ir(3, m3, lm))
}

/* ---- perspective transformation */
val unr_entry : bits(64) -> bits(64)
function unr_entry (i) = {
  let k : int = unsigned(i[8 .. 0]);
  let q : int = quot_round_zero(262144, k + 256);
  let r : bits(64) = (to_bits(64, q) + 0x0000000000000001) >> 0x0000000000000001;
  let t : bits(64) = r - 0x0000000000000101;
  if t <_s 0x0000000000000000 then 0x0000000000000000 else t
}

// coverage: ps1/modes gte.unr
val unr_divide : (bits(64), bits(64)) -> bits(64)
function unr_divide (h, z) = {
  if h >=_u (z << 1) then { setf(0x00020000); 0x000000000001FFFF }
  else {
    let sh : int = count_leading_zeros(z[15 .. 0]);
    let n : bits(64) = h << sh;
    let d0 : bits(64) = z << sh;
    let u : bits(64) = unr_entry((d0 - 0x0000000000007FC0) >> 7) + 0x0000000000000101;
    let d1 : bits(64) = (0x0000000002000080 - mul(d0, u)) >> 8;
    let d2 : bits(64) = (0x0000000000000080 + mul(d1, u)) >> 8;
    let r : bits(64) = (mul(n, d2) + 0x0000000000008000) >> 16;
    if 0x000000000001FFFF <_u r then 0x000000000001FFFF else r
  }
}

val rtp : (int, bool, bool, bool) -> unit
function rtp (vs, sf, lm, last) = {
  let sh = sfsh(sf);
  let t1 = row(0, 0, vs, 0, sf, lm);
  let t2 = row(1, 0, vs, 0, sf, lm);
  let t3 = row(2, 0, vs, 0, sf, lm);
  let m1 = sx32(sar(t1, sh));
  let m2 = sx32(sar(t2, sh));
  let m3 = sx32(sar(t3, sh));
  set_mac(1, m1);
  set_mac(2, m2);
  set_mac(3, m3);
  set_ir(1, sat_ir(1, m1, lm));
  set_ir(2, sat_ir(2, m2, lm));
  let _ = sat_ir(3, sar(t3, 12), false);
  let lo3 : bits(64) = if lm then 0x0000000000000000 else 0xFFFFFFFFFFFF8000;
  let c3 : bits(64) = if m3 <_s lo3 then lo3 else if 0x0000000000007FFF <_s m3 then 0x0000000000007FFF else m3;
  set_ir(3, c3);
  push_sz(sar(t3, 12));
  let q = unr_divide(lo16u(gc(26)), lo16u(gd(19)));
  let ofx = s64(gc(24));
  let ofy = s64(gc(25));
  let rx = mul(q, ir(1)) + ofx;
  let ry = mul(q, ir(2)) + ofy;
  let x = chk32(rx);
  let y = chk32(ry);
  setgd(12, gd(13));
  setgd(13, gd(14));
  let sx = sar(rx, 16);
  let sy = sar(ry, 16);
  let sxc : bits(64) = if sx <_s 0xFFFFFFFFFFFFFC00 then 0xFFFFFFFFFFFFFC00
    else if 0x00000000000003FF <_s sx then 0x00000000000003FF else sx;
  let syc : bits(64) = if sy <_s 0xFFFFFFFFFFFFFC00 then 0xFFFFFFFFFFFFFC00
    else if 0x00000000000003FF <_s sy then 0x00000000000003FF else sy;
  if sxc != sx then setf(0x00004000);
  if syc != sy then setf(0x00002000);
  setgd(14, (syc[15 .. 0] @ sxc[15 .. 0]));
  set_mac(0, x);
  if last then {
    let rd = mul(q, lo16s(gc(27))) + s64(gc(28));
    let d = chk32(rd);
    set_mac(0, d);
    let i0 = sar(rd, 12);
    let i0c : bits(64) = if i0 <_s 0x0000000000000000 then 0x0000000000000000
      else if 0x0000000000001000 <_s i0 then 0x0000000000001000 else i0;
    if i0c != i0 then setf(0x00001000);
    set_ir(0, i0c)
  } else set_mac(0, y)
}

/* ---- colors */
val interpolate : (bits(64), bits(64), bits(64), bool, bool) -> unit
function interpolate (in1, in2, in3, sf, lm) = {
  let sh = sfsh(sf);
  let ir0 = lo16s(gd(8));
  let f1 = a44(1, (s64(gc(21)) << 12) - in1);
  let f2 = a44(2, (s64(gc(22)) << 12) - in2);
  let f3 = a44(3, (s64(gc(23)) << 12) - in3);
  let i1 = sat_ir(1, sx32(sar(f1, sh)), false);
  let i2 = sat_ir(2, sx32(sar(f2, sh)), false);
  let i3 = sat_ir(3, sx32(sar(f3, sh)), false);
  let r1 = a44(1, mul(i1, ir0) + in1);
  let r2 = a44(2, mul(i2, ir0) + in2);
  let r3 = a44(3, mul(i3, ir0) + in3);
  let m1 = sx32(sar(r1, sh));
  let m2 = sx32(sar(r2, sh));
  let m3 = sx32(sar(r3, sh));
  set_mac(1, m1);
  set_mac(2, m2);
  set_mac(3, m3);
  set_ir(1, sat_ir(1, m1, lm));
  set_ir(2, sat_ir(2, m2, lm));
  set_ir(3, sat_ir(3, m3, lm))
}

val color_times_ir : unit -> (bits(64), bits(64), bits(64))
function color_times_ir () = {
  let c = gd(6);
  let r : bits(64) = zero_extend(c[7 .. 0]);
  let g : bits(64) = zero_extend(c[15 .. 8]);
  let b : bits(64) = zero_extend(c[23 .. 16]);
  (mul(r, ir(1)) << 4, mul(g, ir(2)) << 4, mul(b, ir(3)) << 4)
}

/* [MAC] = [R*IR1, G*IR2, B*IR3] << 4, then >> sf*12 (NCCS, CC) */
val color_step : (bool, bool) -> unit
function color_step (sf, lm) = {
  let sh = sfsh(sf);
  let (p1, p2, p3) = color_times_ir();
  let m1 = sx32(sar(a44(1, p1), sh));
  let m2 = sx32(sar(a44(2, p2), sh));
  let m3 = sx32(sar(a44(3, p3), sh));
  set_mac(1, m1);
  set_mac(2, m2);
  set_mac(3, m3);
  set_ir(1, sat_ir(1, m1, lm));
  set_ir(2, sat_ir(2, m2, lm));
  set_ir(3, sat_ir(3, m3, lm))
}

/* [MAC] = interpolate([R*IR1, G*IR2, B*IR3] << 4) (NCDS, CDP, DCPL) */
val depth_step : (bool, bool) -> unit
function depth_step (sf, lm) = {
  let (p1, p2, p3) = color_times_ir();
  interpolate(a44(1, p1), a44(2, p2), a44(3, p3), sf, lm)
}

val light : (int, bool, bool) -> unit
function light (vs, sf, lm) = {
  mvmva(1, vs, 3, sf, lm);
  mvmva(2, 3, 1, sf, lm)
}

val dpc : (bits(32), bool, bool) -> unit
function dpc (c, sf, lm) = {
  let r : bits(64) = zero_extend(c[7 .. 0]);
  let g : bits(64) = zero_extend(c[15 .. 8]);
  let b : bits(64) = zero_extend(c[23 .. 16]);
  interpolate(r << 16, g << 16, b << 16, sf, lm);
  push_color()
}

/* ---- the commands */
val gte_command : (bits(1), bits(2), bits(2), bits(2), bits(1), bits(6)) -> unit
function gte_command (sfb, mxb, vsb, cvb, lmb, funct) = {
  setgc(31, 0x00000000);
  let sf : bool = sfb == 0b1;
  let lm : bool = lmb == 0b1;
  let sh = sfsh(sf);
  let mx : int = unsigned(mxb);
  let vs : int = unsigned(vsb);
  let cv : int = unsigned(cvb);
  match funct {
    // coverage: ps1/modes gte.01
    0b000001 => rtp(0, sf, lm, true),
    // coverage: ps1/modes gte.06
    0b000110 => {
      let sx0 = lo16s(gd(12)); let sy0 = hi16s(gd(12));
      let sx1 = lo16s(gd(13)); let sy1 = hi16s(gd(13));
      let sx2 = lo16s(gd(14)); let sy2 = hi16s(gd(14));
      let total = mul(sx0, sy1) + mul(sx1, sy2) + mul(sx2, sy0)
        - mul(sx0, sy2) - mul(sx1, sy0) - mul(sx2, sy1);
      set_mac(0, chk32(total))
    },
    // coverage: ps1/modes gte.0C
    0b001100 => {
      let d1 = lo16s(gc(0));
      let d2 = lo16s(gc(2));
      let d3 = lo16s(gc(4));
      let m1 = sx32(sar(a44(1, mul(d2, ir(3)) - mul(d3, ir(2))), sh));
      let m2 = sx32(sar(a44(2, mul(d3, ir(1)) - mul(d1, ir(3))), sh));
      let m3 = sx32(sar(a44(3, mul(d1, ir(2)) - mul(d2, ir(1))), sh));
      set_mac(1, m1); set_mac(2, m2); set_mac(3, m3);
      set_ir(1, sat_ir(1, m1, lm)); set_ir(2, sat_ir(2, m2, lm)); set_ir(3, sat_ir(3, m3, lm))
    },
    // coverage: ps1/modes gte.10
    0b010000 => dpc(gd(6), sf, lm),
    // coverage: ps1/modes gte.11
    0b010001 => {
      interpolate(ir(1) << 12, ir(2) << 12, ir(3) << 12, sf, lm);
      push_color()
    },
    // coverage: ps1/modes gte.12
    0b010010 => mvmva(mx, vs, cv, sf, lm),
    // coverage: ps1/modes gte.13
    0b010011 => { light(0, sf, lm); depth_step(sf, lm); push_color() },
    // coverage: ps1/modes gte.14
    0b010100 => { mvmva(2, 3, 1, sf, lm); depth_step(sf, lm); push_color() },
    // coverage: ps1/modes gte.16
    0b010110 => {
      light(0, sf, lm); depth_step(sf, lm); push_color();
      light(1, sf, lm); depth_step(sf, lm); push_color();
      light(2, sf, lm); depth_step(sf, lm); push_color()
    },
    // coverage: ps1/modes gte.30
    0b110000 => { rtp(0, sf, lm, false); rtp(1, sf, lm, false); rtp(2, sf, lm, true) },
    // coverage: ps1/modes gte.1B
    0b011011 => { light(0, sf, lm); color_step(sf, lm); push_color() },
    // coverage: ps1/modes gte.1C
    0b011100 => { mvmva(2, 3, 1, sf, lm); color_step(sf, lm); push_color() },
    // coverage: ps1/modes gte.1E
    0b011110 => { light(0, sf, lm); push_color() },
    // coverage: ps1/modes gte.20
    0b100000 => { light(0, sf, lm); push_color(); light(1, sf, lm); push_color(); light(2, sf, lm); push_color() },
    // coverage: ps1/modes gte.28
    0b101000 => {
      let m1 = sx32(sar(a44(1, mul(ir(1), ir(1))), sh));
      let m2 = sx32(sar(a44(2, mul(ir(2), ir(2))), sh));
      let m3 = sx32(sar(a44(3, mul(ir(3), ir(3))), sh));
      set_mac(1, m1); set_mac(2, m2); set_mac(3, m3);
      set_ir(1, sat_ir(1, m1, lm)); set_ir(2, sat_ir(2, m2, lm)); set_ir(3, sat_ir(3, m3, lm))
    },
    // coverage: ps1/modes gte.29
    0b101001 => { depth_step(sf, lm); push_color() },
    // coverage: ps1/modes gte.2A
    0b101010 => { dpc(gd(20), sf, lm); dpc(gd(20), sf, lm); dpc(gd(20), sf, lm) },
    // coverage: ps1/modes gte.2D
    0b101101 => {
      let t = lo16u(gd(17)) + lo16u(gd(18)) + lo16u(gd(19));
      let raw = mul(lo16s(gc(29)), t);
      set_mac(0, chk32(raw));
      let o = sar(raw, 12);
      let oc : bits(64) = if o <_s 0x0000000000000000 then 0x0000000000000000
        else if 0x000000000000FFFF <_s o then 0x000000000000FFFF else o;
      if oc != o then setf(0x00040000);
      setgd(7, oc[31 .. 0])
    },
    // coverage: ps1/modes gte.2E
    0b101110 => {
      let t = lo16u(gd(16)) + lo16u(gd(17)) + lo16u(gd(18)) + lo16u(gd(19));
      let raw = mul(lo16s(gc(30)), t);
      set_mac(0, chk32(raw));
      let o = sar(raw, 12);
      let oc : bits(64) = if o <_s 0x0000000000000000 then 0x0000000000000000
        else if 0x000000000000FFFF <_s o then 0x000000000000FFFF else o;
      if oc != o then setf(0x00040000);
      setgd(7, oc[31 .. 0])
    },
    // coverage: ps1/modes gte.3D
    0b111101 => {
      let ir0 = lo16s(gd(8));
      let m1 = sx32(sar(a44(1, mul(ir(1), ir0)), sh));
      let m2 = sx32(sar(a44(2, mul(ir(2), ir0)), sh));
      let m3 = sx32(sar(a44(3, mul(ir(3), ir0)), sh));
      set_mac(1, m1); set_mac(2, m2); set_mac(3, m3);
      set_ir(1, sat_ir(1, m1, lm)); set_ir(2, sat_ir(2, m2, lm)); set_ir(3, sat_ir(3, m3, lm));
      push_color()
    },
    // coverage: ps1/modes gte.3E
    0b111110 => {
      let ir0 = lo16s(gd(8));
      let m1 = sx32(sar(a44(1, (mac(1) << sh) + mul(ir(1), ir0)), sh));
      let m2 = sx32(sar(a44(2, (mac(2) << sh) + mul(ir(2), ir0)), sh));
      let m3 = sx32(sar(a44(3, (mac(3) << sh) + mul(ir(3), ir0)), sh));
      set_mac(1, m1); set_mac(2, m2); set_mac(3, m3);
      set_ir(1, sat_ir(1, m1, lm)); set_ir(2, sat_ir(2, m2, lm)); set_ir(3, sat_ir(3, m3, lm));
      push_color()
    },
    // coverage: ps1/modes gte.3F
    0b111111 => {
      light(0, sf, lm); color_step(sf, lm); push_color();
      light(1, sf, lm); color_step(sf, lm); push_color();
      light(2, sf, lm); color_step(sf, lm); push_color()
    },
    _ => ()
  }
}

/* ---- the instructions */
// coverage: ps1/modes gte.move
union clause ast = COP2_Move : (bits(5), regno, regno)
function clause decode (0b010010 @ 0b00000 @ rt : regno @ rd : regno @ _ : bits(11)) =
  Some(COP2_Move(0b00000, rt, rd))
function clause decode (0b010010 @ 0b00010 @ rt : regno @ rd : regno @ _ : bits(11)) =
  Some(COP2_Move(0b00010, rt, rd))
function clause decode (0b010010 @ 0b00100 @ rt : regno @ rd : regno @ _ : bits(11)) =
  Some(COP2_Move(0b00100, rt, rd))
function clause decode (0b010010 @ 0b00110 @ rt : regno @ rd : regno @ _ : bits(11)) =
  Some(COP2_Move(0b00110, rt, rd))
function clause assembly (COP2_Move(op, rt, rd)) = "cop2 move"
function clause execute (COP2_Move(op, rt, rd)) = {
  MIPS_Cop2Usable();
  match op {
    0b00000 => wGPR_load(rt, sx32w(gte_read(unsigned(rd)))),
    0b00010 => wGPR_load(rt, sx32w(gtec_read(unsigned(rd)))),
    0b00100 => gte_write(unsigned(rd), rGPR(rt)[31 .. 0]),
    _ => gtec_write(unsigned(rd), rGPR(rt)[31 .. 0])
  }
}

union clause ast = COP2_Cmd : (bits(1), bits(2), bits(2), bits(2), bits(1), bits(6))
function clause decode (0b010010 @ 0b1 @ _ : bits(5) @ sf : bits(1) @ mx : bits(2) @ vs : bits(2) @ cv : bits(2) @ _ : bits(2) @ lm : bits(1) @ _ : bits(4) @ f : bits(6)) =
  Some(COP2_Cmd(sf, mx, vs, cv, lm, f))
function clause assembly (COP2_Cmd(sf, mx, vs, cv, lm, f)) = "cop2 command"
function clause execute (COP2_Cmd(sf, mx, vs, cv, lm, f)) = {
  MIPS_Cop2Usable();
  gte_command(sf, mx, vs, cv, lm, f)
}

// coverage: ps1/modes gte.mem
union clause ast = COP2_Mem : (bool, regno, regno, bits(16))
function clause decode (0b110010 @ base : regno @ rt : regno @ offset : imm16) =
  Some(COP2_Mem(false, base, rt, offset))
function clause decode (0b111010 @ base : regno @ rt : regno @ offset : imm16) =
  Some(COP2_Mem(true, base, rt, offset))
function clause assembly (COP2_Mem(store, base, rt, offset)) = "cop2 mem"
function clause execute (COP2_Mem(store, base, rt, offset)) = {
  MIPS_Cop2Usable();
  let vAddr : bits(64) = sign_extend(offset) + rGPR(base);
  if store then {
    if vAddr[1 .. 0] != 0b00 then SignalExceptionBadAddr(AdES, vAddr)
    else {
      let pAddr = TLBTranslate(vAddr, StoreData);
      MEMw_wrapper(pAddr, 4) = gte_read(unsigned(rt))
    }
  } else {
    if vAddr[1 .. 0] != 0b00 then SignalExceptionBadAddr(AdEL, vAddr)
    else {
      let pAddr = TLBTranslate(vAddr, LoadData);
      gte_write(unsigned(rt), MEMr_wrapper(pAddr, 4))
    }
  }
}
