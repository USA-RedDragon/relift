/* The VMX128 instructions of Xenon: relift's own model. Xenon extends VMX
to 128 vector registers with encodings in primary opcodes 4, 5 and 6 whose
register fields are split (the low 5 bits in the usual places, the high
bits in bits 0 to 3, 5 and 10). No public manual describes them; the field
layouts, the opcode table and the semantics follow Xenia (`ppc_decode_data.h`,
`ppc_opcode_lookup_gen.cc`, `ppc_emit_altivec.cc` and its x64 sequences;
BSD-3-Clause, used as the source of facts) and are checked against
Xenia's corpus. None is checked on a Xenon.

Where VMX128 has a VMX counterpart it computes the same thing on the wider
register numbers, through the helpers of `vmx.sail` and `vmxfp.sail`.
VMX128's own instructions:
- vmaddfp128 (vD = vA × vB + vD), vmaddcfp128 (vD = vA × vD + vB) and
  vnmsubfp128 (vD = -(vA × vB - vD)), with the product rounded first as
  for vmaddfp;
- vmsum3fp128 and vmsum4fp128: the products rounded to single and summed
  in pairs, (x + y) + (z + w), splat to every element;
- vpermwi128: each word of vB chosen by two bits of an 8-bit immediate;
- vrlimi128: vB rotated left by z words, its words merged into vD where
  the 4-bit mask has a one (bit 3 for element 0);
- vpkd3d128 and vupkd3d128: Direct3D vertex formats (D3DCOLOR, the
  normalized shorts, 10:10:10:2 and 20:20:20:4 packed integers, which
  Xenon keeps as offsets from 3.0 in the float bits, and halves), packed
  into one, two or four words of vD selected by the mask and shift
  fields, or unpacked from the last words of vB. Halves convert with
  rounding toward zero (x86 F16C, as Xenia does). A format or mask Xenia
  does not handle leaves through `FpUnknown`. */

/* A 7-bit register number from its high and low parts. */
val VR7 : (bits(2), bits(5)) -> bits(7)
function VR7(h, l) = h @ l

/* vA of a VX128 form: bit 10, bit 5 and the low 5 bits. */
val VA7 : (bits(1), bits(1), bits(5)) -> bits(7)
function VA7(H, h, l) = H @ h @ l

/* x86 MAXPS then MINPS: `x` clamped to [lo, hi], a NaN giving lo. */
val VClamp : (bits(32), bits(32), bits(32)) -> bits(32)
function VClamp(x, lo, hi) = {
  let m : bits(32) = if FpCmp(FpDouble(x), FpDouble(lo)) == 0b0100 then x else lo;
  if FpCmp(FpDouble(m), FpDouble(hi)) == 0b1000 then m else hi
}

/* The half of the single `w`, rounded toward zero (FP core). */
val VHalf : bits(32) -> bits(16)
function VHalf(w) = {
  let core : bits(69) = FpCore(0xF, zeros(64), zero_extend(w, 64), zeros(64), 0b0000000);
  core[15 .. 0]
}

/* The single of the half `h`. */
val VFloat : bits(16) -> bits(32)
function VFloat(h) = {
  let core : bits(69) = FpCore(0xF, 0x0000000000000001, zero_extend(h, 64), zeros(64), 0b0000000);
  core[31 .. 0]
}

/* The packed form of vB in Direct3D format `ty`, as the four words the
   mask then takes from. */
