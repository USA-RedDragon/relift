/* The PS2 vector units' instruction set, a Sail model of our own: here
 * VU0 in macro mode, the COP2 instructions of EE code. Loaded after
 * gen/r5900-fpu.sail, whose float circuits it uses lane by lane.
 *
 * Copyright (c) relift contributors, MIT. Written from the VU User's
 * Manual and the EE Core Instruction Set Manual (encodings, registers,
 * flags). The control registers' writable bits are what a console reads
 * back (ps2autotests cpu/vu0_macro/transfer). PCSX2 (GPL) was read for
 * facts only. Known answers: cpus/mips/tests/r5900_vu0.rs.
 *
 * State: 32 VF registers of four 32-bit lanes (x is bits 31..0, w bits
 * 127..96; VF0 reads 0, 0, 0, 1.0 and drops writes), 16 VI registers of 16
 * bits (VI0 reads 0), ACC, I, Q, R, and the status, MAC and clip flags.
 * rVF, wVF, rVI and wVI are cut functions (the lifter's register file).
 * VU0's data memory (4 KiB, quadword addresses) is VU_LoadQ and VU_StoreQ;
 * the control registers the runtime owns (TPC, VPU-STAT, FBRST, CMSAR1)
 * are VU_CtrlRead and VU_CtrlWrite, and VCALLMS is VU_CallMS.
 *
 * The model is cycle-free: macro-mode results and flags are written at
 * once. The interlocks (the I bit of QMFC2, CFC2, QMTC2 and CTC2, VCALLMS
 * while VU0 runs) are the runtime's.
 */

val rVF : bits(5) -> bits(128)
val wVF : (bits(5), bits(128)) -> unit
val rVI : bits(5) -> bits(16)
val wVI : (bits(5), bits(16)) -> unit
val VU_LoadQ : bits(16) -> bits(128)
val VU_StoreQ : (bits(16), bits(128)) -> unit
val VU_CtrlRead : bits(5) -> bits(32)
val VU_CtrlWrite : (bits(5), bits(32)) -> unit
val VU_CallMS : bits(16) -> unit
val MIPS_Cop2Usable : unit -> unit

register VU_ACC : bits(128)
register VU_STATUS : bits(32)
register VU_MAC : bits(32)
register VU_CLIP : bits(32)
register VU_R : bits(32)
register VU_I : bits(32)
register VU_Q : bits(32)
register VU_VI24 : bits(32)
register VU_CMSAR0 : bits(32)
register VU_CMSAR1 : bits(32)

/* lane i of a VF value: 0 x, 1 y, 2 z, 3 w */
val vl : (bits(128), int) -> bits(32)
function vl (v, i) = v[32 * i + 31 .. 32 * i]

/* lane sel of a VF value, chosen by value (no split per lane) */
val vsel : (bits(128), bits(2)) -> bits(32)
function vsel (v, sel) =
  if sel == 0b00 then vl(v, 0) else if sel == 0b01 then vl(v, 1) else if sel == 0b10 then vl(v, 2) else vl(v, 3)

/* whether dest names lane i (dest bit 3 is x) */
val vd : (bits(4), int) -> bool
function vd (dest, i) = dest[3 - i] == bitone

/* old with the lanes dest names taken from new */
val vmerge : (bits(4), bits(128), bits(128)) -> bits(128)
function vmerge (dest, old, new) = {
  let x = if vd(dest, 0) then vl(new, 0) else vl(old, 0);
  let y = if vd(dest, 1) then vl(new, 1) else vl(old, 1);
  let z = if vd(dest, 2) then vl(new, 2) else vl(old, 2);
  let w = if vd(dest, 3) then vl(new, 3) else vl(old, 3);
  w @ z @ y @ x
}

/* a lane in all four */
val vsplat : bits(32) -> bits(128)
function vsplat (x) = x @ x @ x @ x

/* ---- the float operations of one lane: ovf @ unf @ value */
val vu_op : (int, bits(32), bits(32), bits(32)) -> bits(34)
/* op 0 a + b, 1 a - b, 2 a * b, 3 acc + a * b, 4 acc - a * b */
function vu_op (op, acc, a, b) =
  if op == 0 then fp_add(a, b)
  else if op == 1 then fp_add(a, b ^ 0x80000000)
  else if op == 2 then fp_mul(a, b)
  else fp_madd(acc, a, b, op == 4)

/* The FMAC: the lanes dest names of op over a and b (and acc), with the
   MAC flags of those lanes (O 15..12, U 11..8, S 7..4, Z 3..0; x the
   high bit of each group) and the status flags they give. Gives the
   result; the caller writes it. */
