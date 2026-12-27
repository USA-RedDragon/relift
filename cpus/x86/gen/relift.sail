// relift's entry into the Sail x86 model (sail-x86, MIT): one decode
// clause per opcode map, each running the model's decode_execute on the
// template word of cpus/x86/src/decode.rs (opcode, the byte after it, the
// legacy prefixes and the map in bits 31:30). The generator's cut gives
// scan_prefixes and fetch their values from that word and the instruction
// bytes.

// The profile's CPU (cpus/x86/src/profile.rs) sets OF by RCL and RCR
// whenever the masked count is not 0, also when the count modulo the
// operand size plus one is 0 and nothing rotates; the model keeps OF then,
// one choice of the value the manuals leave undefined.
$relift patch exec_rc* OF = blend(old_OF, OF, c_nz); ==> OF = blend(old_OF, OF, is_nonzero(to_bits(6, masked)));

// BSF and BSR write the whole 64-bit register by its index, which would
// split their templates on the register fields; through the GPRRef the
// cut reads and writes the register the template's word names.
$relift patch dispatch_2byte_gpr let old : qword = GPR[reg.gpr_idx]; ==> let old : qword = read_gpr_ref(64, reg);
$relift patch dispatch_2byte_gpr GPR[reg.gpr_idx] = blend(GPR[reg.gpr_idx], kept, zf) ==> write_gpr_ref(64, reg, blend(read_gpr_ref(64, reg), kept, zf))

// The model's push and pop write and read at SS.base + SP directly, past
// seg_linear, so in long mode a canonical RSP at the edge of a half
// (push from 0xFFFF800000000000 writes at 0xFFFF7FFFFFFFFFF8) reached
// memory with no check. The manuals fault it: "#SS(0) If a memory address
// referencing the SS segment is in a non-canonical form" (SDM Vol.2B PUSH,
// POP, CALL, RET, ENTER, LEAVE, PUSHF, POPF, 64-Bit Mode Exceptions). Both
// helpers raise it as seg_linear does for every other SS access; outside
// long mode nothing changes.
val relift_stack_canonical : qword -> unit
function relift_stack_canonical(linear) =
  if cur_mode == LongMode then {
    let high : bits(17) = if CR4[12] == 0b1 then sign_extend(linear[63..56]) else linear[63..47];
    if high != zeros() & high != ones() then raise_SS0()
  }
$relift patch push write_mem(get_seg_base(SS) + zero_extend(new_sp), v); ==> relift_stack_canonical(get_seg_base(SS) + zero_extend(new_sp));\n  write_mem(get_seg_base(SS) + zero_extend(new_sp), v);
$relift patch pop let x : bits('n) = read_mem(get_seg_base(SS) + zero_extend(sp)); ==> relift_stack_canonical(get_seg_base(SS) + zero_extend(sp));\n  let x : bits('n) = read_mem(get_seg_base(SS) + zero_extend(sp));

// Whether VEX.vvvv names a register is a bit of the template word
// (cpus/x86/src/decode.rs VEX_V); vvvv itself is a lift-time value no
// template splits on.
val relift_vex_v : unit -> bool
$relift patch vex_form_valid (if pfx.vex_vvvv != 0 then 2 else 0) ==> (if relift_vex_v() then 2 else 0)

// XINUSE, the init-optimization bitmap that XSAVEOPT, XSAVEC, XGETBV with
// ECX = 1 and XSTATE_BV report, is 1 for every enabled component. This is
// the one place relift's reference for x86 state is the manuals' allowed
// behavior and not the Zen 4: "It is possible for XINUSE[i] to be 1 even
// when state component i is in its initial configuration. On a processor
// that does not support the init optimization, XINUSE[i] is always 1 for
// every value of i" (SDM Vol.1 section 13.6); the APM leaves it
// implementation-dependent (Vol.4 XSAVE). The Zen 4 tracks it in its
// register renamer by instruction history (zero idioms, VEX.128 writes and
// VZEROUPPER clear it; any legacy SSE write sets the AVX bit), which no
// program can rely on across CPUs.
function xinuse() = XCR0

// A VEX write zeroes the register above its vector length: the whole
// register is written, the value under zeros of a known width, so the
// evaluator never assigns a slice of zeros() whose width it would infer.
function write_simd(vl, idx, v) = match vl {
  128 => ZMM[idx] = sail_zeros(384) @ v,
  256 => ZMM[idx] = sail_zeros(256) @ v,
  _ => ZMM[idx] = v
}

// VZEROALL and VZEROUPPER: the zeros are given their width.
$relift patch dispatch_vex_0f_int ZMM[i] = zeros() ==> ZMM[i] = sail_zeros(384) @ sail_zeros(128)
$relift patch dispatch_vex_0f_int ZMM[i][511..128] = zeros() ==> ZMM[i] = sail_zeros(384) @ ZMM[i][127..0]

// VPINSRW and VPEXTRW: the word goes in and out with masks and shifts, as
// its position is known only at lift time.
$relift patch dispatch_vex_0f_int result[(16 * sel + 15) .. (16 * sel)] = x; ==> result = (result & ~(zero_extend(128, 0xFFFF) << (16 * sel))) | (zero_extend(128, x) << (16 * sel));
$relift patch dispatch_vex_0f_int let result : word = src[(16 * sel + 15) .. (16 * sel)]; ==> let result : word = (src >> (16 * sel))[15..0];

// VSHUFPS ymm: the high lane's elements are taken from the high 128 bits,
// so no 256-bit value is shifted by an amount known only at lift time.
$relift patch dispatch_vex_0f_fp velem(32, src1, s0) ==> velem(32, src1[127..0], s0)
$relift patch dispatch_vex_0f_fp velem(32, src1, s1) ==> velem(32, src1[127..0], s1)
$relift patch dispatch_vex_0f_fp velem(32, src2, s2) ==> velem(32, src2[127..0], s2)
$relift patch dispatch_vex_0f_fp velem(32, src2, s3) ==> velem(32, src2[127..0], s3)
$relift patch dispatch_vex_0f_fp velem(32, src1, s0 + 4) ==> velem(32, src1[255..128], s0)
$relift patch dispatch_vex_0f_fp velem(32, src1, s1 + 4) ==> velem(32, src1[255..128], s1)
$relift patch dispatch_vex_0f_fp velem(32, src2, s2 + 4) ==> velem(32, src2[255..128], s2)
$relift patch dispatch_vex_0f_fp velem(32, src2, s3 + 4) ==> velem(32, src2[255..128], s3)

// VBLENDVPS, VBLENDVPD and VPBLENDVB name the mask register in imm8[7:4],
// whose top bit outside 64-bit mode is ignored (the SDM's /is4 operand:
// "In 32-bit mode the MSB is ignored"; the Zen 4 agrees).
$relift patch dispatch_vex_0f3a let mask_idx : simd_idx = unsigned(imm[7..4]); ==> let mask_idx : simd_idx = if cur_mode == LongMode then unsigned(imm[7..4]) else unsigned(imm[6..4]);