val VD3DPack : (bits(128), bits(3)) -> bits(128)
function VD3DPack(b, ty) = {
  let x : bits(32) = VW(b, 0);
  let y : bits(32) = VW(b, 1);
  let z : bits(32) = VW(b, 2);
  let w : bits(32) = VW(b, 3);
  if ty == 0b000 then {
    zeros(96) @ VClamp(w, 0x40400000, 0x404000FF)[7 .. 0] @ VClamp(x, 0x40400000, 0x404000FF)[7 .. 0]
      @ VClamp(y, 0x40400000, 0x404000FF)[7 .. 0] @ VClamp(z, 0x40400000, 0x404000FF)[7 .. 0]
  } else if ty == 0b001 | ty == 0b100 then {
    let sx : bits(16) = VClamp(x, 0x403F8001, 0x40407FFF)[15 .. 0];
    let sy : bits(16) = VClamp(y, 0x403F8001, 0x40407FFF)[15 .. 0];
    let sz : bits(16) = VClamp(z, 0x403F8001, 0x40407FFF)[15 .. 0];
    let sw : bits(16) = VClamp(w, 0x403F8001, 0x40407FFF)[15 .. 0];
    if ty == 0b001 then zeros(96) @ sx @ sy else zeros(64) @ sx @ sy @ sz @ sw
  } else if ty == 0b010 then {
    let word : bits(32) =
      VClamp(w, 0x40400000, 0x40400003)[1 .. 0] @ VClamp(z, 0x403FFE01, 0x404001FF)[9 .. 0]
        @ VClamp(y, 0x403FFE01, 0x404001FF)[9 .. 0] @ VClamp(x, 0x403FFE01, 0x404001FF)[9 .. 0];
    word @ word @ word @ word
  } else if ty == 0b110 then
    zeros(64) @ VClamp(w, 0x40400000, 0x4040000F)[3 .. 0] @ VClamp(z, 0x40380001, 0x4047FFFF)[19 .. 0]
      @ VClamp(y, 0x40380001, 0x4047FFFF)[19 .. 0] @ VClamp(x, 0x40380001, 0x4047FFFF)[19 .. 0]
  else if ty == 0b011 then zeros(96) @ VHalf(x) @ VHalf(y)
  else zeros(64) @ VHalf(x) @ VHalf(y) @ VHalf(z) @ VHalf(w)
}

/* Word `i` of vD, or of the packed value `p` where the mask and shift put
   it. */
val VD3DPlace : (bits(128), bits(128), bits(2), bits(2)) -> bits(128)
function VD3DPlace(d, p, pack, shift) = {
  let p2 : bits(32) = VW(p, 2);
  let p3 : bits(32) = VW(p, 3);
  let d0 : bits(32) = VW(d, 0);
  let d1 : bits(32) = VW(d, 1);
  let d2 : bits(32) = VW(d, 2);
  let d3 : bits(32) = VW(d, 3);
  if pack == 0b01 then {
    if shift == 0b00 then d0 @ d1 @ d2 @ p3
    else if shift == 0b01 then d0 @ d1 @ p3 @ d3
    else if shift == 0b10 then d0 @ p3 @ d2 @ d3
    else p3 @ d1 @ d2 @ d3
  } else {
    if shift == 0b00 then d0 @ d1 @ p2 @ p3
    else if shift == 0b01 then d0 @ p2 @ p3 @ d3
    else if shift == 0b10 then p2 @ p3 @ d2 @ d3
    else if pack == 0b10 then p3 @ d1 @ d2 @ d3
    else d0 @ d1 @ d2 @ p2
  }
}

/* 3.0 plus the signed `n`-bit offset `v` in the float bits, or the QNaN
   for the most negative offset. */
val VD3DOff : (bits(32), int) -> bits(32)
function VD3DOff(v, n) = {
  let s : bits(32) = sign_extend(slice(v, 0, n), 32);
  let min : bits(32) = sign_extend(0b1 @ zeros(n - 1), 32);
  if s == min then 0x7FC00000 else add_bits(0x40400000, s)
}

/* vB's last words unpacked from Direct3D format `ty`. */
val VD3DUnpack : (bits(128), bits(3)) -> bits(128)
function VD3DUnpack(b, ty) = {
  let b2 : bits(32) = VW(b, 2);
  let b3 : bits(32) = VW(b, 3);
  if ty == 0b000 then
    (0x3F8000 @ b3[23 .. 16]) @ (0x3F8000 @ b3[15 .. 8]) @ (0x3F8000 @ b3[7 .. 0]) @ (0x3F8000 @ b3[31 .. 24])
  else if ty == 0b001 then
    VD3DOff(zero_extend(b3[31 .. 16], 32), 16) @ VD3DOff(zero_extend(b3[15 .. 0], 32), 16) @ 0x00000000 @ 0x3F800000
  else if ty == 0b100 then
    VD3DOff(zero_extend(b2[31 .. 16], 32), 16) @ VD3DOff(zero_extend(b2[15 .. 0], 32), 16)
      @ VD3DOff(zero_extend(b3[31 .. 16], 32), 16) @ VD3DOff(zero_extend(b3[15 .. 0], 32), 16)
  else if ty == 0b010 then
    VD3DOff(zero_extend(b3[9 .. 0], 32), 10) @ VD3DOff(zero_extend(b3[19 .. 10], 32), 10)
      @ VD3DOff(zero_extend(b3[29 .. 20], 32), 10) @ add_bits(0x3F800000, zero_extend(b3[31 .. 30], 32))
  else if ty == 0b110 then {
    let v : bits(64) = b2 @ b3;
    VD3DOff(zero_extend(v[19 .. 0], 32), 20) @ VD3DOff(zero_extend(v[39 .. 20], 32), 20)
      @ VD3DOff(zero_extend(v[59 .. 40], 32), 20) @ add_bits(0x3F800000, zero_extend(v[63 .. 60], 32))
  }
  else if ty == 0b011 then VFloat(b3[31 .. 16]) @ VFloat(b3[15 .. 0]) @ 0x00000000 @ 0x3F800000
  else VFloat(b2[31 .. 16]) @ VFloat(b2[15 .. 0]) @ VFloat(b3[31 .. 16]) @ VFloat(b3[15 .. 0])
}