val vu_fmac : (int, bits(4), bits(128), bits(128), bits(128)) -> bits(128)
function vu_fmac (op, dest, acc, a, b) = {
  var r : bits(128) = sail_zeros(128);
  var mac : bits(16) = 0x0000;
  foreach (i from 0 to 3) {
    if vd(dest, i) then {
      let x = vu_op(op, vl(acc, i), vl(a, i), vl(b, i));
      let v = x[31 .. 0];
      r[32 * i + 31 .. 32 * i] = v;
      let z : bits(16) = if fp_zero(v) then sail_shiftleft(0x0001, 3 - i) else 0x0000;
      let s : bits(16) = if v[31] == bitone then sail_shiftleft(0x0010, 3 - i) else 0x0000;
      let u : bits(16) = if x[32] == bitone then sail_shiftleft(0x0100, 3 - i) else 0x0000;
      let o : bits(16) = if x[33] == bitone then sail_shiftleft(0x1000, 3 - i) else 0x0000;
      mac = mac | z | s | u | o
    }
  };
  VU_MAC = zero_extend(mac);
  let zf : bits(32) = if (mac & 0x000F) != 0x0000 then 0x00000041 else 0x00000000;
  let sf : bits(32) = if (mac & 0x00F0) != 0x0000 then 0x00000082 else 0x00000000;
  let uf : bits(32) = if (mac & 0x0F00) != 0x0000 then 0x00000104 else 0x00000000;
  let of : bits(32) = if (mac & 0xF000) != 0x0000 then 0x00000208 else 0x00000000;
  VU_STATUS = (VU_STATUS & 0x00000FF0) | zf | sf | uf | of;
  r
}

/* ---- conversions: ITOFn is the integer over 2^n, FTOIn the float times
   2^n toward zero, saturating */
val vu_itof : (bits(32), int) -> bits(32)
function vu_itof (x, n) = {
  let f = fp_cvt_sw(x);
  if (n == 0) | fp_zero(f) then f
  else f[31] @ (f[30 .. 23] - to_bits(8, n)) @ f[22 .. 0]
}

val vu_ftoi : (bits(32), int) -> bits(32)
function vu_ftoi (x, n) =
  if (n == 0) | fp_zero(x) then fp_cvt_ws(x)
  else {
    let e : bits(9) = zero_extend(x[30 .. 23]) + to_bits(9, n);
    if e[8] == bitone then (if x[31] == bitone then 0x80000000 else 0x7FFFFFFF)
    else fp_cvt_ws(x[31] @ e[7 .. 0] @ x[22 .. 0])
  }

/* ---- the clip test of one lane against |w|: bits plus @ minus */
val vu_clip1 : (bits(32), bits(32)) -> bits(2)
function vu_clip1 (v, w) = {
  /* a denormal compares as zero of its sign */
  let a = if fp_zero(v) then v & 0x80000000 else v;
  let m = if fp_zero(w) then 0x00000000 else w & 0x7FFFFFFF;
  if ~(m <_u (a & 0x7FFFFFFF)) then 0b00
  else if a[31] == bitzero then 0b10 else 0b01
}

/* ---- the FDIV unit: Q, and I and D (status bits 4 and 5, sticky 10
   and 11) */
val vu_fdiv_flags : bits(2) -> unit
function vu_fdiv_flags (id) = {
  let i : bits(32) = if id[1] == bitone then 0x00000410 else 0x00000000;
  let d : bits(32) = if id[0] == bitone then 0x00000820 else 0x00000000;
  VU_STATUS = (VU_STATUS & 0x00000FCF) | i | d
}

/* ---- R: a 23-bit shift register under exponent 0x7F */
val vu_rnext : bits(32) -> bits(32)
function vu_rnext (r) = {
  let x = r[4] ^ r[22];
  0x3F800000 | (zero_extend(r[21 .. 0] @ x) & 0x007FFFFF)
}

/* ---- the VU0 control registers, as CFC2 reads them */
val vu_ctrl_read : bits(5) -> bits(32)
function vu_ctrl_read (n) =
  if n[4] == bitzero then zero_extend(rVI(n))
  else match n {
    0b10000 => VU_STATUS & 0x00000FFF,
    0b10001 => VU_MAC & 0x0000FFFF,
    0b10010 => VU_CLIP & 0x00FFFFFF,
    0b10011 => 0x00002E30,
    0b10100 => VU_R & 0x007FFFFF,
    0b10101 => VU_I,
    0b10110 => VU_Q,
    0b11000 => VU_VI24 & 0x00000C0C,
    0b11011 => VU_CMSAR0 & 0x0000FFFF,
    0b11111 => VU_CMSAR1 & 0x0000FFFF,
    0b11010 => VU_CtrlRead(n),
    0b11101 => VU_CtrlRead(n),
    0b11110 => VU_CtrlRead(n),
    _ => 0x00000000
  }