// VMASKMOVPS and VMASKMOVPD loads read each element only where its mask
// bit is set, as VPMASKMOV does in the model, so a masked-off element on an
// unmapped page does not fault (SDM VMASKMOV: "Faults occur only due to
// mask-bit required memory accesses"); the model reads the whole operand.
val relift_mask_load128 : forall 'eb, 'eb in {32, 64}. (int('eb), qword, xmmword) -> xmmword
function relift_mask_load128(eb, a, mask) = {
  var result : xmmword = sail_zeros(128);
  foreach (i from 0 to (128 / eb - 1)) {
    if mask[i * eb + eb - 1] == 0b1 then
      result = result | (zero_extend(128, (read_mem(eb, a + to_bits(64, i * (eb / 8))) : bits('eb))) << (i * eb))
  };
  result
}
val relift_mask_load : forall 'vl 'eb, 'vl in {128, 256} & 'eb in {32, 64}. (int('vl), int('eb), qword, bits('vl)) -> bits('vl)
function relift_mask_load(vl, eb, a, mask) = match vl {
  128 => relift_mask_load128(eb, a, mask[127..0]),
  _ => relift_mask_load128(eb, a + 0x0000000000000010, mask[255..128]) @ relift_mask_load128(eb, a, mask[127..0])
}
val relift_vptest_zero : forall 'vl, 'vl in {128, 256}. (int('vl), bits('vl), bits('vl)) -> bit
function relift_vptest_zero(vl, a, b) = match vl {
  128 => is_zero(a & b),
  _ => is_zero((a[127..0] & b[127..0]) | (a[255..128] & b[255..128]))
}
$relift patch dispatch_vex_0f38_arith ZF = is_zero(src1 & src2);\n    CF = is_zero(~(src1) & src2); ==> ZF = relift_vptest_zero(vl, src1, src2);\n    CF = relift_vptest_zero(vl, ~(src1), src2);

$relift patch dispatch_vex_0f38_arith let data : ymmword = read_mem(m); ==> let data : ymmword = relift_mask_load(256, if op == 44 then 32 else 64, seg_linear(m, 32), mask);
$relift patch dispatch_vex_0f38_arith let data : xmmword = read_mem(m); ==> let data : xmmword = relift_mask_load(128, if op == 44 then 32 else 64, seg_linear(m, 16), mask);

$relift patch dispatch_vex_0f3a let src : ymmword = decode_vex_src(256, src2); ==> let src = decode_vex_src(vl, src2);
$relift patch dispatch_vex_0f3a src[(lane_base + sel * 64 + 63)..(lane_base + sel * 64)] ==> velem(64, src[(lane_base + 127)..lane_base], sel)
$relift patch dispatch_vex_0f38_arith write_simd(vl, dst, read_mem(m)) ==> write_simd(vl, dst, read_mem(vl, m))
$relift patch dispatch_vex_0f38_arith var result : ymmword = zeros();\n            foreach (i from 0 to 3) {\n              if mask[(i * 64 + 63)] == 0b1 then\n                result[(i * 64 + 63) .. (i * 64)] = read_mem(64, a + to_bits(64, i * 8))\n            }; ==> let result = relift_mask_load(256, 64, a, mask);
$relift patch dispatch_vex_0f38_arith var result : xmmword = zeros();\n            foreach (i from 0 to 1) {\n              if mask[(i * 64 + 63)] == 0b1 then\n                result[(i * 64 + 63) .. (i * 64)] = read_mem(64, a + to_bits(64, i * 8))\n            }; ==> let result = relift_mask_load(128, 64, a, mask);
$relift patch dispatch_vex_0f38_arith var result : ymmword = zeros();\n            foreach (i from 0 to 7) {\n              if mask[(i * 32 + 31)] == 0b1 then\n                result[(i * 32 + 31) .. (i * 32)] = read_mem(32, a + to_bits(64, i * 4))\n            }; ==> let result = relift_mask_load(256, 32, a, mask);
$relift patch dispatch_vex_0f38_arith var result : xmmword = zeros();\n            foreach (i from 0 to 3) {\n              if mask[(i * 32 + 31)] == 0b1 then\n                result[(i * 32 + 31) .. (i * 32)] = read_mem(32, a + to_bits(64, i * 4))\n            }; ==> let result = relift_mask_load(128, 32, a, mask);

val __X86Decode : bits(32) -> unit

scattered function __X86Decode

function clause __X86Decode (0b00 @ _ : bits(30)) = decode_execute()

function clause __X86Decode (0b01 @ _ : bits(30)) = decode_execute()

function clause __X86Decode (0b10 @ _ : bits(30)) = decode_execute()

function clause __X86Decode (0b11 @ _ : bits(30)) = decode_execute()

end __X86Decode

// The equality of any type, as the Sail library's generic_equality.sail
// (which the model includes and the shared frontend does not load) gives it.
val eq_anything = pure {_: "eq_anything"} : forall ('a : Type). ('a, 'a) -> bool

overload operator == = {eq_anything}

val neq_anything = pure {_: "neq_anything"} : forall ('a : Type). ('a, 'a) -> bool

overload operator != = {neq_anything}

// RET imm16 (C2) adds imm16 to RSP after the pop through `v(RSP)`, a read
// with no width, so the `zero_extend` beside it has none to take and the
// opcode did not generate. Both widths are written out: the model's own
// meaning, 64-bit RSP plus the zero-extended immediate.
$relift patch decode_execute v(64, RSP) = v(RSP) + zero_extend(imm) ==> v(64, RSP) = v(64, RSP) + zero_extend(64, imm)

// Far CALL and far JMP through memory (FF /3, FF /5) change CS through the
// descriptor tables, which flat 32-bit user code has no use for: they raise
// #UD here, so the rest of group 5 (INC, DEC, near CALL and JMP, PUSH of
// memory) lifts.
$relift patch dispatch_group5 let (far_offset, far_selector) = read_far_pointer(far_pointer_offset_size(os), m); ==> raise_UD(); let far_offset : bits(32) = zeros(32); let far_selector : bits(16) = zeros(16);
$relift patch dispatch_group5 exec_far_call(far_selector, far_offset, os) ==> ()
$relift patch dispatch_group5 exec_far_jmp(far_selector, far_offset, os) ==> ()

// DIV with a 64-bit operand divides a 128-bit unsigned dividend, which the
// templates' 128-bit integers hold only as unsigned values: the quotient
// and the overflow check are unsigned (relift_udiv, relift_uge), which is
// the same for the narrower forms, whose dividends are below 2^64.
$relift patch exec_div let quotient = dividend / divisor; ==> let quotient = relift_udiv(dividend, divisor);
$relift patch exec_div if quotient >= pow2(os) then raise_DE(); ==> if relift_uge(quotient, pow2(os)) then raise_DE();

val relift_udiv : (int, int) -> int
val relift_uge : (int, int) -> bool

// The profile's CPU leaves a register destination of CMPXCHG alone when the
// comparison fails, also with a 32-bit operand in 64-bit mode, where the
// model writes it back and so zero-extends it (measured: 0F B1 D1 with RCX
// all ones and EAX unequal keeps RCX's high half). A memory destination is
// still written back, as both manuals have it.
$relift patch dispatch_2byte_gpr v(os, dest) = blend(dest_val, src, ZF); ==> match dest { RM_reg(_) => if ZF == 0b1 then v(os, dest) = src, RM_mem(_) => v(os, dest) = blend(dest_val, src, ZF) };
// The x87 stack registers at a run-time physical index (TOP plus i): the
// cut selects among the eight slots (relift_st_get) or writes each with a
// select (relift_st_set).
val relift_st_get : range(0, 7) -> fp80
val relift_st_set : (range(0, 7), fp80) -> unit

function x87_read_st(i) = relift_st_get(x87_physical(i))

function x87_write_st(i, v) = {
  let phys = x87_physical(i);
  relift_st_set(phys, v);
  x87_mark_valid(phys)
}

function x87_push(v) = {
  let new_top = x87_physical(-1);
  x87_set_top(new_top);
  relift_st_set(new_top, v);
  x87_mark_valid(new_top)
}

function x87_pop() = {
  let cur_top = x87_top();
  let result = relift_st_get(cur_top);
  x87_mark_empty(cur_top);
  x87_set_top(x87_physical(1));
  result
}

// The saturating adds and subtracts build their clamp with zero_extend of
// one bit to the type variable's width, which the shared frontend cannot
// infer from a let annotation; the width is given.
$relift patch sat_* zero_extend(0b1) << ('n - 1) ==> zero_extend('n, 0b1) << ('n - 1)

// PINSRW mm: the word is inserted with masks, as its position is known
// only at lift time.
$relift patch dispatch_mmx d[(lo + 15) .. lo] = v(src); ==> let w16 : word = v(src);\n      d = (d & ~(0x000000000000FFFF << lo)) | ((zero_extend(64, w16) : qword) << lo);

// PEXTRW mm reads the word with a shift for the same reason.
$relift patch dispatch_mmx let w : word = x[(lo + 15) .. lo]; ==> let w : word = (x >> lo)[15 .. 0];

// PINSRW xmm: the widths of the mask and of the inserted word are given.
$relift patch dispatch_2byte_sse_int let mask : xmmword = ~(zero_extend(0xFFFF) << (sel * 16)); ==> let mask : xmmword = ~(zero_extend(128, 0xFFFF) << (sel * 16));
$relift patch dispatch_2byte_sse_int | (zero_extend(x) << (sel * 16)) ==> | (zero_extend(128, x) << (sel * 16))

// SSE4.1 inserts and extracts: widths given, and elements read from the
// low 128 bits with shifts.
$relift patch insert_byte ~(zero_extend(0xFF) << shift) ==> ~(zero_extend(128, 0xFF) << shift)
$relift patch insert_byte (zero_extend(b) << shift) ==> (zero_extend(128, b) << shift)
$relift patch insert_dword ~(zero_extend(0xFFFFFFFF) << shift) ==> ~(zero_extend(128, 0xFFFFFFFF) << shift)
$relift patch insert_dword (zero_extend(d) << shift) ==> (zero_extend(128, d) << shift)
$relift patch dispatch_3byte_3a_sse_int velem(8, ZMM[xreg], imm[3..0]) ==> velem(8, ZMM[xreg][127..0], imm[3..0])
$relift patch dispatch_3byte_3a_sse_fp velem(16, ZMM[xreg], sel) ==> velem(16, ZMM[xreg][127..0], sel)
$relift patch dispatch_3byte_3a_sse_fp velem(32, ZMM[xreg], imm[1..0]) ==> velem(32, ZMM[xreg][127..0], imm[1..0])
$relift patch exec_insertps b[(src_sel * 32 + 31) .. (src_sel * 32)] ==> (b >> (src_sel * 32))[31 .. 0]
$relift patch mpsadbw let s0 : byte = src[(src_off + 7) .. src_off]; ==> let s32 : dword = (src >> src_off)[31 .. 0];\n  let s0 : byte = s32[7 .. 0];
$relift patch mpsadbw src[(src_off + 15) .. (src_off + 8)] ==> s32[15 .. 8]
$relift patch mpsadbw src[(src_off + 23) .. (src_off + 16)] ==> s32[23 .. 16]
$relift patch mpsadbw src[(src_off + 31) .. (src_off + 24)] ==> s32[31 .. 24]
$relift patch mpsadbw let d0 : byte = dst[(base + 7) .. base]; ==> let d32 : dword = (dst >> base)[31 .. 0];\n    let d0 : byte = d32[7 .. 0];
$relift patch mpsadbw dst[(base + 15) .. (base + 8)] ==> d32[15 .. 8]
$relift patch mpsadbw dst[(base + 23) .. (base + 16)] ==> d32[23 .. 16]
$relift patch mpsadbw dst[(base + 31) .. (base + 24)] ==> d32[31 .. 24]

// CRC32 counts its bytes from the operand's width.
$relift patch crc32c foreach (i from 0 to (n - 1)) { ==> foreach (i from 0 to (length(data) / 8 - 1)) {

// PALIGNR xmm: the 256-bit concatenation shifted by the immediate is
// taken apart into 128-bit shifts.
$relift patch dispatch_3byte_3a_sse_int let concat : ymmword = read_simd(xreg) @ src_xmm;\n      ZMM[xreg][127..0] = (concat >> (unsigned(imm) * 8))[127..0] ==> let pa_s : nat = unsigned(imm);\n      let pa_d : xmmword = read_simd(xreg);\n      ZMM[xreg][127..0] = if pa_s >= 32 then zeros(128) else if pa_s >= 16 then pa_d >> ((pa_s - 16) * 8) else if pa_s == 0 then src_xmm else (src_xmm >> (pa_s * 8)) | (pa_d << ((16 - pa_s) * 8))

// The fences, which the model leaves empty: MFENCE is a sequentially
// consistent fence; LFENCE an acquire and SFENCE a release fence, the
// order they add to the x86 memory model for the accesses relift lifts
// (SFENCE for the weakly ordered non-temporal stores).
val relift_fence : int -> unit
$relift patch dispatch_2byte_gpr // /5 mod=11: LFENCE\n            () ==> // /5 mod=11: LFENCE\n            relift_fence(1)
$relift patch dispatch_2byte_gpr // MFENCE\n            MP_NONE => (), ==> // MFENCE\n            MP_NONE => relift_fence(3),
$relift patch dispatch_2byte_gpr RM_mem(m) => cache_line_access(m),\n          RM_reg(_) => (), ==> RM_mem(m) => cache_line_access(m),\n          RM_reg(_) => relift_fence(2),

// The profile's CPU (Zen 4, measured by the kat-fp mmx vectors and fld1
// three times, emms, fnstsw: 2800 before, 0000 after) sets TOP to 0 at
// EMMS as at any MMX instruction; the manuals say only that the tags
// become empty.
$relift patch dispatch_2byte_gpr x87_tw = 0xFFFF;\n      x87_mmx_last = true ==> x87_tw = 0xFFFF;\n      x87_sw[13..11] = 0b000;\n      x87_mmx_last = true

// FXSAVE and XSAVE of the x87 component as the profile's CPU (Zen 4)
// writes it, measured with an image filled with AAH first: every byte the
// manuals leave undefined is 0, the pointers and opcode are 0 while FSW.ES
// is 0, and the high word of a register MMX wrote is its bits 79:64 (FFFFH).
function xsave_x87(base, w, fx) = {
  let pointers : bool = x87_sw[7] == bitone;
  let fop : bits(11) = if pointers then x87_fop else zeros();
  let fip : qword = if pointers then x87_fip else zeros();
  let fdp : qword = if pointers then x87_fdp else zeros();
  let fcs : word = if pointers then x87_saved_selector(x87_fcs) else zeros();
  let fds : word = if pointers then x87_saved_selector(x87_fds) else zeros();
  write_mem(base, x87_cw);
  write_mem(base + 2, x87_sw);
  write_mem(base + 4, ftw_full_to_abridged(x87_tw));
  write_mem(base + 5, 0x00);
  write_mem(base + 6, 0b00000 @ fop);
  if w then {
    write_mem(base + 8, fip);
    write_mem(base + 16, fdp)
  } else {
    write_mem(base + 8, fip[31..0]);
    write_mem(base + 12, 0x0000 @ fcs);
    write_mem(base + 16, fdp[31..0]);
    write_mem(base + 20, 0x0000 @ fds)
  };
  foreach (i from 0 to 7) {
    let st : fp80 = x87_read_st(i);
    write_mem(base + 32 + 16 * i, st);
    write_mem(48, base + 32 + 16 * i + 10, zeros(48))
  }
}

// The control word's reserved bits as the profile's CPU (Zen 4) loads
// them: FLDCW FFFFH reads back 1F7FH and FLDCW 0 reads back 0040H, so bits
// 15:13 and 7 read 0 and bit 6 reads 1.
function x87_set_cw(cw) = {
  x87_cw = (cw & 0x1F3F) | 0x0040;
  x87_update_es()
}

// FXRSTOR and XRSTOR of the x87 component as the profile's CPU (Zen 4)
// loads it: the opcode and pointers are loaded whatever the recomputed
// FSW.ES is (FNSTENV after FXRSTOR of an image with ES 0 gives them back).
function xrstor_x87(base, w, fx) = {
  let cw : word = read_mem(base);
  x87_set_cw(cw);
  let sw : word = read_mem(base + 2);
  x87_set_sw(sw);
  let ftw : byte = read_mem(base + 4);
  x87_tw = ftw_abridged_to_full(ftw);
  let rstr : bool = ~(fx) & has_rstr_fp_err_ptrs;
  let no_selectors : bool = w | rstr & cur_mode == LongMode;
  let fop : word = read_mem(base + 6);
  x87_fop = fop[10..0];
  if w then {
    let fip : qword = read_mem(base + 8);
    let fdp : qword = read_mem(base + 16);
    x87_fip = fip;
    x87_fdp = fdp
  } else {
    let fip : dword = read_mem(base + 8);
    let fdp : dword = read_mem(base + 16);
    x87_fip = zero_extend(fip);
    x87_fdp = zero_extend(fdp)
  };
  let fcs : word = read_mem(base + 12);
  let fds : word = read_mem(base + 20);
  x87_fcs = if no_selectors then zeros() else fcs;
  x87_fds = if no_selectors then zeros() else fds;
  foreach (i from 0 to 7) {
    let st : fp80 = read_mem(base + 32 + 16 * i);
    relift_st_set(x87_physical(i), st)
  }
}

// XSAVE, XSAVEOPT, XSAVEC, XSAVES, XRSTOR and XRSTORS: the model's, with
// XINUSE as above. Every component they touch is in RFBM = EDX:EAX & XCR0,
// so a component XCR0 lacks (the profile has no opmask, ZMM or AMX state,
// whose registers the cut does not configure) is never saved, restored or
// initialized; the guards below say so where the dynamic mask would hide it.
val relift_unsupported : unit -> unit
$relift patch xsave_standard if save[5] == bitone ==> if XCR0[5] == bitone & save[5] == bitone
$relift patch xrstor_standard if to_restore[5] == bitone ==> if XCR0[5] == bitone & to_restore[5] == bitone
$relift patch xrstor_standard if to_init[5] == bitone ==> if XCR0[5] == bitone & to_init[5] == bitone
$relift patch xsave_standard if save[6] == bitone ==> if XCR0[6] == bitone & save[6] == bitone
$relift patch xrstor_standard if to_restore[6] == bitone ==> if XCR0[6] == bitone & to_restore[6] == bitone
$relift patch xrstor_standard if to_init[6] == bitone ==> if XCR0[6] == bitone & to_init[6] == bitone
$relift patch xsave_standard if save[7] == bitone ==> if XCR0[7] == bitone & save[7] == bitone
$relift patch xrstor_standard if to_restore[7] == bitone ==> if XCR0[7] == bitone & to_restore[7] == bitone
$relift patch xrstor_standard if to_init[7] == bitone ==> if XCR0[7] == bitone & to_init[7] == bitone
$relift patch xsave_standard if save[17] == bitone ==> if XCR0[17] == bitone & save[17] == bitone
$relift patch xrstor_standard if to_restore[17] == bitone ==> if XCR0[17] == bitone & to_restore[17] == bitone
$relift patch xrstor_standard if to_init[17] == bitone ==> if XCR0[17] == bitone & to_init[17] == bitone
$relift patch xsave_standard if save[18] == bitone ==> if XCR0[18] == bitone & save[18] == bitone
$relift patch xrstor_standard if to_restore[18] == bitone ==> if XCR0[18] == bitone & to_restore[18] == bitone
$relift patch xrstor_standard if to_init[18] == bitone ==> if XCR0[18] == bitone & to_init[18] == bitone
$relift patch exec_xsavec if rfbm[i] == bitone then ==> if XCR0[i] == bitone & rfbm[i] == bitone then
$relift patch xrstor_compacted if rfbm[i] == bitone then ==> if XCR0[i] == bitone & rfbm[i] == bitone then
$relift patch xrstor_check_xfd if rfbm[18] == bitone ==> if XCR0[18] == bitone & rfbm[18] == bitone

// CLFLUSH, CLFLUSHOPT and CLWB fault as a byte load does and change no
// state; the lifted form is that byte load, its value unused.
function cache_line_access(m) = {
  let _ : byte = read_mem(m);
  ()
}

// RDFSBASE, RDGSBASE, WRFSBASE and WRGSBASE are #UD: CR4.FSGSBASE is clear
// for the programs relift runs (neither CPUID nor the auxiliary vector
// offers it), and outside 64-bit mode they are #UD anyway. Without their
// segment cache the register forms of 0F AE, the fences among them, lift.
// So do TPAUSE, UMWAIT and UMONITOR, which the profile's CPU lacks, and
// LDMXCSR and STMXCSR, which have no register form.
$relift patch dispatch_2byte_gpr if pfx.has_rep & reg_field <= 3 then {\n        if CR4[16] != 0b1 then raise_UD();\n        match dest {\n          RM_reg(r) => match (reg_field, pfx.rex_w) {\n            // F3 0F AE /0 mod=11: RDFSBASE r32/r64\n            (0, true)  => v(r) = SegCache[FS].seg_base,\n            (0, false) => v(r) = SegCache[FS].seg_base[31..0],\n            // F3 0F AE /1 mod=11: RDGSBASE r32/r64\n            (1, true)  => v(r) = SegCache[GS].seg_base,\n            (1, false) => v(r) = SegCache[GS].seg_base[31..0],\n            // F3 0F AE /2 mod=11: WRFSBASE r32/r64\n            (2, true)  => SegCache[FS].seg_base = v(64, r),\n            (2, false) => SegCache[FS].seg_base = zero_extend(v(32, r)),\n            // F3 0F AE /3 mod=11: WRGSBASE r32/r64\n            (3, true)  => SegCache[GS].seg_base = v(64, r),\n            (3, false) => SegCache[GS].seg_base = zero_extend(v(32, r)),\n            _ => raise_UD(),\n          },\n          RM_mem(_) => raise_UD(),\n        }\n      } else match reg_field { ==> if pfx.has_rep & reg_field <= 3 then {\n        raise_UD()\n      } else match reg_field {
$relift patch dispatch_2byte_gpr 2 => { check_cr0_sse(); load_mxcsr(rm_mem(dest)) }, ==> 2 => match dest { RM_mem(_) => { check_cr0_sse(); load_mxcsr(rm_mem(dest)) }, _ => raise_UD() },
$relift patch dispatch_2byte_gpr 3 => { check_cr0_sse(); rm_mem(dest) = __stmxcsr() }, ==> 3 => match dest { RM_mem(_) => { check_cr0_sse(); rm_mem(dest) = __stmxcsr() }, _ => raise_UD() },
$relift patch dispatch_2byte_gpr MP_66   => exec_tpause_umwait(r, false), ==> MP_66   => raise_UD(),
$relift patch dispatch_2byte_gpr MP_F2   => exec_tpause_umwait(r, true), ==> MP_F2   => raise_UD(),
$relift patch dispatch_2byte_gpr MP_F3   => exec_umonitor(r, pfx), ==> MP_F3   => raise_UD(),

// The profile's CPU (Zen 4) has no VMX: VMXON, VMPTRLD, VMCLEAR and VMPTRST
// are #UD (checked by the native vectors of kat-fp's cmpxchg class).
function exec_vmxon(addr) = {
  raise_UD()
}
function exec_vmptrld(addr) = {
  raise_UD()
}
function exec_vmclear(addr) = {
  raise_UD()
}
function exec_vmptrst(addr) = {
  raise_UD()
}

// The model's FP compare has no signaling form: COMISS, COMISD and the
// CMPPS predicates LT, LE, NLT and NLE (imm8 bits 1:0 of 01 or 10) raise
// IE for a QNaN operand, UCOMISS and the others only for an SNaN.
val __f32_compare_s : (dword, dword) -> FPCompareResult
val __f64_compare_s : (qword, qword) -> FPCompareResult

val fp_compare_s : forall 'n, 'n in {32, 64}. (bits('n), bits('n)) -> FPCompareResult
function fp_compare_s(a, b) = match 'n {
  32 => __f32_compare_s(a, b), 64 => __f64_compare_s(a, b)
}

val set_eflags_fp_compare_s : forall 'n, 'n in {32, 64}. (bits('n), bits('n)) -> unit
function set_eflags_fp_compare_s(a, b) = {
  match fp_compare_s(a, b) {
    FP_UNORDERED => { ZF = 0b1; PF = 0b1; CF = 0b1 },
    FP_GT        => { ZF = 0b0; PF = 0b0; CF = 0b0 },
    FP_LT        => { ZF = 0b0; PF = 0b0; CF = 0b1 },
    FP_EQ        => { ZF = 0b1; PF = 0b0; CF = 0b0 },
  };
  OF = 0b0; SF = 0b0; AF = 0b0
}

function cmp_pred(a, b, pred) = {
  let p : bits(2) = pred[1..0];
  let signals : bool = (p == 0b01) | (p == 0b10);
  let r : FPCompareResult = if signals then fp_compare_s(a, b) else fp_compare(a, b);
  sign_extend(eval_fp_predicate(r, pred[3..0]))
}

$relift patch dispatch_2byte_sse_fp // 0F 2F: COMISS/COMISD\n    47 => {\n      let mp = get_mandatory_prefix(pfx);\n      let modrm = fetch(1);\n      let xreg = modrm_xreg(modrm, pfx);\n      let src = modrm_xrm(modrm, pfx);\n      if mp == MP_NONE\n      then set_eflags_fp_compare( ==> // 0F 2F: COMISS/COMISD\n    47 => {\n      let mp = get_mandatory_prefix(pfx);\n      let modrm = fetch(1);\n      let xreg = modrm_xreg(modrm, pfx);\n      let src = modrm_xrm(modrm, pfx);\n      if mp == MP_NONE\n      then set_eflags_fp_compare_s(
$relift patch dispatch_2byte_sse_fp decode_scalar_src(src))\n      else set_eflags_fp_compare(read_simd(128, xreg)[63..0] : qword, decode_scalar_src(src))\n    },\n    // 0F 50 ==> decode_scalar_src(src))\n      else set_eflags_fp_compare_s(read_simd(128, xreg)[63..0] : qword, decode_scalar_src(src))\n    },\n    // 0F 50

// RCPSS, RCPPS, RSQRTSS and RSQRTPS give the CPU's own approximations,
// not yet measured: they refuse to lift.
val relift_unmeasured_approx : unit -> unit
function __f32_rcp(a) = { relift_unmeasured_approx(); a }
function __f32_rsqrt(a) = { relift_unmeasured_approx(); a }

val relift_sse_guard : unit -> unit

val relift_cvtps2ph_lane : (dword, bits(2), bit) -> bits(22)
function relift_cvtps2ph_lane(input, rc, daz) = {
  let sign = input[31];
  let denormal = is_zero(input[30..23]) & is_nonzero(input[22..0]);
  let src : dword = blend(input, input[31..31] @ zeros(31), denormal & daz);
  let magnitude = src[30..0];
  let finite = ~(is_eq(src[30..23], 0xFF));
  let nan = ~(finite) & is_nonzero(src[22..0]);
  let invalid = nan & ~(src[22]);
  let half = fp32_to_fp16(src, rc) | (zeros(6) @ nan @ zeros(9));
  let inexact = finite & ~(is_eq(src, fp16_to_fp32(half)));
  let away = (is_eq(rc, 0b10) & ~(sign)) | (is_eq(rc, 0b01) & sign);
  let nearest = is_eq(rc, 0b00);
  let min_normal = 0x38800000[30..0];
  let below_tie = 0x387FF000[30..0];
  let below_ulp = 0x387FE000[30..0];
  let tiny = is_lt_u(magnitude, min_normal)
             & ~((nearest & ~(is_lt_u(magnitude, below_tie))) | (away & is_gt_u(magnitude, below_ulp)));
  let underflow = tiny & inexact;
  let overflow = finite & (is_gt_u(src[30..23], 0x8E) | is_eq(half[14..0], 0b111110000000000));
  inexact @ underflow @ overflow @ bitzero @ (denormal & ~(daz)) @ invalid @ half
}

val relift_cvtps2ph4 : (xmmword, bits(2), bit) -> bits(70)
function relift_cvtps2ph4(src, rc, daz) = {
  var out : qword = zeros();
  var flags : bits(6) = zeros();
  foreach (i from 0 to 3) {
    let lane = relift_cvtps2ph_lane(velem(32, src, i), rc, daz);
    let lo = 16 * i;
    out[(lo + 15)..lo] = lane[15..0];
    flags = flags | lane[21..16];
  };
  flags @ out
}

$relift patch dispatch_vex_0f3a let rc : bits(2) = if imm[2] == 0b0 then imm[1..0] else __stmxcsr()[14..13];\n    let vl = vex_vl(pfx);\n    let res = avx_vcvtps2ph(read_simd(vl, src), rc);\n    match dest {\n      XRM_reg(xi) => write_simd(128, xi, zero_extend(res)),\n      XRM_mem(m)  => write_mem(m, res),\n    } ==> relift_sse_guard();\n    let mxcsr = __stmxcsr();\n    let rc : bits(2) = if imm[2] == bitzero then imm[1..0] else mxcsr[14..13];\n    if pfx.vex_l then {\n      let data : ymmword = read_simd(256, src);\n      let low = relift_cvtps2ph4(data[127..0], rc, mxcsr[6]);\n      let high = relift_cvtps2ph4(data[255..128], rc, mxcsr[6]);\n      let res : xmmword = high[63..0] @ low[63..0];\n      match dest { XRM_reg(xi) => write_simd(128, xi, res), XRM_mem(m) => write_mem(128, m, res) };\n      __ldmxcsr(mxcsr | zero_extend(low[69..64] | high[69..64]))\n    } else {\n      let data : xmmword = read_simd(128, src);\n      let low = relift_cvtps2ph4(data, rc, mxcsr[6]);\n      let res : qword = low[63..0];\n      match dest { XRM_reg(xi) => write_simd(128, xi, 0x0000000000000000 @ res), XRM_mem(m) => write_mem(64, m, res) };\n      __ldmxcsr(mxcsr | zero_extend(low[69..64]))\n    }

// DPPS and DPPD multiply only the lanes imm8 bits 7:4 select (the others
// are +0.0, SDM Vol.2A DPPS Operation), so a lane left out raises no
// exception flag; the model multiplies every lane and masks after.
$relift patch dispatch_3byte_3a_sse_fp let temp0 : dword = fp_mul(a[31..0], src_xmm[31..0]) & sign_extend(imm[4]); ==> let temp0 : dword = if imm[4] == bitone then fp_mul(a[31..0], src_xmm[31..0]) else zeros();
$relift patch dispatch_3byte_3a_sse_fp let temp1 : dword = fp_mul(a[63..32], src_xmm[63..32]) & sign_extend(imm[5]); ==> let temp1 : dword = if imm[5] == bitone then fp_mul(a[63..32], src_xmm[63..32]) else zeros();
$relift patch dispatch_3byte_3a_sse_fp let temp2 : dword = fp_mul(a[95..64], src_xmm[95..64]) & sign_extend(imm[6]); ==> let temp2 : dword = if imm[6] == bitone then fp_mul(a[95..64], src_xmm[95..64]) else zeros();
$relift patch dispatch_3byte_3a_sse_fp let temp3 : dword = fp_mul(a[127..96], src_xmm[127..96]) & sign_extend(imm[7]); ==> let temp3 : dword = if imm[7] == bitone then fp_mul(a[127..96], src_xmm[127..96]) else zeros();
$relift patch dispatch_3byte_3a_sse_fp let temp0 : qword = fp_mul(a[63..0], src_xmm[63..0]) & sign_extend(imm[4]); ==> let temp0 : qword = if imm[4] == bitone then fp_mul(a[63..0], src_xmm[63..0]) else zeros();
$relift patch dispatch_3byte_3a_sse_fp let temp1 : qword = fp_mul(a[127..64], src_xmm[127..64]) & sign_extend(imm[5]); ==> let temp1 : qword = if imm[5] == bitone then fp_mul(a[127..64], src_xmm[127..64]) else zeros();

// x87, as the profile's CPU (Zen 4) runs it, measured with FNSTENV after
// each kind of instruction from a state of all ones in the condition codes
// and known pointers: the condition codes the manuals leave undefined keep
// their value; FOP, FIP and FCS are written by every non-control
// instruction, FNOP, FINCSTP, FDECSTP and FFREE as well; a register
// operand leaves FDP and FDS alone; FFREE clears C1.
function x87_undefine_cc(mask) = ()

function x87_record_last(opcode, modrm, operand, unmasked) = {
  x87_fip = insn_start;
  x87_fcs = SegReg[CS];
  x87_fop = opcode[2..0] @ modrm;
  match operand {
    RM_mem(m) => {
      x87_fdp = fixup_addr(m.addr);
      x87_fds = SegReg[m.seg]
    },
    RM_reg(_) => (),
  }
}

$relift patch dispatch_x87 if x87_stack_control(encoded_opcode, encoded_modrm) then x87_forget_last()\n  else if ~(x87_control ==> if ~(x87_control
$relift patch x87_finish_cc 221 => if mem then reg >= 4 else reg == 0, ==> 221 => if mem then reg >= 4 else false,

// A block with x87 operations starts with the guard that every exception
// is masked (TRAP_FP_UNMASKED), so a stack fault takes the masked
// response; relift_x87_masked marks the template as one that needs it.
// C1 after an operation is whether its result was rounded up
// (relift_x87_c1, from the operation's intrinsic), not 0.
val relift_x87_masked : unit -> unit
val relift_x87_c1 : unit -> bit

// A second stack fault in one instruction (FLD of an empty ST(i) into a
// full stack) keeps the first one's C1 on the Zen 4: underflow.
function x87_stack_fault(c1) = {
  x87_sw[0] = 0b1;
  x87_sw[6] = 0b1;
  if ~(x87_stack_faulted) then x87_sw[9] = c1;
  x87_stack_faulted = true;
  relift_x87_masked()
}

$relift patch x87_finish_cc if ~(x87_stack_faulted | keeps_c1) then x87_sw[9] = 0b0; ==> if ~(x87_stack_faulted | keeps_c1) then x87_sw[9] = relift_x87_c1();

// FCMOVcc checks both ST(0) and ST(i) for a stack underflow whether the
// condition holds or not: the Zen 4's choices of what the manuals leave
// open (kat-fp x87).
// The condition reaches x87_fcmov as a bit or a boolean, whichever the
// evaluator holds a flag expression as; relift_bit gives it as a bit.
val relift_bit : bit -> bit
$relift patch dispatch_x87_da x87_fcmov(sti, CF), ==> x87_fcmov(sti, relift_bit(CF)),
$relift patch dispatch_x87_da x87_fcmov(sti, ZF), ==> x87_fcmov(sti, relift_bit(ZF)),
$relift patch dispatch_x87_da x87_fcmov(sti, CF | ZF), ==> x87_fcmov(sti, relift_bit(CF | ZF)),
$relift patch dispatch_x87_da x87_fcmov(sti, PF), ==> x87_fcmov(sti, relift_bit(PF)),
$relift patch dispatch_x87_db x87_fcmov(sti, ~(CF)), ==> x87_fcmov(sti, relift_bit(~(CF))),
$relift patch dispatch_x87_db x87_fcmov(sti, ~(ZF)), ==> x87_fcmov(sti, relift_bit(~(ZF))),
$relift patch dispatch_x87_db x87_fcmov(sti, ~(CF) & ~(ZF)), ==> x87_fcmov(sti, relift_bit(~(CF) & ~(ZF))),
$relift patch dispatch_x87_db x87_fcmov(sti, ~(PF)), ==> x87_fcmov(sti, relift_bit(~(PF))),
val x87_fcmov : (int, bit) -> unit
function x87_fcmov(sti, cond) = {
  let c : bit = cond;
  if x87_is_empty(0) then x87_stack_fault(0b0);
  let v : fp80 = x87_operand(sti);
  if c == bitone | x87_stack_faulted then x87_write_result(0, v)
}

// FUCOM, FUCOMP, FUCOMPP, FUCOMI and FUCOMIP signal an invalid operation
// only for a signaling NaN; FCOM and the others (the model's one compare,
// here the signaling one) for any NaN.
val __f80_ucompare : (fp80, fp80) -> FPCompareResult

val x87_ucompare_eflags : int -> unit
function x87_ucompare_eflags(sti) = {
  OF = 0b0; SF = 0b0; AF = 0b0;
  match __f80_ucompare(x87_operand(0), x87_operand(sti)) {
    FP_UNORDERED => { ZF = 0b1; PF = 0b1; CF = 0b1 },
    FP_GT        => { ZF = 0b0; PF = 0b0; CF = 0b0 },
    FP_LT        => { ZF = 0b0; PF = 0b0; CF = 0b1 },
    FP_EQ        => { ZF = 0b1; PF = 0b0; CF = 0b0 },
  }
}

$relift patch dispatch_x87_dd x87_set_sw_cc(fp_compare(x87_operand(0), x87_operand(sti))) ==> x87_set_sw_cc(__f80_ucompare(x87_operand(0), x87_operand(sti)))
$relift patch dispatch_x87_da x87_set_sw_cc(fp_compare(x87_operand(0), x87_operand(1))) ==> x87_set_sw_cc(__f80_ucompare(x87_operand(0), x87_operand(1)))
$relift patch dispatch_x87_db 5 => x87_compare_eflags(sti), ==> 5 => x87_ucompare_eflags(sti),
$relift patch dispatch_x87_df 5 => {\n          x87_compare_eflags(sti); ==> 5 => {\n          x87_ucompare_eflags(sti);

// The bit-level externs: no rounding, no exception.
function __f80_abs(x) = 0b0 @ x[78..0]
function __f80_chs(x) = ~(x[79..79]) @ x[78..0]
function __f80_zero() = 0x00000000000000000000
function __f80_one() = 0x3FFF8000000000000000

function __f80_classify(v) = {
  let exp : bits(15) = v[78..64];
  if exp == zeros() then (if v[63..0] == zeros() then FP_Zero else FP_Denormal)
  else if exp == ones() then {
    if v[63] == bitzero then FP_Unsupported
    else if v[62..0] == zeros() then FP_Infinity
    else FP_NaN
  } else if v[63] == bitzero then FP_Unsupported
  else FP_Normal
}

// FLDPI, FLDL2E, FLDL2T, FLDLG2 and FLDLN2 load the constant rounded by
// FCW.RC (to nearest, up for 10b, the truncation for down and toward
// zero, as all five are positive), without a precision exception; t is
// the truncated 64-bit significand, up whether to nearest rounds it up.
val x87_const : (fp80, bool) -> fp80
function x87_const(t, up) = {
  let rc : bits(2) = x87_cw[11..10];
  if rc == 0b10 | (rc == 0b00 & up) then t + 0x00000000000000000001 else t
}
function __f80_pi() = x87_const(0x4000C90FDAA22168C234, true)
function __f80_log2_e() = x87_const(0x3FFFB8AA3B295C17F0BB, true)
function __f80_log2_10() = x87_const(0x4000D49A784BCD1B8AFE, false)
function __f80_log10_2() = x87_const(0x3FFD9A209A84FBCFF798, true)
function __f80_ln_2() = x87_const(0x3FFEB17217F7D1CF79AB, true)

// The tag word as FSTENV and FSAVE store it, with the widths written out.
function x87_tag_word() = {
  var tw : word = x87_tw;
  foreach (i from 0 to 7) {
    let tag : bits(2) = (tw >> (2 * i))[1..0];
    if tag != 0b11 then {
      let cleared : word = tw & ~(0x0003 << (2 * i));
      let t16 : word = zero_extend(16, x87_class_tag(relift_st_get(i)));
      tw = cleared | (t16 << (2 * i))
    }
  };
  tw
}

// A floating-point memory operand is converted after ST(0) is read: the
// Zen 4 reports its denormal flag only when the other operand is no NaN
// (an empty register reads as the indefinite), as for two registers.
val __f80_from_f32_with : (dword, fp80) -> fp80
val __f80_from_f64_with : (qword, fp80) -> fp80
$relift patch dispatch_x87_d8 let src : fp80 = __f80_from_f32(v(m));\n      let st0 : fp80 = x87_operand(0); ==> let st0 : fp80 = x87_operand(0);\n      let src : fp80 = __f80_from_f32_with(v(m), st0);
$relift patch dispatch_x87_dc let src : fp80 = __f80_from_f64(v(m));\n      let st0 : fp80 = x87_operand(0); ==> let st0 : fp80 = x87_operand(0);\n      let src : fp80 = __f80_from_f64_with(v(m), st0);
$relift patch dispatch_x87_d9 0 => x87_load(__f80_from_f32(v(m))), ==> 0 => x87_load(__f80_from_f32_with(v(m), if x87_is_empty(7) then __f80_zero() else x87_indefinite)),
$relift patch dispatch_x87_dd 0 => x87_load(__f80_from_f64(v(m))), ==> 0 => x87_load(__f80_from_f64_with(v(m), if x87_is_empty(7) then __f80_zero() else x87_indefinite)),

// FNINIT leaves the data registers as they are on the Zen 4 (kat-fp x87),
// where the model zeroes them.
function x87_init() = {
  x87_cw = 0x037F;
  x87_sw = 0x0000;
  x87_tw = 0xFFFF;
  x87_fip = zeros(64);
  x87_fcs = zeros(16);
  x87_fop = zeros(11);
  x87_fdp = zeros(64);
  x87_fds = zeros(16);
  ()
}

// FUCOMI, FCOMI, FUCOMIP and FCOMIP leave C1 alone on the Zen 4; FFREEP,
// like FFREE, clears it.
$relift patch x87_finish_cc 219 => ~(mem) & reg <= 4, ==> 219 => ~(mem) & reg <= 6,
$relift patch x87_finish_cc 223 => ~(mem) & reg <= 4, ==> 223 => ~(mem) & reg >= 1 & reg <= 6,

// FPREM and FPREM1: after a partial remainder (C2 set) the Zen 4 clears
// C0, C1 and C3, where the model leaves them undefined (3,000 native
// cases).
function x87_partial_remainder(nearest) = {
  x87_sw[10] = 0b0;
  let st0 = x87_operand(0);
  let st1 = x87_operand(1);
  let r : bits(84) = if nearest then __f80_prem1(st0, st1) else __f80_prem(st0, st1);
  x87_write_result(0, r[79..0]);
  x87_sw[10] = r[83];
  x87_sw[9] = r[80];
  if ~(r[78..64] == ones() & r[62..0] != zeros()) then {
    x87_sw[8] = r[82];
    x87_sw[14] = r[81]
  }
}

// The dispatch goes by the encoded opcode, which the template fixes, with
// each alias (FCOM and FCOMP in DC and DE, FXCH in DD and DF, FSTP in DF)
// sent to its operation within its own opcode's arm: dispatching on the
// normalized opcode, a lift-time value, put all eight dispatchers into
// every x87 template (some 48,000 lines, past what rustc's debug
// information takes in one function).
$relift patch dispatch_x87 match op {\n      216 => ==> match unsigned(encoded_opcode) {\n      216 =>
$relift patch dispatch_x87 220 => dispatch_x87_dc(modrm, operand, pfx), ==> 220 => if encoded_modrm[7..4] == 0b1101 then dispatch_x87_d8(modrm, operand, pfx) else dispatch_x87_dc(modrm, operand, pfx),
$relift patch dispatch_x87 221 => dispatch_x87_dd(modrm, operand, pfx), ==> 221 => if encoded_modrm[7..3] == 0b11001 then x87_fxch_alias(modrm) else dispatch_x87_dd(modrm, operand, pfx),
$relift patch dispatch_x87 222 => dispatch_x87_de(modrm, operand, pfx), ==> 222 => if encoded_modrm[7..3] == 0b11010 then dispatch_x87_d8(modrm, operand, pfx) else dispatch_x87_de(modrm, operand, pfx),
$relift patch dispatch_x87 223 => dispatch_x87_df(modrm, operand, pfx), ==> 223 => if encoded_modrm[7..3] == 0b11001 then x87_fxch_alias(modrm) else if encoded_modrm[7..4] == 0b1101 then x87_fstp_alias(modrm) else dispatch_x87_df(modrm, operand, pfx),

val x87_fxch_alias : byte -> unit
function x87_fxch_alias(modrm) = {
  let sti : int = unsigned(modrm[2..0]);
  let v0 : fp80 = x87_operand(0);
  let vi : fp80 = x87_operand(sti);
  x87_write_st(0, vi);
  x87_write_st(sti, v0)
}

val x87_fstp_alias : byte -> unit
function x87_fstp_alias(modrm) = {
  let sti : int = unsigned(modrm[2..0]);
  x87_write_st(sti, x87_operand(0));
  let _ = x87_pop()
}

// FADDP, FMULP, FSUBP, FSUBRP, FDIVP and FDIVRP write ST(i) and then pop,
// as the manuals' Operation has it: with ST(0) as the destination the
// popped register is left empty (Zen 4, kat-fp x87). The model pops first
// and writes ST(i - 1), the same register for i > 0 but valid for i = 0.
$relift patch dispatch_x87_de let _ = x87_pop();\n          x87_write_result(sti - 1, result) ==> x87_write_result(sti, result);\n          let _ = x87_pop()

// A waiting x87 instruction (every one but the control instructions)
// raises #MF first when an unmasked exception is pending (FSW.ES), with no
// other effect (SDM Vol.1 §8.6; the Zen 4 gives SIGFPE, kat-fp x87).
// relift_mf is that fault as a guard, so the rest of the template stays
// under its lift-time conditions.
val relift_mf : bool -> unit
$relift patch dispatch_x87 check_cr0_x87();\n  // A fault leaves ==> check_cr0_x87();\n  if ~(x87_control(opcode, modrm)) then relift_mf(x87_sw[7] == bitone);\n  // A fault leaves

// FXTRACT with a stack overflow writes the indefinites without looking at
// ST(0): no denormal flag from it (Zen 4, kat-fp x87-trans).
$relift patch dispatch_x87_d9 x87_write_result(0, __f80_extract_exponent(val80)); ==> x87_write_result(0, if x87_stack_faulted then x87_indefinite else __f80_extract_exponent(val80));

// FWAIT raises #MF when an unmasked exception is pending (FSW.ES), as the
// next waiting x87 instruction would, and otherwise does nothing; the
// model's __wait is that check.
$relift patch decode_execute __wait(); ==> relift_mf(x87_sw[7] == bitone);

// FSIN, FCOS, FSINCOS and FPTAN: an operand of 2^63 or more sets C2 and
// leaves the stack alone. The check is a condition on the value, not an
// option the template would have to split on. FSINCOS and FPTAN check for
// a stack overflow first and then compute nothing (no precision flag): the
// Zen 4 writes the indefinite to ST(0) and pushes it, whatever the operand.
// FPTAN pushes its NaN result instead of 1.0 (an infinite operand pushes
// the indefinite twice). FSINCOS's C1 and flags are the host instruction's.
// FSINCOS is one host instruction: its sine (ST(1) after it) and cosine
// (ST(0)) and its status word come from the same run, so the two hooks run
// it once each and agree on the flags and on C1.
val __f80_sincos_sin : fp80 -> fp80
val __f80_sincos_cos : fp80 -> fp80
val x87_nan80 : fp80 -> bool
function x87_nan80(v) = unsigned(v[78..64]) == 32767 & v[62..0] != zeros(63)
val x87_trig_ok : (fp80, bool) -> bool
function x87_trig_ok(x, pushes) = {
  x87_sw[10] = 0b0;
  if pushes then x87_check_second_result();
  let exp = unsigned(x[78..64]);
  let out : bool = ~(x87_stack_faulted) & exp >= 16446 & exp < 32767 & x[63] == bitone;
  if out then x87_sw[10] = 0b1;
  ~(out)
}
$relift patch dispatch_x87_d9 242 => match x87_trig_source(true) {\n              Some(x) => {\n                x87_write_result(0, __f80_tan(x));\n                x87_push(if x87_stack_faulted then x87_indefinite else __f80_one())\n              },\n              None() => (),\n            } ==> 242 => {\n              let x = x87_operand(0);\n              if x87_trig_ok(x, true) then {\n                if x87_stack_faulted then {\n                  x87_write_result(0, x87_indefinite);\n                  x87_push(x87_indefinite)\n                } else {\n                  let t = __f80_tan(x);\n                  x87_write_result(0, t);\n                  x87_push(if x87_nan80(t) then t else __f80_one())\n                }\n              }\n            }
$relift patch dispatch_x87_d9 251 => match x87_trig_source(true) {\n              Some(src) => {\n                x87_write_result(0, __f80_sin(src));\n                x87_push(if x87_stack_faulted then x87_indefinite else __f80_cos(src))\n              },\n              None() => (),\n            } ==> 251 => {\n              let src = x87_operand(0);\n              if x87_trig_ok(src, true) then {\n                if x87_stack_faulted then {\n                  x87_write_result(0, x87_indefinite);\n                  x87_push(x87_indefinite)\n                } else {\n                  let c = __f80_sincos_cos(src);\n                  let s = __f80_sincos_sin(src);\n                  x87_write_result(0, s);\n                  x87_push(c)\n                }\n              }\n            }
$relift patch dispatch_x87_d9 254 => match x87_trig_source(false) {\n              Some(x) => x87_write_result(0, __f80_sin(x)),\n              None() => (),\n            } ==> 254 => {\n              let x = x87_operand(0);\n              if x87_trig_ok(x, false) then x87_write_result(0, __f80_sin(x))\n            }
$relift patch dispatch_x87_d9 255 => match x87_trig_source(false) {\n              Some(x) => x87_write_result(0, __f80_cos(x)),\n              None() => (),\n            } ==> 255 => {\n              let x = x87_operand(0);\n              if x87_trig_ok(x, false) then x87_write_result(0, __f80_cos(x))\n            }

$relift patch decode_execute let al : qword = zero_extend(v(8, RAX)); ==> let al : qword = zero_extend(64, v(8, RAX));
$relift patch decode_execute let sum : qword = zero_extend(v(asz, RBX)) + al; ==> let sum : qword = zero_extend(64, v(asz, RBX)) + al;
$relift patch decode_execute addr = zero_extend(sum[asz - 1 .. 0]) ==> addr = zero_extend(64, sum[asz - 1 .. 0])

val relift_system : unit -> bool
val relift_sys : (int, qword, qword) -> qword
val relift_enter_nesting : range(0, 31) -> range(0, 31)
function relift_enter_nesting(n) = n
val relift_read_cr : range(0, 15) -> qword
function relift_read_cr(i) = {
  if i == 1 | i > 4 then raise_UD();
  relift_sys(1, to_bits(64, i), zeros(64))
}
val relift_cr0 : unit -> qword
function relift_cr0() = if relift_system() then relift_read_cr(0) else CR0
val relift_write_cr : (range(0, 15), qword) -> unit
function relift_write_cr(i, v) = {
  if i == 1 | i > 4 then raise_UD();
  if v[63..32] != zeros() then raise_GP0();
  let _ : qword = relift_sys(2, to_bits(64, i), v);
  ()
}
val relift_far : (word, qword) -> unit
function relift_far(sel, ip) = {
  let _ : qword = relift_sys(10, zero_extend(64, sel), ip);
  SegReg[CS] = sel;
  next_rip = Some(ip)
}
val relift_far_call : (word, qword, {16, 32, 64}) -> unit
function relift_far_call(sel, ip, os) = {
  if os != 32 then relift_unsupported();
  push(32, 0x0000 @ SegReg[CS]);
  push(32, decode_pos[31..0]);
  relift_far(sel, ip)
}
val relift_retf : ({16, 32, 64}, option(word)) -> unit
function relift_retf(os, imm) = {
  if os != 32 then relift_unsupported();
  let ip : dword = pop(32);
  let cs : dword = pop(32);
  match imm {
    Some(n) => v(RSP) = v(32, RSP) + zero_extend(32, n),
    None() => (),
  };
  relift_far(cs[15..0], zero_extend(64, ip))
}
val relift_iret : (qword, word, qword) -> unit
function relift_iret(ip, cs, fl) = {
  relift_far(cs, ip);
  write_rflags(fl)
}
$relift patch decode_execute let nesting : range(0, 31) = unsigned(level) % 32; ==> let nesting : range(0, 31) = relift_enter_nesting(unsigned(level) % 32);
$relift patch decode_execute if os == 32 & cur_cpl == 0 & cur_mode != RealMode & zero_extend(64, new_flags)[17] == bitone then { ==> if relift_system() then {\n            if os != 32 then relift_unsupported();\n            relift_iret(zero_extend(64, new_ip), new_cs[15..0], zero_extend(64, new_flags));\n            return ()\n          };\n          if os == 32 & cur_cpl == 0 & cur_mode != RealMode & zero_extend(64, new_flags)[17] == bitone then {
$relift patch exec_far_jmp = match cur_mode { ==> = if relift_system() then relift_far(selector, offset) else match cur_mode {
$relift patch exec_far_call = match cur_mode { ==> = if relift_system() then relift_far_call(selector, offset, os) else match cur_mode {
$relift patch exec_retf if cur_mode == ProtectedMode & EFER[10] == 0b0 then { ==> if relift_system() then {\n    relift_retf(opsize(pfx), maybe_imm);\n    return ()\n  };\n  if cur_mode == ProtectedMode & EFER[10] == 0b0 then {
$relift patch decode_execute if pfx.has_rep | pfx.has_repne then exec_rep(REP_rep, STR_ins, ==> if pfx.has_rep | pfx.has_repne then if relift_system() then relift_unsupported() else exec_rep(REP_rep, STR_ins,
$relift patch decode_execute if pfx.has_rep | pfx.has_repne then exec_rep(REP_rep, STR_outs, ==> if pfx.has_rep | pfx.has_repne then if relift_system() then relift_unsupported() else exec_rep(REP_rep, STR_outs,
$relift patch decode_execute let final_sp : bits('sas) = v(sas, RSP) - zero_extend(size); ==> let final_sp : bits('sas) = v(sas, RSP) - zero_extend(sas, size);
$relift patch decode_execute let m : MemRef = struct { seg = SS, addr = zero_extend(final_sp) }; ==> let m : MemRef = struct { seg = SS, addr = zero_extend(64, final_sp) };
$relift patch dispatch_2byte_gpr let cr_val : qword = match vmx_cr_read_shadow(cr_idx) { ==> let cr_val : qword = if relift_system() then relift_read_cr(cr_idx) else match vmx_cr_read_shadow(cr_idx) {
$relift patch dispatch_2byte_gpr vmx_exit_if_cr_write(cr_idx, cr_val); ==> vmx_exit_if_cr_write(cr_idx, cr_val);\n      if relift_system() then relift_write_cr(cr_idx, cr_val) else
$relift patch dispatch_2byte_gpr let msr : qword = match ecx { ==> let msr : qword = if relift_system() then __rdmsr(ecx) else match ecx {
$relift patch dispatch_2byte_gpr if ecx == 0xC0000080 then { ==> if relift_system() then __wrmsr(ecx, msr_val) else if ecx == 0xC0000080 then {
$relift patch dispatch_2byte_gpr if sel[15..2] == zeros() then { ==> if relift_system() then {\n            let _ : qword = relift_sys(7, zeros(64), zero_extend(64, sel));\n            ()\n          } else if sel[15..2] == zeros() then {
$relift patch dispatch_2byte_gpr if (sel & 0xFFFC) == zeros() then raise_GP0(); ==> if relift_system() then {\n            let _ : qword = relift_sys(7, 0x0000000000000001, zero_extend(64, sel));\n            return ()\n          };\n          if (sel & 0xFFFC) == zeros() then raise_GP0();
$relift patch dispatch_2byte_gpr vmx_exit_if_invlpg(seg_linear(m, 1)); ==> vmx_exit_if_invlpg(seg_linear(m, 1));\n                  if relift_system() then {\n                    let _ : qword = relift_sys(4, seg_linear(m, 1), zeros(64));\n                    return ()\n                  };
$relift patch dispatch_2byte_gpr v(r) = (undefined : word) @ CR0[15..0] ==> if relift_system() then relift_unsupported() else v(r) = (undefined : word) @ CR0[15..0]
$relift patch dispatch_2byte_gpr match modrm_val { ==> match (if relift_system() then 0 else modrm_val) {
$relift patch dispatch_2byte_gpr v(r) = CR0[(os - 1) .. 0] ==> {\n                  let cr0 : qword = relift_cr0();\n                  v(r) = cr0[(os - 1) .. 0]\n                }
$relift patch dispatch_2byte_gpr RM_mem(m) => v(m) = CR0[15..0], ==> RM_mem(m) => {\n                let cr0 : qword = relift_cr0();\n                v(m) = cr0[15..0]\n              },
$relift patch dispatch_2byte_gpr var new_cr0 = CR0; ==> let old_cr0 : qword = relift_cr0();\n              var new_cr0 = old_cr0;
$relift patch dispatch_2byte_gpr new_cr0[0] = msw[0] | CR0[0]; ==> new_cr0[0] = msw[0] | old_cr0[0];
$relift patch dispatch_2byte_gpr CR0 = new_cr0; ==> if relift_system() then {\n                let _ : qword = relift_sys(2, zeros(64), new_cr0);\n                ()\n              } else CR0 = new_cr0;

val relift_pcmp_core : (xmmword, range(0, 16), xmmword, range(0, 16), byte, range(0, 15)) -> (bits(16), bit, bit, bit, bit)
function relift_pcmp_core(a, la, b, lb, imm8, ub) = {
  var bool_res : bits(256) = zeros();
  foreach (j from 0 to 15) {
    foreach (i from 0 to 15) {
      if i <= ub & j <= ub then {
        let elem_bits = if ub == 7 then 16 else 8;
        let a_lo = i * elem_bits;
        let b_lo = j * elem_bits;
        let eq : bit = if ub == 7
          then is_eq(a[(a_lo + 15) .. a_lo], b[(b_lo + 15) .. b_lo])
          else is_eq(a[(a_lo + 7) .. a_lo], b[(b_lo + 7) .. b_lo]);
        bool_res[j * 16 + i] = eq
      }
    }
  };

  var int_res1 : bits(16) = zeros();
  match imm8[3..2] {
    0b00 => {
      let va : bits(16) = ~(0xFFFF << la);
      let vb : bits(16) = ~(0xFFFF << lb);
      foreach (j from 0 to 15) {
        if j <= ub then {
          var any_match : bit = bitzero;
          foreach (i from 0 to 15) {
            if i <= ub then {
              let valid : bit = va[i] & vb[j];
              any_match = any_match | (bool_res[j * 16 + i] & valid)
            }
          };
          int_res1[j] = any_match
        }
      }
    },
    0b01 => {
      let va : bits(16) = ~(0xFFFF << la);
      let vb : bits(16) = ~(0xFFFF << lb);
      foreach (j from 0 to 15) {
        if j <= ub then {
          var in_range : bit = bitzero;
          foreach (i_half from 0 to 7) {
            let i = i_half * 2;
            if i + 1 <= ub then {
              let elem_bits = if ub == 7 then 16 else 8;
              let a_lo_lo = i * elem_bits;
              let a_hi_lo = (i + 1) * elem_bits;
              let b_lo = j * elem_bits;
              let ge_lo : bit = if ub == 7 then {
                let bw : word = b[(b_lo + 15) .. b_lo];
                let aw : word = a[(a_lo_lo + 15) .. a_lo_lo];
                blend(~(is_gt_u(aw, bw)), ~(is_gt(aw, bw)), imm8[1])
              } else {
                let bb : byte = b[(b_lo + 7) .. b_lo];
                let ab : byte = a[(a_lo_lo + 7) .. a_lo_lo];
                blend(~(is_gt_u(ab, bb)), ~(is_gt(ab, bb)), imm8[1])
              };
              let le_hi : bit = if ub == 7 then {
                let bw : word = b[(b_lo + 15) .. b_lo];
                let aw : word = a[(a_hi_lo + 15) .. a_hi_lo];
                blend(~(is_gt_u(bw, aw)), ~(is_gt(bw, aw)), imm8[1])
              } else {
                let bb : byte = b[(b_lo + 7) .. b_lo];
                let ab : byte = a[(a_hi_lo + 7) .. a_hi_lo];
                blend(~(is_gt_u(bb, ab)), ~(is_gt(bb, ab)), imm8[1])
              };
              let valid : bit = va[i] & va[i + 1] & vb[j];
              in_range = in_range | (ge_lo & le_hi & valid)
            }
          };
          int_res1[j] = in_range
        }
      }
    },
    0b10 => {
      let va : bits(16) = ~(0xFFFF << la);
      let vb : bits(16) = ~(0xFFFF << lb);
      foreach (i from 0 to 15) {
        if i <= ub then
          int_res1[i] = (bool_res[i * 16 + i] & va[i] & vb[i]) | (~(va[i]) & ~(vb[i]))
      }
    },
    0b11 => {
      let va : bits(16) = ~(0xFFFF << la);
      let vb : bits(16) = ~(0xFFFF << lb);
      foreach (j from 0 to 15) {
        if j <= ub then {
          var all_match : bit = bitone;
          foreach (k_off from 0 to 15) {
            let k = j + k_off;
            if k_off <= ub & k <= ub then
              all_match = all_match & (~(va[k_off]) | (bool_res[k * 16 + k_off] & vb[k]))
          };
          int_res1[j] = all_match
        }
      }
    },
  };

  if ub == 7 then int_res1 = int_res1 & 0x00FF;

  let ub_mask : bits(16) = if ub == 7 then 0x00FF else 0xFFFF;
  let int_res2 : bits(16) = match imm8[5..4] {
    0b00 => int_res1,
    0b01 => int_res1 ^ ub_mask,
    0b10 => int_res1,
    0b11 => {
      let vb : bits(16) = ~(0xFFFF << lb);
      int_res1 ^ (vb & ub_mask)
    },
  };

  let cf : bit = is_nonzero(int_res2);
  let ub1 : bits(5) = to_bits(5, ub + 1);
  let zf : bit = is_gt_u(ub1, to_bits(5, lb));
  let sf : bit = is_gt_u(ub1, to_bits(5, la));
  let of : bit = int_res2[0];

  (int_res2, cf, zf, sf, of)
}

val relift_pcmp_mask : (bits(16), range(0, 15), bit) -> xmmword
function relift_pcmp_mask(r, ub, expand) = {
  if expand == bitone then {
    var m : xmmword = zeros();
    foreach (i from 0 to 15) {
      if i <= ub then {
        if ub == 7 then
          m[(i * 16 + 15) .. (i * 16)] = if r[i] == bitone then 0xFFFF else 0x0000
        else
          m[(i * 8 + 7) .. (i * 8)] = if r[i] == bitone then 0xFF else 0x00
      }
    };
    m
  } else {
    zero_extend(r)
  }
}

val relift_pcmp : (bool, xmmword, dword, xmmword, dword, byte) -> (xmmword, dword, bit, bit, bit, bit)
function relift_pcmp(implicit, a, raw_la, b, raw_lb, imm8) = {
  if imm8[0] == bitone then {
    let la = if implicit then pcmp_implicit_len(a, 7) else pcmp_clamp_len(raw_la, 8);
    let lb = if implicit then pcmp_implicit_len(b, 7) else pcmp_clamp_len(raw_lb, 8);
    let (r, cf, zf, sf, of) = relift_pcmp_core(a, la, b, lb, imm8, 7);
    (relift_pcmp_mask(r, 7, imm8[6]), to_bits(32, pcmp_bit_index(r, 7, imm8[6])), cf, zf, sf, of)
  } else {
    let la = if implicit then pcmp_implicit_len(a, 15) else pcmp_clamp_len(raw_la, 16);
    let lb = if implicit then pcmp_implicit_len(b, 15) else pcmp_clamp_len(raw_lb, 16);
    let (r, cf, zf, sf, of) = relift_pcmp_core(a, la, b, lb, imm8, 15);
    (relift_pcmp_mask(r, 15, imm8[6]), to_bits(32, pcmp_bit_index(r, 15, imm8[6])), cf, zf, sf, of)
  }
}

val relift_pcmpestrm : (xmmword, dword, xmmword, dword, byte) -> (xmmword, bit, bit, bit, bit)
function relift_pcmpestrm(a, la, b, lb, imm8) = {
  let (m, _, cf, zf, sf, of) = relift_pcmp(false, a, la, b, lb, imm8);
  (m, cf, zf, sf, of)
}

val relift_pcmpestri : (xmmword, dword, xmmword, dword, byte) -> (dword, bit, bit, bit, bit)
function relift_pcmpestri(a, la, b, lb, imm8) = {
  let (_, x, cf, zf, sf, of) = relift_pcmp(false, a, la, b, lb, imm8);
  (x, cf, zf, sf, of)
}

val relift_pcmpistrm : (xmmword, xmmword, byte) -> (xmmword, bit, bit, bit, bit)
function relift_pcmpistrm(a, b, imm8) = {
  let (m, _, cf, zf, sf, of) = relift_pcmp(true, a, zeros(), b, zeros(), imm8);
  (m, cf, zf, sf, of)
}

val relift_pcmpistri : (xmmword, xmmword, byte) -> (dword, bit, bit, bit, bit)
function relift_pcmpistri(a, b, imm8) = {
  let (_, x, cf, zf, sf, of) = relift_pcmp(true, a, zeros(), b, zeros(), imm8);
  (x, cf, zf, sf, of)
}
$relift patch dispatch_3byte_3a_sse_int = pcmpestrm(read_simd(xreg), ==> = relift_pcmpestrm(read_simd(xreg),
$relift patch dispatch_3byte_3a_sse_int = pcmpestri(read_simd(xreg), ==> = relift_pcmpestri(read_simd(xreg),
$relift patch dispatch_3byte_3a_sse_int = pcmpistrm(read_simd(xreg), ==> = relift_pcmpistrm(read_simd(xreg),
$relift patch dispatch_3byte_3a_sse_int = pcmpistri(read_simd(xreg), ==> = relift_pcmpistri(read_simd(xreg),
$relift patch dispatch_vex_0f3a let la = if op >= 98 then pcmp_implicit_len(a, ub) else pcmp_clamp_len(v(RAX), ub + 1); ==> let raw_la : dword = if op >= 98 then zeros() else v(RAX);
$relift patch dispatch_vex_0f3a let lb = if op >= 98 then pcmp_implicit_len(b, ub) else pcmp_clamp_len(v(RDX), ub + 1); ==> let raw_lb : dword = if op >= 98 then zeros() else v(RDX);
$relift patch dispatch_vex_0f3a let (int_res2, cf, zf, sf, of) = pcmpxstrx_core(a, la, b, lb, imm); ==> let (mask, idx, cf, zf, sf, of) = relift_pcmp(op >= 98, a, raw_la, b, raw_lb, imm);
$relift patch dispatch_vex_0f3a then write_simd(128, 0, pcmp_expand_mask(int_res2, ub, imm[6])) ==> then write_simd(128, 0, mask)
$relift patch dispatch_vex_0f3a else v(RCX) = to_bits(32, pcmp_bit_index(int_res2, ub, imm[6])); ==> else v(RCX) = idx;