/* Opcode 5 */

/* op: 0 add, 1 subtract, 2 multiply, 3 vmaddfp128, 4 vmaddcfp128, 5
   vnmsubfp128, 6 vmsum3fp128, 7 vmsum4fp128. */
union clause ast = V128Fp : (bits(7), bits(7), bits(7), bits(3))
function clause decode (0b000101 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b0000 @ VAh : bits(1) @ 0b1 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Fp(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 0b000))
function clause decode (0b000101 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b0001 @ VAh : bits(1) @ 0b1 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Fp(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 0b001))
function clause decode (0b000101 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b0010 @ VAh : bits(1) @ 0b1 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Fp(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 0b010))
function clause decode (0b000101 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b0011 @ VAh : bits(1) @ 0b1 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Fp(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 0b011))
function clause decode (0b000101 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b0100 @ VAh : bits(1) @ 0b1 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Fp(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 0b100))
function clause decode (0b000101 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b0101 @ VAh : bits(1) @ 0b1 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Fp(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 0b101))
function clause decode (0b000101 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b0110 @ VAh : bits(1) @ 0b1 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Fp(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 0b110))
function clause decode (0b000101 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b0111 @ VAh : bits(1) @ 0b1 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Fp(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 0b111))
function clause execute (V128Fp(VD, VA, VB, op)) = {
  let a : bits(128) = rVR(VA);
  let b : bits(128) = rVR(VB);
  let d : bits(128) = rVR(VD);
  let nj : bool = VNJ();
  var r : bits(128) = zeros(128);
  if op == 0b110 | op == 0b111 then {
    let p0 : bits(64) = VFMul(VIn(VW(a, 0), nj), VIn(VW(b, 0), nj), nj);
    let p1 : bits(64) = VFMul(VIn(VW(a, 1), nj), VIn(VW(b, 1), nj), nj);
    let p2 : bits(64) = VFMul(VIn(VW(a, 2), nj), VIn(VW(b, 2), nj), nj);
    let p3 : bits(64) = VFMul(VIn(VW(a, 3), nj), VIn(VW(b, 3), nj), nj);
    let lo : bits(64) = VFAdd(p0, p1, nj);
    let hi : bits(64) = if op == 0b110 then p2 else VFAdd(p2, p3, nj);
    let s : bits(32) = FpSingle(VFAdd(lo, hi, nj));
    r = s @ s @ s @ s
  } else {
    foreach (i from 0 to 3) {
      let x : bits(32) =
        if op == 0b000 then VFArith(0b00, VW(a, i), VW(b, i), zeros(32), nj)
        else if op == 0b001 then VFArith(0b01, VW(a, i), VW(b, i), zeros(32), nj)
        else if op == 0b010 then FpSingle(VFMul(VIn(VW(a, i), nj), VIn(VW(b, i), nj), nj))
        else if op == 0b011 then VFArith(0b10, VW(a, i), VW(d, i), VW(b, i), nj)
        else if op == 0b100 then VFArith(0b10, VW(a, i), VW(b, i), VW(d, i), nj)
        else VFArith(0b11, VW(a, i), VW(d, i), VW(b, i), nj);
      r = VPut(r, 32, i, zero_extend(x, 64))
    }
  };
  wVR(VD, r)
}

/* op: 0-4 as VLogic (and, andc, or, xor, nor), 5 vsel128 (vD the mask),
   6 vslo128, 7 vsro128. */