/* CTC2: what each register keeps of v */
val vu_ctrl_write : (bits(5), bits(32)) -> unit
function vu_ctrl_write (n, v) =
  if n[4] == bitzero then wVI(n, v[15 .. 0])
  else match n {
    /* only the sticky flags */
    0b10000 => VU_STATUS = (VU_STATUS & 0x0000003F) | (v & 0x00000FC0),
    0b10010 => VU_CLIP = v & 0x00FFFFFF,
    0b10100 => VU_R = 0x3F800000 | (v & 0x007FFFFF),
    0b10101 => VU_I = v,
    0b10110 => VU_Q = v,
    0b11000 => VU_VI24 = v & 0x00000C0C,
    0b11011 => VU_CMSAR0 = v & 0x0000FFFF,
    /* FBRST resets and breaks VU0 and VU1 */
    0b11100 => VU_CtrlWrite(n, v),
    /* CMSAR1 starts VU1 */
    0b11111 => { VU_CMSAR1 = v & 0x0000FFFF; VU_CtrlWrite(n, v) },
    _ => ()
  }

/* ---- instructions */

/* QMFC2, CFC2, QMTC2, CTC2 (bit 0 is the interlock bit) */
union clause ast = VU_Move : (bits(5), regno, regno)
function clause decode (0b010010 @ 0b00001 @ rt : regno @ fs : regno @ z : bits(10) @ i : bits(1)) = Some(VU_Move(0b00001, rt, fs))
function clause decode (0b010010 @ 0b00010 @ rt : regno @ fs : regno @ z : bits(10) @ i : bits(1)) = Some(VU_Move(0b00010, rt, fs))
function clause decode (0b010010 @ 0b00101 @ rt : regno @ fs : regno @ z : bits(10) @ i : bits(1)) = Some(VU_Move(0b00101, rt, fs))
function clause decode (0b010010 @ 0b00110 @ rt : regno @ fs : regno @ z : bits(10) @ i : bits(1)) = Some(VU_Move(0b00110, rt, fs))
function clause execute (VU_Move(op, rt, fs)) = {
  MIPS_Cop2Usable();
  match op {
    0b00001 => wGPRq(rt, rVF(fs)),
    0b00010 => wGPR(rt) = sign_extend(vu_ctrl_read(fs)),
    0b00101 => wVF(fs, rGPRq(rt)),
    _ => vu_ctrl_write(fs, rGPR(rt)[31 .. 0])
  }
}

/* coverage: ps2/modes ee.cop2.bc2f ee.cop2.bc2t ee.cop2.bc2fl ee.cop2.bc2tl */
/* BC2F, BC2T, BC2FL, BC2TL: the condition is VU0's busy signal */
union clause ast = VU_BC : (bit, bool, imm16)
function clause decode (0b010010 @ 0b01000 @ 0b00000 @ imm : imm16) = Some(VU_BC(bitzero, false, imm))
function clause decode (0b010010 @ 0b01000 @ 0b00001 @ imm : imm16) = Some(VU_BC(bitone, false, imm))
function clause decode (0b010010 @ 0b01000 @ 0b00010 @ imm : imm16) = Some(VU_BC(bitzero, true, imm))
function clause decode (0b010010 @ 0b01000 @ 0b00011 @ imm : imm16) = Some(VU_BC(bitone, true, imm))
function clause execute (VU_BC(tf, likely, imm)) = {
  MIPS_Cop2Usable();
  let busy = VU_CtrlRead(0b11101)[0];
  let offset : bits(64) = sign_extend(imm @ 0b00) + 4;
  if busy == tf then {
    execute_branch(PC + offset)
  } else if likely then {
    NextPC = PC + 8
  };
  NextInBranchDelay = 0b1
}

/* coverage: ps2/modes ee.cop2.lqc2 ee.cop2.sqc2 */
/* LQC2 and SQC2 */
union clause ast = VU_Mem : (bool, regno, regno, imm16)
function clause decode (0b110110 @ base : regno @ ft : regno @ imm : imm16) = Some(VU_Mem(true, base, ft, imm))
function clause decode (0b111110 @ base : regno @ ft : regno @ imm : imm16) = Some(VU_Mem(false, base, ft, imm))
function clause execute (VU_Mem(ld, base, ft, imm)) = {
  MIPS_Cop2Usable();
  /* the address's low 4 bits are ignored */
  let va : bits(64) = (rGPR(base) + sign_extend(imm)) & 0xFFFFFFFFFFFFFFF0;
  if ld then {
    let pa = TLBTranslate(va, LoadData);
    wVF(ft, MEMr_wrapper(pa, 16))
  } else {
    let pa = TLBTranslate(va, StoreData);
    MEMw_wrapper(pa, 16, rVF(ft))
  }
}