union clause ast = V128Logic : (bits(7), bits(7), bits(7), bits(3))
function clause decode (0b000101 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b1000 @ VAh : bits(1) @ 0b1 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Logic(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 0b000))
function clause decode (0b000101 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b1001 @ VAh : bits(1) @ 0b1 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Logic(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 0b001))
function clause decode (0b000101 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b1011 @ VAh : bits(1) @ 0b1 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Logic(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 0b010))
function clause decode (0b000101 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b1100 @ VAh : bits(1) @ 0b1 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Logic(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 0b011))
function clause decode (0b000101 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b1010 @ VAh : bits(1) @ 0b1 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Logic(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 0b100))
function clause decode (0b000101 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b1101 @ VAh : bits(1) @ 0b1 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Logic(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 0b101))
function clause decode (0b000101 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b1110 @ VAh : bits(1) @ 0b1 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Logic(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 0b110))
function clause decode (0b000101 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b1111 @ VAh : bits(1) @ 0b1 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Logic(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 0b111))
function clause execute (V128Logic(VD, VA, VB, op)) = {
  let a : bits(128) = rVR(VA);
  let b : bits(128) = rVR(VB);
  let d : bits(128) = rVR(VD);
  let r : bits(128) =
    if op == 0b101 then or_vec(and_vec(b, d), and_vec(a, not_vec(d)))
    else if op == 0b110 then shift_bits_left(a, zero_extend(b[6 .. 3] @ 0b000, 128))
    else if op == 0b111 then shift_bits_right(a, zero_extend(b[6 .. 3] @ 0b000, 128))
    else VLogic(a, b, op);
  wVR(VD, r)
}

/* The VMX packs: `m` and `kind` as for VPack. */
union clause ast = V128Pack : (bits(7), bits(7), bits(7), int, bits(2))
function clause decode (0b000101 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b1000 @ VAh : bits(1) @ 0b0 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Pack(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 8, 0b10))
function clause decode (0b000101 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b1001 @ VAh : bits(1) @ 0b0 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Pack(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 8, 0b11))
function clause decode (0b000101 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b1010 @ VAh : bits(1) @ 0b0 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Pack(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 16, 0b10))
function clause decode (0b000101 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b1011 @ VAh : bits(1) @ 0b0 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Pack(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 16, 0b11))
function clause decode (0b000101 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b1100 @ VAh : bits(1) @ 0b0 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Pack(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 8, 0b00))
function clause decode (0b000101 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b1101 @ VAh : bits(1) @ 0b0 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Pack(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 8, 0b01))
function clause decode (0b000101 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b1110 @ VAh : bits(1) @ 0b0 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Pack(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 16, 0b00))
function clause decode (0b000101 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b1111 @ VAh : bits(1) @ 0b0 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Pack(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 16, 0b01))
function clause execute (V128Pack(VD, VA, VB, m, kind)) = {
  let (r, s) = VPackOf(rVR(VA), rVR(VB), m, kind);
  wVR(VD, r);
  VSat(s)
}

/* vperm128: the control in v0 to v7. */
union clause ast = V128Perm : (bits(7), bits(7), bits(7), bits(3))
function clause decode (0b000101 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b0 @ VC : bits(3) @ VAh : bits(1) @ 0b0 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Perm(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), VC))
function clause execute (V128Perm(VD, VA, VB, VC)) =
  wVR(VD, VPermute(rVR(VA), rVR(VB), rVR(0b0000 @ VC)))

/* Opcode 6 */

/* vrlw128, vslw128, vsraw128 and vsrw128 (VIntOp `op` on words). */
union clause ast = V128Shift : (bits(7), bits(7), bits(7), bits(5))
function clause decode (0b000110 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b0001 @ VAh : bits(1) @ 0b1 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Shift(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 0b10100))
function clause decode (0b000110 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b0011 @ VAh : bits(1) @ 0b1 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Shift(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 0b10001))
function clause decode (0b000110 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b0101 @ VAh : bits(1) @ 0b1 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Shift(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 0b10011))
function clause decode (0b000110 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b0111 @ VAh : bits(1) @ 0b1 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Shift(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 0b10010))
function clause execute (V128Shift(VD, VA, VB, op)) = {
  let (r, _) = VBin(rVR(VA), rVR(VB), 32, op);
  wVR(VD, r)
}

/* vmaxfp128 (op 0), vminfp128 (1), vmrghw128 (2), vmrglw128 (3). */
union clause ast = V128Word : (bits(7), bits(7), bits(7), bits(2))
function clause decode (0b000110 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b1010 @ VAh : bits(1) @ 0b0 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Word(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 0b00))
function clause decode (0b000110 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b1011 @ VAh : bits(1) @ 0b0 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Word(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 0b01))
function clause decode (0b000110 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b1100 @ VAh : bits(1) @ 0b0 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Word(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 0b10))
function clause decode (0b000110 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b1101 @ VAh : bits(1) @ 0b0 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Word(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 0b11))
function clause execute (V128Word(VD, VA, VB, op)) = {
  let a : bits(128) = rVR(VA);
  let b : bits(128) = rVR(VB);
  let nj : bool = VNJ();
  let r : bits(128) =
    if op == 0b10 then VW(a, 0) @ VW(b, 0) @ VW(a, 1) @ VW(b, 1)
    else if op == 0b11 then VW(a, 2) @ VW(b, 2) @ VW(a, 3) @ VW(b, 3)
    else {
      let max : bool = op == 0b00;
      VFMax(VW(a, 0), VW(b, 0), max, nj) @ VFMax(VW(a, 1), VW(b, 1), max, nj)
        @ VFMax(VW(a, 2), VW(b, 2), max, nj) @ VFMax(VW(a, 3), VW(b, 3), max, nj)
    };
  wVR(VD, r)
}

/* vupkhsb128 and vupklsb128; with vA field 0x60 they unpack halfwords
   (Xenia's table). Other vA values are not decoded. */
union clause ast = V128Unpack : (bits(7), bits(7), int, bool)
function clause decode (0b000110 @ VDl : bits(5) @ 0b00000 @ VBl : bits(5) @ 0b0 @ 0b1110 @ 0b0 @ 0b0 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Unpack(VR7(VDh, VDl), VR7(VBh, VBl), 8, true))
function clause decode (0b000110 @ VDl : bits(5) @ 0b00000 @ VBl : bits(5) @ 0b1 @ 0b1110 @ 0b1 @ 0b0 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Unpack(VR7(VDh, VDl), VR7(VBh, VBl), 16, true))
function clause decode (0b000110 @ VDl : bits(5) @ 0b00000 @ VBl : bits(5) @ 0b0 @ 0b1111 @ 0b0 @ 0b0 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Unpack(VR7(VDh, VDl), VR7(VBh, VBl), 8, false))
function clause decode (0b000110 @ VDl : bits(5) @ 0b00000 @ VBl : bits(5) @ 0b1 @ 0b1111 @ 0b1 @ 0b0 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Unpack(VR7(VDh, VDl), VR7(VBh, VBl), 16, false))
function clause execute (V128Unpack(VD, VB, n, high)) = {
  let b : bits(128) = rVR(VB);
  let k : int = VLanes(2 * n);
  let base : int = if high then 0 else k;
  var r : bits(128) = zeros(128);
  foreach (i from 0 to k - 1) {
    r = VPut(r, 2 * n, i, VSx(VEl(b, n, base + i), n))
  };
  wVR(VD, r)
}

/* vcmpeqfp128, vcmpgefp128, vcmpgtfp128, vcmpbfp128 (op 0 to 3) and
   vcmpequw128 (op 4). */
union clause ast = V128Cmp : (bits(7), bits(7), bits(7), bits(3), bits(1))
function clause decode (0b000110 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b000 @ Rc : bits(1) @ VAh : bits(1) @ 0b0 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Cmp(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 0b000, Rc))
function clause decode (0b000110 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b001 @ Rc : bits(1) @ VAh : bits(1) @ 0b0 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Cmp(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 0b001, Rc))
function clause decode (0b000110 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b010 @ Rc : bits(1) @ VAh : bits(1) @ 0b0 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Cmp(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 0b010, Rc))
function clause decode (0b000110 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b011 @ Rc : bits(1) @ VAh : bits(1) @ 0b0 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Cmp(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 0b011, Rc))
function clause decode (0b000110 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ 0b100 @ Rc : bits(1) @ VAh : bits(1) @ 0b0 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Cmp(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), 0b100, Rc))
function clause execute (V128Cmp(VD, VA, VB, op, Rc)) = {
  let a : bits(128) = rVR(VA);
  let b : bits(128) = rVR(VB);
  let nj : bool = VNJ();
  let r : bits(128) =
    if op == 0b100 then { let (x, _) = VBin(a, b, 32, 0b01110); x }
    else VFCmp(VW(a, 0), VW(b, 0), op[1 .. 0], nj) @ VFCmp(VW(a, 1), VW(b, 1), op[1 .. 0], nj)
      @ VFCmp(VW(a, 2), VW(b, 2), op[1 .. 0], nj) @ VFCmp(VW(a, 3), VW(b, 3), op[1 .. 0], nj);
  wVR(VD, r);
  if Rc == 0b1 then {
    if op == 0b011 then wCRField(0b110, 0b00 @ Bit(r == zeros(128)) @ 0b0)
    else VCR6(r)
  }
}