/* VIADD, VISUB, VIADDI, VIAND, VIOR: 16-bit, no flags */
union clause ast = VU_Int : (bits(6), regno, regno, regno)
function clause decode (0b010010 @ 0b1 @ z : bits(4) @ it : regno @ is : regno @ id : regno @ 0b110000) = Some(VU_Int(0b110000, it, is, id))
function clause decode (0b010010 @ 0b1 @ z : bits(4) @ it : regno @ is : regno @ id : regno @ 0b110001) = Some(VU_Int(0b110001, it, is, id))
function clause decode (0b010010 @ 0b1 @ z : bits(4) @ it : regno @ is : regno @ id : regno @ 0b110010) = Some(VU_Int(0b110010, it, is, id))
function clause decode (0b010010 @ 0b1 @ z : bits(4) @ it : regno @ is : regno @ id : regno @ 0b110100) = Some(VU_Int(0b110100, it, is, id))
function clause decode (0b010010 @ 0b1 @ z : bits(4) @ it : regno @ is : regno @ id : regno @ 0b110101) = Some(VU_Int(0b110101, it, is, id))
function clause execute (VU_Int(op, it, is, id)) = {
  MIPS_Cop2Usable();
  let s = rVI(is);
  let t = rVI(it);
  match op {
    0b110000 => wVI(id, s + t),
    0b110001 => wVI(id, s - t),
    /* VIADDI: vi[it] = vi[is] + imm5 (the id field) */
    0b110010 => wVI(it, s + sign_extend(id)),
    0b110100 => wVI(id, s & t),
    _ => wVI(id, s | t)
  }
}

/* VCALLMS imm15 and VCALLMSR (CMSAR0): start the VU0 microprogram at
   that instruction (64-bit word) index */
union clause ast = VU_Call : (bool, bits(15))
function clause decode (0b010010 @ 0b10000 @ imm : bits(15) @ 0b111000) = Some(VU_Call(false, imm))
function clause decode (0b010010 @ 0b10000 @ z : bits(15) @ 0b111001) = Some(VU_Call(true, z))
function clause execute (VU_Call(r, imm)) = {
  MIPS_Cop2Usable();
  VU_CallMS(if r then VU_CMSAR0[15 .. 0] else 0b0 @ imm)
}

/* the second operand of a special-1 FMAC form: ft, a lane of ft, I or Q */
val vu_s1_b : (bits(6), bits(128)) -> bits(128)
function vu_s1_b (f, t) =
  if f <_u 0b011100 then vsplat(vl(t, unsigned(f[1 .. 0])))
  else match f {
    0b011100 => vsplat(VU_Q),
    0b011101 => vsplat(VU_I),
    0b011110 => vsplat(VU_I),
    0b011111 => vsplat(VU_I),
    0b100000 => vsplat(VU_Q),
    0b100001 => vsplat(VU_Q),
    0b100010 => vsplat(VU_I),
    0b100011 => vsplat(VU_I),
    0b100100 => vsplat(VU_Q),
    0b100101 => vsplat(VU_Q),
    0b100110 => vsplat(VU_I),
    0b100111 => vsplat(VU_I),
    _ => t
  }

/* fs.yzx and ft.zxy of the outer products */
val vu_yzx : bits(128) -> bits(128)
function vu_yzx (v) = vl(v, 3) @ vl(v, 0) @ vl(v, 2) @ vl(v, 1)
val vu_zxy : bits(128) -> bits(128)
function vu_zxy (v) = vl(v, 3) @ vl(v, 1) @ vl(v, 0) @ vl(v, 2)

/* the special-1 forms: VADD, VSUB, VMUL, VMADD, VMSUB, VMAX, VMINI with
   their bc, I and Q operands, and VOPMSUB */