/* The VX128_3 forms: op 0 vcfpsxws128, 1 vcfpuxws128, 2 vcsxwfp128, 3
   vcuxwfp128, 4-7 vrfim128, vrfin128, vrfip128, vrfiz128, 8-11 vrefp128,
   vrsqrtefp128, vexptefp128, vlogefp128, 12 vspltw128, 13 vspltisw128. */
union clause ast = V128Unary : (bits(7), bits(5), bits(7), bits(4))
function clause decode (0b000110 @ VDl : bits(5) @ UIMM : bits(5) @ VBl : bits(5) @ 0b0100011 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Unary(VR7(VDh, VDl), UIMM, VR7(VBh, VBl), 0x0))
function clause decode (0b000110 @ VDl : bits(5) @ UIMM : bits(5) @ VBl : bits(5) @ 0b0100111 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Unary(VR7(VDh, VDl), UIMM, VR7(VBh, VBl), 0x1))
function clause decode (0b000110 @ VDl : bits(5) @ UIMM : bits(5) @ VBl : bits(5) @ 0b0101011 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Unary(VR7(VDh, VDl), UIMM, VR7(VBh, VBl), 0x2))
function clause decode (0b000110 @ VDl : bits(5) @ UIMM : bits(5) @ VBl : bits(5) @ 0b0101111 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Unary(VR7(VDh, VDl), UIMM, VR7(VBh, VBl), 0x3))
function clause decode (0b000110 @ VDl : bits(5) @ UIMM : bits(5) @ VBl : bits(5) @ 0b0110011 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Unary(VR7(VDh, VDl), UIMM, VR7(VBh, VBl), 0x4))
function clause decode (0b000110 @ VDl : bits(5) @ UIMM : bits(5) @ VBl : bits(5) @ 0b0110111 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Unary(VR7(VDh, VDl), UIMM, VR7(VBh, VBl), 0x5))
function clause decode (0b000110 @ VDl : bits(5) @ UIMM : bits(5) @ VBl : bits(5) @ 0b0111011 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Unary(VR7(VDh, VDl), UIMM, VR7(VBh, VBl), 0x6))
function clause decode (0b000110 @ VDl : bits(5) @ UIMM : bits(5) @ VBl : bits(5) @ 0b0111111 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Unary(VR7(VDh, VDl), UIMM, VR7(VBh, VBl), 0x7))
function clause decode (0b000110 @ VDl : bits(5) @ UIMM : bits(5) @ VBl : bits(5) @ 0b1100011 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Unary(VR7(VDh, VDl), UIMM, VR7(VBh, VBl), 0x8))
function clause decode (0b000110 @ VDl : bits(5) @ UIMM : bits(5) @ VBl : bits(5) @ 0b1100111 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Unary(VR7(VDh, VDl), UIMM, VR7(VBh, VBl), 0x9))
function clause decode (0b000110 @ VDl : bits(5) @ UIMM : bits(5) @ VBl : bits(5) @ 0b1101011 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Unary(VR7(VDh, VDl), UIMM, VR7(VBh, VBl), 0xA))
function clause decode (0b000110 @ VDl : bits(5) @ UIMM : bits(5) @ VBl : bits(5) @ 0b1101111 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Unary(VR7(VDh, VDl), UIMM, VR7(VBh, VBl), 0xB))
function clause decode (0b000110 @ VDl : bits(5) @ UIMM : bits(5) @ VBl : bits(5) @ 0b1110011 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Unary(VR7(VDh, VDl), UIMM, VR7(VBh, VBl), 0xC))
function clause decode (0b000110 @ VDl : bits(5) @ UIMM : bits(5) @ VBl : bits(5) @ 0b1110111 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Unary(VR7(VDh, VDl), UIMM, VR7(VBh, VBl), 0xD))
function clause execute (V128Unary(VD, UIMM, VB, op)) = {
  let b : bits(128) = rVR(VB);
  let nj : bool = VNJ();
  var r : bits(128) = zeros(128);
  var sat : bool = false;
  if op == 0xC then {
    let x : bits(32) = VW(b, unsigned(UIMM[1 .. 0]));
    r = x @ x @ x @ x
  } else if op == 0xD then {
    let x : bits(32) = sign_extend(UIMM, 32);
    r = x @ x @ x @ x
  } else {
    foreach (i from 0 to 3) {
      let w : bits(32) = VW(b, i);
      let (x, s) =
        if op == 0x0 then VFToInt(w, UIMM, true)
        else if op == 0x1 then VFToInt(w, UIMM, false)
        else if op == 0x2 then (VFFromInt(w, UIMM, true), false)
        else if op == 0x3 then (VFFromInt(w, UIMM, false), false)
        else if op == 0x4 then (VFRound(w, 0b11, nj), false)
        else if op == 0x5 then (VFRound(w, 0b00, nj), false)
        else if op == 0x6 then (VFRound(w, 0b10, nj), false)
        else if op == 0x7 then (VFRound(w, 0b01, nj), false)
        else if op == 0x8 then (VFEst(w, 0b00, nj), false)
        else if op == 0x9 then (VFEst(w, 0b01, nj), false)
        else if op == 0xA then (VFEst(w, 0b11, nj), false)
        else (VFEst(w, 0b10, nj), false);
      r = VPut(r, 32, i, zero_extend(x, 64));
      sat = sat | s
    }
  };
  wVR(VD, r);
  VSat(sat)
}

union clause ast = V128Upkd3d : (bits(7), bits(5), bits(7))
function clause decode (0b000110 @ VDl : bits(5) @ UIMM : bits(5) @ VBl : bits(5) @ 0b1111111 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Upkd3d(VR7(VDh, VDl), UIMM, VR7(VBh, VBl)))
function clause execute (V128Upkd3d(VD, UIMM, VB)) = {
  let ty : bits(3) = UIMM[4 .. 2];
  if ty == 0b111 then FpUnknown();
  wVR(VD, VD3DUnpack(rVR(VB), ty))
}

union clause ast = V128Pkd3d : (bits(7), bits(5), bits(7), bits(2))
function clause decode (0b000110 @ VDl : bits(5) @ IMM : bits(5) @ VBl : bits(5) @ 0b110 @ z : bits(2) @ 0b01 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Pkd3d(VR7(VDh, VDl), IMM, VR7(VBh, VBl), z))
function clause execute (V128Pkd3d(VD, IMM, VB, z)) = {
  let ty : bits(3) = IMM[4 .. 2];
  let pack : bits(2) = IMM[1 .. 0];
  if ty == 0b111 | pack == 0b00 then FpUnknown();
  wVR(VD, VD3DPlace(rVR(VD), VD3DPack(rVR(VB), ty), pack, z))
}

union clause ast = V128Rlimi : (bits(7), bits(4), bits(7), bits(2))
function clause decode (0b000110 @ VDl : bits(5) @ 0b0 @ IMM : bits(4) @ VBl : bits(5) @ 0b111 @ z : bits(2) @ 0b01 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Rlimi(VR7(VDh, VDl), IMM, VR7(VBh, VBl), z))
function clause execute (V128Rlimi(VD, IMM, VB, z)) = {
  let b : bits(128) = rVR(VB);
  let d : bits(128) = rVR(VD);
  var r : bits(128) = zeros(128);
  foreach (i from 0 to 3) {
    let take : bool = slice(IMM, 3 - i, 1) == 0b1;
    let k : int = i + unsigned(z);
    let x : bits(32) = if take then VW(b, if k >= 4 then k - 4 else k) else VW(d, i);
    r = VPut(r, 32, i, zero_extend(x, 64))
  };
  wVR(VD, r)
}

union clause ast = V128Permwi : (bits(7), bits(8), bits(7))
function clause decode (0b000110 @ VDl : bits(5) @ PERMl : bits(5) @ VBl : bits(5) @ 0b01 @ PERMh : bits(3) @ 0b01 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Permwi(VR7(VDh, VDl), PERMh @ PERMl, VR7(VBh, VBl)))
function clause execute (V128Permwi(VD, PERM, VB)) = {
  let b : bits(128) = rVR(VB);
  wVR(VD, VW(b, unsigned(PERM[7 .. 6])) @ VW(b, unsigned(PERM[5 .. 4])) @ VW(b, unsigned(PERM[3 .. 2])) @ VW(b, unsigned(PERM[1 .. 0])))
}