union clause ast = VU_S1 : (bits(6), bits(4), regno, regno, regno)
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b000000) = Some(VU_S1(0b000000, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b000001) = Some(VU_S1(0b000001, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b000010) = Some(VU_S1(0b000010, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b000011) = Some(VU_S1(0b000011, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b000100) = Some(VU_S1(0b000100, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b000101) = Some(VU_S1(0b000101, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b000110) = Some(VU_S1(0b000110, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b000111) = Some(VU_S1(0b000111, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b001000) = Some(VU_S1(0b001000, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b001001) = Some(VU_S1(0b001001, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b001010) = Some(VU_S1(0b001010, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b001011) = Some(VU_S1(0b001011, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b001100) = Some(VU_S1(0b001100, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b001101) = Some(VU_S1(0b001101, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b001110) = Some(VU_S1(0b001110, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b001111) = Some(VU_S1(0b001111, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b010000) = Some(VU_S1(0b010000, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b010001) = Some(VU_S1(0b010001, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b010010) = Some(VU_S1(0b010010, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b010011) = Some(VU_S1(0b010011, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b010100) = Some(VU_S1(0b010100, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b010101) = Some(VU_S1(0b010101, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b010110) = Some(VU_S1(0b010110, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b010111) = Some(VU_S1(0b010111, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b011000) = Some(VU_S1(0b011000, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b011001) = Some(VU_S1(0b011001, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b011010) = Some(VU_S1(0b011010, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b011011) = Some(VU_S1(0b011011, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b011100) = Some(VU_S1(0b011100, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b011101) = Some(VU_S1(0b011101, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b011110) = Some(VU_S1(0b011110, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b011111) = Some(VU_S1(0b011111, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b100000) = Some(VU_S1(0b100000, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b100001) = Some(VU_S1(0b100001, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b100010) = Some(VU_S1(0b100010, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b100011) = Some(VU_S1(0b100011, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b100100) = Some(VU_S1(0b100100, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b100101) = Some(VU_S1(0b100101, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b100110) = Some(VU_S1(0b100110, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b100111) = Some(VU_S1(0b100111, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b101000) = Some(VU_S1(0b101000, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b101001) = Some(VU_S1(0b101001, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b101010) = Some(VU_S1(0b101010, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b101011) = Some(VU_S1(0b101011, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b101100) = Some(VU_S1(0b101100, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b101101) = Some(VU_S1(0b101101, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b101110) = Some(VU_S1(0b101110, dest, ft, fs, fd))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ fd : regno @ 0b101111) = Some(VU_S1(0b101111, dest, ft, fs, fd))
function clause execute (VU_S1(f, dest, ft, fs, fd)) = {
  MIPS_Cop2Usable();
  let a = rVF(fs);
  let t = rVF(ft);
  let b = vu_s1_b(f, t);
  /* the operation: 0 add, 1 sub, 2 mul, 3 madd, 4 msub, 5 max, 6 mini */
  let op : int = match f[5 .. 2] {
    0b0000 => 0, 0b0001 => 1, 0b0010 => 3, 0b0011 => 4,
    0b0100 => 5, 0b0101 => 6, 0b0110 => 2,
    _ => match f {
      0b011100 => 2, 0b011101 => 5, 0b011110 => 2, 0b011111 => 6,
      0b100000 => 0, 0b100001 => 3, 0b100010 => 0, 0b100011 => 3,
      0b100100 => 1, 0b100101 => 4, 0b100110 => 1, 0b100111 => 4,
      0b101000 => 0, 0b101001 => 3, 0b101010 => 2, 0b101011 => 5,
      0b101100 => 1, 0b101101 => 4, 0b101110 => 7, _ => 6
    }
  };
  if (op == 5) | (op == 6) then {
    let x = if op == 5 then fp_max(vl(a, 0), vl(b, 0)) else fp_min(vl(a, 0), vl(b, 0));
    let y = if op == 5 then fp_max(vl(a, 1), vl(b, 1)) else fp_min(vl(a, 1), vl(b, 1));
    let z = if op == 5 then fp_max(vl(a, 2), vl(b, 2)) else fp_min(vl(a, 2), vl(b, 2));
    let w = if op == 5 then fp_max(vl(a, 3), vl(b, 3)) else fp_min(vl(a, 3), vl(b, 3));
    wVF(fd, vmerge(dest, rVF(fd), w @ z @ y @ x))
  } else if op == 7 then {
    /* VOPMSUB: fd.xyz = ACC.xyz - fs.yzx * ft.zxy */
    let r = vu_fmac(4, 0b1110, VU_ACC, vu_yzx(a), vu_zxy(t));
    wVF(fd, vmerge(0b1110, rVF(fd), r))
  } else {
    let r = vu_fmac(op, dest, VU_ACC, a, b);
    wVF(fd, vmerge(dest, rVF(fd), r))
  }
}

/* the special-2 forms: the ACC forms, conversions, VABS, VCLIP, VNOP,
   the moves, VU0 memory, the FDIV unit, VI moves and R */
union clause ast = VU_S2 : (bits(7), bits(4), regno, regno)
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00000 @ 0b1111 @ 0b00) = Some(VU_S2(0b0000000, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00000 @ 0b1111 @ 0b01) = Some(VU_S2(0b0000001, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00000 @ 0b1111 @ 0b10) = Some(VU_S2(0b0000010, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00000 @ 0b1111 @ 0b11) = Some(VU_S2(0b0000011, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00001 @ 0b1111 @ 0b00) = Some(VU_S2(0b0000100, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00001 @ 0b1111 @ 0b01) = Some(VU_S2(0b0000101, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00001 @ 0b1111 @ 0b10) = Some(VU_S2(0b0000110, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00001 @ 0b1111 @ 0b11) = Some(VU_S2(0b0000111, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00010 @ 0b1111 @ 0b00) = Some(VU_S2(0b0001000, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00010 @ 0b1111 @ 0b01) = Some(VU_S2(0b0001001, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00010 @ 0b1111 @ 0b10) = Some(VU_S2(0b0001010, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00010 @ 0b1111 @ 0b11) = Some(VU_S2(0b0001011, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00011 @ 0b1111 @ 0b00) = Some(VU_S2(0b0001100, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00011 @ 0b1111 @ 0b01) = Some(VU_S2(0b0001101, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00011 @ 0b1111 @ 0b10) = Some(VU_S2(0b0001110, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00011 @ 0b1111 @ 0b11) = Some(VU_S2(0b0001111, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00100 @ 0b1111 @ 0b00) = Some(VU_S2(0b0010000, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00100 @ 0b1111 @ 0b01) = Some(VU_S2(0b0010001, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00100 @ 0b1111 @ 0b10) = Some(VU_S2(0b0010010, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00100 @ 0b1111 @ 0b11) = Some(VU_S2(0b0010011, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00101 @ 0b1111 @ 0b00) = Some(VU_S2(0b0010100, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00101 @ 0b1111 @ 0b01) = Some(VU_S2(0b0010101, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00101 @ 0b1111 @ 0b10) = Some(VU_S2(0b0010110, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00101 @ 0b1111 @ 0b11) = Some(VU_S2(0b0010111, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00110 @ 0b1111 @ 0b00) = Some(VU_S2(0b0011000, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00110 @ 0b1111 @ 0b01) = Some(VU_S2(0b0011001, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00110 @ 0b1111 @ 0b10) = Some(VU_S2(0b0011010, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00110 @ 0b1111 @ 0b11) = Some(VU_S2(0b0011011, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00111 @ 0b1111 @ 0b00) = Some(VU_S2(0b0011100, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00111 @ 0b1111 @ 0b01) = Some(VU_S2(0b0011101, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00111 @ 0b1111 @ 0b10) = Some(VU_S2(0b0011110, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b00111 @ 0b1111 @ 0b11) = Some(VU_S2(0b0011111, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b01000 @ 0b1111 @ 0b00) = Some(VU_S2(0b0100000, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b01000 @ 0b1111 @ 0b01) = Some(VU_S2(0b0100001, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b01000 @ 0b1111 @ 0b10) = Some(VU_S2(0b0100010, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b01000 @ 0b1111 @ 0b11) = Some(VU_S2(0b0100011, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b01001 @ 0b1111 @ 0b00) = Some(VU_S2(0b0100100, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b01001 @ 0b1111 @ 0b01) = Some(VU_S2(0b0100101, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b01001 @ 0b1111 @ 0b10) = Some(VU_S2(0b0100110, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b01001 @ 0b1111 @ 0b11) = Some(VU_S2(0b0100111, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b01010 @ 0b1111 @ 0b00) = Some(VU_S2(0b0101000, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b01010 @ 0b1111 @ 0b01) = Some(VU_S2(0b0101001, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b01010 @ 0b1111 @ 0b10) = Some(VU_S2(0b0101010, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b01011 @ 0b1111 @ 0b00) = Some(VU_S2(0b0101100, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b01011 @ 0b1111 @ 0b01) = Some(VU_S2(0b0101101, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b01011 @ 0b1111 @ 0b10) = Some(VU_S2(0b0101110, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b01011 @ 0b1111 @ 0b11) = Some(VU_S2(0b0101111, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b01100 @ 0b1111 @ 0b00) = Some(VU_S2(0b0110000, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b01100 @ 0b1111 @ 0b01) = Some(VU_S2(0b0110001, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b01101 @ 0b1111 @ 0b00) = Some(VU_S2(0b0110100, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b01101 @ 0b1111 @ 0b01) = Some(VU_S2(0b0110101, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b01101 @ 0b1111 @ 0b10) = Some(VU_S2(0b0110110, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b01101 @ 0b1111 @ 0b11) = Some(VU_S2(0b0110111, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b01110 @ 0b1111 @ 0b00) = Some(VU_S2(0b0111000, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b01110 @ 0b1111 @ 0b01) = Some(VU_S2(0b0111001, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b01110 @ 0b1111 @ 0b10) = Some(VU_S2(0b0111010, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b01110 @ 0b1111 @ 0b11) = Some(VU_S2(0b0111011, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b01111 @ 0b1111 @ 0b00) = Some(VU_S2(0b0111100, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b01111 @ 0b1111 @ 0b01) = Some(VU_S2(0b0111101, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b01111 @ 0b1111 @ 0b10) = Some(VU_S2(0b0111110, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b01111 @ 0b1111 @ 0b11) = Some(VU_S2(0b0111111, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b10000 @ 0b1111 @ 0b00) = Some(VU_S2(0b1000000, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b10000 @ 0b1111 @ 0b01) = Some(VU_S2(0b1000001, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b10000 @ 0b1111 @ 0b10) = Some(VU_S2(0b1000010, dest, ft, fs))
function clause decode (0b010010 @ 0b1 @ dest : bits(4) @ ft : regno @ fs : regno @ 0b10000 @ 0b1111 @ 0b11) = Some(VU_S2(0b1000011, dest, ft, fs))
function clause execute (VU_S2(k, dest, ft, fs)) = {
  MIPS_Cop2Usable();
  let a = rVF(fs);
  let t = rVF(ft);
  if (k <_u 0b0010000) | ((0b0010111 <_u k) & (k <_u 0b0110000) & (k != 0b0011101) & (k != 0b0011111) & (k != 0b0101111)) then {
    /* the ACC forms: the second operand as for special 1 */
    let f : bits(6) = if k <_u 0b0010000 then k[5 .. 0] else if k <_u 0b0011100 then 0b011 @ k[2 .. 0] else k[5 .. 0];
    let b = if k <_u 0b0011100 then vsplat(vl(t, unsigned(k[1 .. 0]))) else vu_s1_b(f, t);
    let op : int = match k {
      0b0000000 => 0, 0b0000001 => 0, 0b0000010 => 0, 0b0000011 => 0,
      0b0000100 => 1, 0b0000101 => 1, 0b0000110 => 1, 0b0000111 => 1,
      0b0001000 => 3, 0b0001001 => 3, 0b0001010 => 3, 0b0001011 => 3,
      0b0001100 => 4, 0b0001101 => 4, 0b0001110 => 4, 0b0001111 => 4,
      0b0011000 => 2, 0b0011001 => 2, 0b0011010 => 2, 0b0011011 => 2,
      0b0011100 => 2, 0b0011110 => 2,
      0b0100000 => 0, 0b0100001 => 3, 0b0100010 => 0, 0b0100011 => 3,
      0b0100100 => 1, 0b0100101 => 4, 0b0100110 => 1, 0b0100111 => 4,
      0b0101000 => 0, 0b0101001 => 3, 0b0101010 => 2, 0b0101100 => 1,
      0b0101101 => 4, _ => 8
    };
    if op == 8 then {
      /* VOPMULA: ACC.xyz = fs.yzx * ft.zxy */
      let r = vu_fmac(2, 0b1110, VU_ACC, vu_yzx(a), vu_zxy(t));
      VU_ACC = vmerge(0b1110, VU_ACC, r)
    } else {
      let r = vu_fmac(op, dest, VU_ACC, a, b);
      VU_ACC = vmerge(dest, VU_ACC, r)
    }
  } else match k {
    0b0010000 => wVF(ft, vmerge(dest, t, vu_itof(vl(a, 3), 0) @ vu_itof(vl(a, 2), 0) @ vu_itof(vl(a, 1), 0) @ vu_itof(vl(a, 0), 0))),
    0b0010001 => wVF(ft, vmerge(dest, t, vu_itof(vl(a, 3), 4) @ vu_itof(vl(a, 2), 4) @ vu_itof(vl(a, 1), 4) @ vu_itof(vl(a, 0), 4))),
    0b0010010 => wVF(ft, vmerge(dest, t, vu_itof(vl(a, 3), 12) @ vu_itof(vl(a, 2), 12) @ vu_itof(vl(a, 1), 12) @ vu_itof(vl(a, 0), 12))),
    0b0010011 => wVF(ft, vmerge(dest, t, vu_itof(vl(a, 3), 15) @ vu_itof(vl(a, 2), 15) @ vu_itof(vl(a, 1), 15) @ vu_itof(vl(a, 0), 15))),
    0b0010100 => wVF(ft, vmerge(dest, t, vu_ftoi(vl(a, 3), 0) @ vu_ftoi(vl(a, 2), 0) @ vu_ftoi(vl(a, 1), 0) @ vu_ftoi(vl(a, 0), 0))),
    0b0010101 => wVF(ft, vmerge(dest, t, vu_ftoi(vl(a, 3), 4) @ vu_ftoi(vl(a, 2), 4) @ vu_ftoi(vl(a, 1), 4) @ vu_ftoi(vl(a, 0), 4))),
    0b0010110 => wVF(ft, vmerge(dest, t, vu_ftoi(vl(a, 3), 12) @ vu_ftoi(vl(a, 2), 12) @ vu_ftoi(vl(a, 1), 12) @ vu_ftoi(vl(a, 0), 12))),
    0b0010111 => wVF(ft, vmerge(dest, t, vu_ftoi(vl(a, 3), 15) @ vu_ftoi(vl(a, 2), 15) @ vu_ftoi(vl(a, 1), 15) @ vu_ftoi(vl(a, 0), 15))),
    /* VABS */
    0b0011101 => wVF(ft, vmerge(dest, t, a & 0x7FFFFFFF7FFFFFFF7FFFFFFF7FFFFFFF)),
    /* VCLIPw.xyz fs, ft: six new bits under the 18 older ones */
    0b0011111 => {
      let w = vl(t, 3);
      /* bit 0 +x, bit 1 -x, bit 2 +y, ...; vu_clip1 gives plus @ minus */
      let cx = vu_clip1(vl(a, 0), w);
      let cy = vu_clip1(vl(a, 1), w);
      let cz = vu_clip1(vl(a, 2), w);
      let six : bits(6) = cz[0] @ cz[1] @ cy[0] @ cy[1] @ cx[0] @ cx[1];
      VU_CLIP = (sail_shiftleft(VU_CLIP, 6) | zero_extend(six)) & 0x00FFFFFF
    },
    0b0101111 => (),
    /* VMOVE, VMR32 */
    0b0110000 => wVF(ft, vmerge(dest, t, a)),
    0b0110001 => wVF(ft, vmerge(dest, t, vl(a, 0) @ vl(a, 3) @ vl(a, 2) @ vl(a, 1))),
    /* VLQI, VSQI, VLQD, VSQD: is (fs) and it (ft) count quadwords */
    0b0110100 => {
      let p = rVI(fs);
      wVF(ft, vmerge(dest, t, VU_LoadQ(p)));
      wVI(fs, p + 0x0001)
    },
    0b0110101 => {
      let p = rVI(ft);
      VU_StoreQ(p, vmerge(dest, VU_LoadQ(p), a));
      wVI(ft, p + 0x0001)
    },
    0b0110110 => {
      let p = rVI(fs) - 0x0001;
      wVI(fs, p);
      wVF(ft, vmerge(dest, t, VU_LoadQ(p)))
    },
    0b0110111 => {
      let p = rVI(ft) - 0x0001;
      wVI(ft, p);
      VU_StoreQ(p, vmerge(dest, VU_LoadQ(p), a))
    },
    /* VDIV Q, fs.fsf, ft.ftf; VSQRT Q, ft.ftf; VRSQRT Q, fs.fsf, ft.ftf
       (fsf is dest bits 1..0, ftf bits 3..2) */
    0b0111000 => {
      let r = fp_div(vsel(a, dest[1 .. 0]), vsel(t, dest[3 .. 2]));
      vu_fdiv_flags(r[33 .. 32]);
      VU_Q = r[31 .. 0]
    },
    0b0111001 => {
      let r = fp_sqrt(vsel(t, dest[3 .. 2]));
      vu_fdiv_flags(r[33] @ 0b0);
      VU_Q = r[31 .. 0]
    },
    0b0111010 => {
      let r = fp_rsqrt(vsel(a, dest[1 .. 0]), vsel(t, dest[3 .. 2]));
      vu_fdiv_flags(r[33 .. 32]);
      VU_Q = r[31 .. 0]
    },
    0b0111011 => (),
    /* VMTIR it, fs.fsf; VMFIR ft, is */
    0b0111100 => wVI(ft, vsel(a, dest[1 .. 0])[15 .. 0]),
    0b0111101 => {
      let v : bits(32) = sign_extend(rVI(fs));
      wVF(ft, vmerge(dest, t, vsplat(v)))
    },
    /* VILWR it, (is): one lane, low 16 bits; VISWR it, (is): the lanes
       dest names get vi[it] */
    0b0111110 => {
      let q = VU_LoadQ(rVI(fs));
      let v = if vd(dest, 0) then vl(q, 0) else if vd(dest, 1) then vl(q, 1) else if vd(dest, 2) then vl(q, 2) else vl(q, 3);
      wVI(ft, v[15 .. 0])
    },
    0b0111111 => {
      let p = rVI(fs);
      let v : bits(32) = zero_extend(rVI(ft));
      VU_StoreQ(p, vmerge(dest, VU_LoadQ(p), vsplat(v)))
    },
    /* VRNEXT, VRGET, VRINIT, VRXOR */
    0b1000000 => {
      let r = vu_rnext(VU_R);
      VU_R = r;
      wVF(ft, vmerge(dest, t, vsplat(r)))
    },
    0b1000001 => wVF(ft, vmerge(dest, t, vsplat(0x3F800000 | (VU_R & 0x007FFFFF)))),
    0b1000010 => VU_R = 0x3F800000 | (vsel(a, dest[1 .. 0]) & 0x007FFFFF),
    _ => VU_R = 0x3F800000 | ((VU_R ^ vsel(a, dest[1 .. 0])) & 0x007FFFFF)
  }
}