/* Opcode 4 */

union clause ast = V128Sldoi : (bits(7), bits(7), bits(7), bits(4))
function clause decode (0b000100 @ VDl : bits(5) @ VAl : bits(5) @ VBl : bits(5) @ VAH : bits(1) @ SH : bits(4) @ VAh : bits(1) @ 0b1 @ VDh : bits(2) @ VBh : bits(2)) = Some(V128Sldoi(VR7(VDh, VDl), VA7(VAH, VAh, VAl), VR7(VBh, VBl), SH))
function clause execute (V128Sldoi(VD, VA, VB, SH)) = wVR(VD, VShiftOctets(rVR(VA), rVR(VB), unsigned(SH)))

/* Loads: kind as for VLoadKind. */
union clause ast = V128Load : (bits(7), bits(5), bits(5), bits(3))
function clause decode (0b000100 @ VDl : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0000000 @ VDh : bits(2) @ 0b11) = Some(V128Load(VR7(VDh, VDl), RA, RB, 0b001))
function clause decode (0b000100 @ VDl : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0000100 @ VDh : bits(2) @ 0b11) = Some(V128Load(VR7(VDh, VDl), RA, RB, 0b010))
function clause decode (0b000100 @ VDl : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0001000 @ VDh : bits(2) @ 0b11) = Some(V128Load(VR7(VDh, VDl), RA, RB, 0b000))
function clause decode (0b000100 @ VDl : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0001100 @ VDh : bits(2) @ 0b11) = Some(V128Load(VR7(VDh, VDl), RA, RB, 0b000))
function clause decode (0b000100 @ VDl : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0101100 @ VDh : bits(2) @ 0b11) = Some(V128Load(VR7(VDh, VDl), RA, RB, 0b000))
function clause decode (0b000100 @ VDl : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1000000 @ VDh : bits(2) @ 0b11) = Some(V128Load(VR7(VDh, VDl), RA, RB, 0b011))
function clause decode (0b000100 @ VDl : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1000100 @ VDh : bits(2) @ 0b11) = Some(V128Load(VR7(VDh, VDl), RA, RB, 0b100))
function clause decode (0b000100 @ VDl : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1100000 @ VDh : bits(2) @ 0b11) = Some(V128Load(VR7(VDh, VDl), RA, RB, 0b011))
function clause decode (0b000100 @ VDl : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1100100 @ VDh : bits(2) @ 0b11) = Some(V128Load(VR7(VDh, VDl), RA, RB, 0b100))
function clause execute (V128Load(VD, RA, RB, kind)) = VLoadKind(VD, VEA(RA, RB), kind)

/* Stores: kind as for VStoreKind. */
union clause ast = V128Store : (bits(7), bits(5), bits(5), bits(3))
function clause decode (0b000100 @ VDl : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0011000 @ VDh : bits(2) @ 0b11) = Some(V128Store(VR7(VDh, VDl), RA, RB, 0b011))
function clause decode (0b000100 @ VDl : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0011100 @ VDh : bits(2) @ 0b11) = Some(V128Store(VR7(VDh, VDl), RA, RB, 0b000))
function clause decode (0b000100 @ VDl : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0111100 @ VDh : bits(2) @ 0b11) = Some(V128Store(VR7(VDh, VDl), RA, RB, 0b000))
function clause decode (0b000100 @ VDl : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1010000 @ VDh : bits(2) @ 0b11) = Some(V128Store(VR7(VDh, VDl), RA, RB, 0b100))
function clause decode (0b000100 @ VDl : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1010100 @ VDh : bits(2) @ 0b11) = Some(V128Store(VR7(VDh, VDl), RA, RB, 0b101))
function clause decode (0b000100 @ VDl : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1110000 @ VDh : bits(2) @ 0b11) = Some(V128Store(VR7(VDh, VDl), RA, RB, 0b100))
function clause decode (0b000100 @ VDl : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1110100 @ VDh : bits(2) @ 0b11) = Some(V128Store(VR7(VDh, VDl), RA, RB, 0b101))
function clause execute (V128Store(VS, RA, RB, kind)) = VStoreKind(VS, VEA(RA, RB), kind)
