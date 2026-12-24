/*! relift 68000 overlay over m68k-sail 0b5a0b240f60f6a91e4dcceaeb9bd6a71ac51ae6
   (MIT), loaded by relift-cpu-m68k-gen after the model files.
   Copyright (c) relift contributors, MIT.

   What this file does, in order:
   1. names the cut functions the generator replaces with relift St calls
      (guest registers, the bus, the instruction stream, the block end);
   2. routes the model's register, memory and instruction-stream functions
      through them, keeping every model rule above the cut (alignment and
      address errors, function codes, 24-bit bus, stack selection);
   3. adds the decode group the generator splits into forms, and the step
      body (the model's step() without interrupts, trace and STOP, which
      are runtime work);
   4. carries the 68000 timing and prefetch rules the model does not have
      (section "timing" below), each with its source. */

/** ---- 1. cut functions (relift St) */
val __m68k_D : bits(3) -> bits(32)
val __m68k_Dset : (bits(3), bits(32)) -> unit
val __m68k_A : bits(3) -> bits(32)
val __m68k_Aset : (bits(3), bits(32)) -> unit
val __m68k_read : forall 'n, 'n in {1, 2, 4}. (bits(32), int('n), bits(3)) -> bits(8 * 'n)
val __m68k_write : forall 'n, 'n in {1, 2, 4}. (bits(32), int('n), bits(3), bits(8 * 'n)) -> unit
val __m68k_iword : bits(32) -> bits(16)
val __m68k_end : bits(32) -> unit
val __m68k_ast : ast -> unit
val __m68k_cycles : int -> unit
val __m68k_cycles_dyn : bits(32) -> unit

/** ---- 2. model functions routed through the cut */
function dreg_read(n, sz) = zext_sz(sz, __m68k_D(n))

function dreg_write(n, sz, v) = __m68k_Dset(n, merge_sz(sz, __m68k_D(n), v))

function areg_read(n) = if n == 0b111 then sp_read() else __m68k_A(n)

function areg_write(n, v) = if n == 0b111 then sp_write(v) else __m68k_Aset(n, v)

$relift patch idx_value Dreg[unsigned(ix.idx_reg)] ==> __m68k_D(ix.idx_reg)

/** timing (section 6): a bus cycle is 4 clocks with an immediate DTACK,
   a long operand is two of them [UM000 8.1]; an extension word costs the
   prefetch cycle that refills IRC behind it */
/** an operand access that faults: the extension words the 68000 had not
   fetched yet (DEC_END - FAULT_POS, section 4a) cost nothing; a negative
   count is MOVE's early prefetch (section 4e) */
val fault_unfetched : forall 'n, 'n in {1, 2, 4}. (bits(32), int('n)) -> unit
function fault_unfetched(addr, size) =
  if size > 1 & addr[0] == bitone then
    { let k = DEC_END - FAULT_POS; __m68k_cycles_dyn(sail_zeros(32) - (k + k)) }

function mem_read_acc(addr, size, acc) = {
  fault_unfetched(addr, size);
  check_data_align(addr, acc);
  __m68k_cycles(if size == 4 then 8 else 4);
  __m68k_read(bus_addr(addr), size, acc.fc)
}

function mem_write_acc(addr, size, acc) = {
  fault_unfetched(addr, size);
  check_data_align(addr, acc);
  __m68k_cycles(if size == 4 then 8 else 4);
  __m68k_write(bus_addr(addr), size, acc.fc, acc.data[8 * size - 1 .. 0])
}

function fetch_iword() = {
  let w = __m68k_iword(FETCH_PC);
  FETCH_PC = FETCH_PC + 0x00000002;
  EXT_N = EXT_N + 1;
  __m68k_cycles(4);
  w
}

/** extension words consumed by the instruction being lifted */
register EXT_N : int = 0

/** ---- 5. flags the PRM leaves undefined, as SingleStepTests records them.

   5a. CHK: V and C are always cleared, Z is Dn = 0, N is set for Dn < 0,
   cleared for Dn > bound, and left alone when there is no trap. */
function clause execute(CHK(sz, e, dn)) = {
  let bound = signed(sext_sz(sz, ea_read(e, sz)));
  let v = signed(sext_sz(sz, dreg_read(dn, sz)));
  CCR_Z = v == 0;
  CCR_V = false;
  CCR_C = false;
  /** section 6: the trap's own clocks before exception processing; the
     68000 tests the upper bound first (4), then the sign (6)
     (SingleStepTests 68000 CHK lengths) */
  __m68k_cycles_dyn(if v > bound then 0x00000004 else if v < 0 then 0x00000006 else sail_zeros(32));
  if v < 0 then {
    CCR_N = true;
    throw(E_exc(VEC_CHK, sail_zeros(32)))
  } else if v > bound then {
    CCR_N = false;
    throw(E_exc(VEC_CHK, sail_zeros(32)))
  }
}

/** TRAP #15: the model reads the word after it to recognize its test
   harness's exit call (harness.sail); a 68000 does not */
function clause execute(TRAP(n)) = throw(E_exc(32 + unsigned(n), sail_zeros(32)))

/** 5b. ABCD, SBCD, NBCD: N and V and the result for non-decimal digits,
   with the two-step decimal correction of ares' M68000
   (instructionABCD/SBCD/NBCD).  The correction steps below are ported
   from ares (ISC license):
     Copyright (c) 2004-2025 ares team, Near et al
     Permission to use, copy, modify, and/or distribute this software for
     any purpose with or without fee is hereby granted, provided that the
     above copyright notice and this permission notice appear in all
     copies.  THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS
     ALL WARRANTIES WITH REGARD TO THIS SOFTWARE. */
register BCD_V : bool = false

function bcd_add(d, s) = {
  let x : bits(32) = if CCR_X then 0x00000001 else sail_zeros(32);
  let t = d & 0x000000FF;
  let u = s & 0x000000FF;
  var r : bits(32) = u + t + x;
  var c : bool = false;
  var v : bool = false;
  if (xor_vec(xor_vec(t, u), r) & 0x00000010) != sail_zeros(32) | unsigned(r & 0x0000000F) >= 10 then {
    let p = r;
    r = r + 0x00000006;
    v = v | ((not_vec(p) & r & 0x00000080) != sail_zeros(32))
  };
  if unsigned(r) >= 160 then {
    let p = r;
    r = r + 0x00000060;
    c = true;
    v = v | ((not_vec(p) & r & 0x00000080) != sail_zeros(32))
  };
  BCD_V = v;
  struct { uncorrected = r, result = r, carry = c }
}

function bcd_sub(d, s) = {
  let x : bits(32) = if CCR_X then 0x00000001 else sail_zeros(32);
  let t = d & 0x000000FF;
  let u = s & 0x000000FF;
  var r : bits(32) = t - u - x;
  var c : bool = false;
  var v : bool = false;
  let lo = (xor_vec(xor_vec(t, u), r) & 0x00000010) != sail_zeros(32);
  let hi = (r & 0x00000100) != sail_zeros(32);
  if lo then {
    let p = r;
    r = r - 0x00000006;
    c = (not_vec(p) & r & 0x00000080) != sail_zeros(32);
    v = v | ((p & not_vec(r) & 0x00000080) != sail_zeros(32))
  };
  if hi then {
    let p = r;
    r = r - 0x00000060;
    c = true;
    v = v | ((p & not_vec(r) & 0x00000080) != sail_zeros(32))
  };
  BCD_V = v;
  struct { uncorrected = r, result = r, carry = c }
}

function bcd_flags(uncorrected, res, carry, adding) = {
  CCR_C = carry;
  CCR_X = carry;
  if (res & 0x000000FF) != sail_zeros(32) then CCR_Z = false;
  CCR_N = (res & 0x00000080) != sail_zeros(32);
  CCR_V = BCD_V
}

/** ---- 6. timing: internal (idle) clocks per instruction, on top of the
   bus cycles counted at each access [UM000 8, Tables 8-1..8-15]. */
val ea_idle : ea -> int
function ea_idle(e) = match e {
  EA_PreDec(_) => 2,
  EA_Idx(_, _, _) => 2,
  EA_PCIdx(_, _, _) => 2,
  _ => 0
}

/** is this EA a register or an immediate (no operand bus cycles) */
val ea_reg_imm : ea -> bool
function ea_reg_imm(e) = match e {
  EA_Dn(_) => true,
  EA_An(_) => true,
  EA_Imm(_) => true,
  _ => false
}

val ea_is_dn : ea -> bool
function ea_is_dn(e) = match e { EA_Dn(_) => true, _ => false }

val ea_is_an : ea -> bool
function ea_is_an(e) = match e { EA_An(_) => true, _ => false }

val ea_is_predec : ea -> bool
function ea_is_predec(e) = match e { EA_PreDec(_) => true, _ => false }

/** the 68000 ALU is 16 bits wide: a long register-destination operation
   spends 2 more clocks, 4 when the source needs no bus cycle */
/** BTST/BCHG/BCLR/BSET on Dn: BTST 2, BCHG/BSET 2 (+2 for bit >= 16),
   BCLR 4 (+2 for bit >= 16); the bit-number part is in m68k_pre */
val bitop_idle : bits(2) -> int
function bitop_idle(op) = match op { 0b00 => 2, 0b10 => 4, _ => 2 }

val long_to_reg : (opsize, ea) -> int
function long_to_reg(sz, src) =
  if size_bytes(sz) != 4 then 0 else if ea_reg_imm(src) then 4 else 2

/** the dynamic part of the timing, taken before execute (a shift count or
   multiplier register may be overwritten by the instruction) */
val m68k_pre : ast -> unit
function m68k_pre(i) = match i {
  BITOP_D(op, r, EA_Dn(_)) =>
    if op != 0b00 & __m68k_D(r)[4] == bitone then __m68k_cycles(2),
  BITOP_S(op, n, EA_Dn(_)) =>
    if op != 0b00 & n[4] == bitone then __m68k_cycles(2),
  SCC(c, EA_Dn(_)) => if cond_test(c) then __m68k_cycles(2),
  SHIFT_REG(_, _, sz, true, cnt, _) =>
    /** 2 clocks per bit shifted [UM000 Table 8-7] */
    { let k = __m68k_D(cnt) & 0x0000003F; __m68k_cycles_dyn(k + k) },
  _ => ()
}

/** 6b. MULU/MULS/DIVU/DIVS clocks depend on the operands.  MULU: 38 + 2n
   with n the one bits of the source; MULS: n the 01/10 pairs of the
   source with a 0 below it [UM000 Table 8-9 notes].  DIVU/DIVS: the
   published microcode-step analysis of the 68000 divide (J. Cwik, "68000
   division timing"), written as bit-vector operations so the count is a
   lifted IR value.  All totals here include the prefetch (4), which the
   step counts, hence the "- 4". */
val popcount16 : bits(16) -> bits(32)
function popcount16(x) = {
  var n : bits(32) = sail_zeros(32);
  foreach (i from 0 to 15) {
    n = n + sail_zero_extend(x[i .. i], 32)
  };
  n
}

val mul_clocks : (bool, bits(16)) -> unit
function mul_clocks(signed_mul, s) = {
  let pat = if signed_mul then xor_vec(s, s[14 .. 0] @ 0b0) else s;
  let n = popcount16(pat);
  __m68k_cycles(34);
  __m68k_cycles_dyn(n + n)
}

val divu_clocks : (bits(32), bits(16)) -> unit
function divu_clocks(dvd, dvs) = {
  let hd : bits(32) = dvs @ 0x0000;
  var d : bits(32) = dvd;
  var m : bits(32) = 0x00000026;
  foreach (i from 0 to 14) {
    let top = d[31 .. 31] == 0b1;
    let sh : bits(32) = d[30 .. 0] @ 0b0;
    let ge = unsigned(sh) >= unsigned(hd);
    d = if top | ge then sh - hd else sh;
    m = m + (if top then 0x00000000 else if ge then 0x00000001 else 0x00000002)
  };
  let ovf = unsigned(dvd[31 .. 16]) >= unsigned(dvs);
  let total : bits(32) = if ovf then 0x0000000A else m + m;
  __m68k_cycles(-4);
  __m68k_cycles_dyn(total)
}

val divs_clocks : (bits(32), bits(16)) -> unit
function divs_clocks(dvd, dvs) = {
  let nd = dvd[31 .. 31] == 0b1;
  let ns = dvs[15 .. 15] == 0b1;
  let ad : bits(32) = if nd then sail_zeros(32) - dvd else dvd;
  let as16 : bits(16) = if ns then sail_zeros(16) - dvs else dvs;
  let as32 : bits(32) = sail_zero_extend(as16, 32);
  let m0 : bits(32) = if nd then 0x00000007 else 0x00000006;
  let ovf = unsigned(ad[31 .. 16]) >= unsigned(as16);
  let q : bits(32) = to_bits32(fdiv_int(unsigned(ad), unsigned(as32) + (if ovf then 1 else 0)));
  let adj : bits(32) = if ns then 0x00000000 else if nd then 0x00000001 else 0xFFFFFFFF;
  let zeros : bits(32) = 0x0000000F - popcount16(q[15 .. 1] @ 0b0);
  let full : bits(32) = m0 + 0x00000037 + adj + zeros;
  /** a quotient that does not fit 16 signed bits ends as early as the
     absolute overflow (SingleStepTests 68000 DIVS lengths) */
  let negq = nd != ns;
  let qbig = unsigned(q) > 32767 & not_bool(negq & unsigned(q) == 32768);
  let total : bits(32) = if ovf | qbig then m0 + m0 + 0x00000004 else full + full;
  __m68k_cycles(-4);
  __m68k_cycles_dyn(total)
}

function clause execute(MULU_W(dn, e)) = {
  let s = ea_read(e, SizeW)[15 .. 0];
  let d = dreg_read(dn, SizeW)[15 .. 0];
  let r = to_bits32(unsigned(s) * unsigned(d));
  mul_clocks(false, s);
  cc_logic(SizeL, r);
  dreg_write(dn, SizeL, r)
}

function clause execute(MULS_W(dn, e)) = {
  let s = ea_read(e, SizeW)[15 .. 0];
  let d = dreg_read(dn, SizeW)[15 .. 0];
  let r = to_bits32(signed(s) * signed(d));
  mul_clocks(true, s);
  cc_logic(SizeL, r);
  dreg_write(dn, SizeL, r)
}

function clause execute(DIVU_W(dn, e)) = {
  let s = ea_read(e, SizeW)[15 .. 0];
  let divisor = unsigned(s);
  /** divide by zero: N, Z, V and C cleared, 4 clocks before the trap
     (the one SingleStepTests 68000 DIVU zero-divide case; the PRM
     leaves N, Z, V undefined, the model left the CCR alone) */
  if divisor == 0 then {
    CCR_N = false; CCR_Z = false; CCR_V = false; CCR_C = false;
    __m68k_cycles(4);
    throw(E_exc(VEC_ZERO_DIVIDE, sail_zeros(32)))
  };
  let dv = dreg_read(dn, SizeL);
  divu_clocks(dv, s);
  let dividend = unsigned(dv);
  let q = fdiv_int(dividend, divisor);
  div_result(dn, q, fmod_int(dividend, divisor), q > 65535)
}

function clause execute(DIVS_W(dn, e)) = {
  let s = ea_read(e, SizeW)[15 .. 0];
  let divisor = signed(s);
  if divisor == 0 then throw(E_exc(VEC_ZERO_DIVIDE, sail_zeros(32)));
  let dv = dreg_read(dn, SizeL);
  divs_clocks(dv, s);
  let dividend = signed(dv);
  let q = tdiv_int(dividend, divisor);
  div_result(dn, q, tmod_int(dividend, divisor), q > 32767 | q < -32768)
}

/** the remaining internal clocks, after execute: PC != FETCH_PC is a taken
   transfer.  Values from UM000 Tables 8-4..8-15, checked against the
   SingleStepTests 68000 totals. */
val m68k_idle : ast -> int
function m68k_idle(i) = {
  let taken = PC != FETCH_PC;
  match i {
    ADD(sz, false, _, src) => long_to_reg(sz, src),
    SUB(sz, false, _, src) => long_to_reg(sz, src),
    AND(sz, false, _, src) => long_to_reg(sz, src),
    OR(sz, false, _, src) => long_to_reg(sz, src),
    CMP(sz, _, src) => if size_bytes(sz) == 4 then 2 else 0,
    ADDA(sz, _, src) => if size_bytes(sz) == 2 then 4 else long_to_reg(sz, src),
    SUBA(sz, _, src) => if size_bytes(sz) == 2 then 4 else long_to_reg(sz, src),
    CMPA(_, _, _) => 2,
    ADDI(sz, _, e) => if ea_is_dn(e) & size_bytes(sz) == 4 then 4 else 0,
    SUBI(sz, _, e) => if ea_is_dn(e) & size_bytes(sz) == 4 then 4 else 0,
    ANDI(sz, _, e) => if ea_is_dn(e) & size_bytes(sz) == 4 then 4 else 0,
    ORI(sz, _, e) => if ea_is_dn(e) & size_bytes(sz) == 4 then 4 else 0,
    EORI(sz, _, e) => if ea_is_dn(e) & size_bytes(sz) == 4 then 4 else 0,
    CMPI(sz, _, e) => if ea_is_dn(e) & size_bytes(sz) == 4 then 2 else 0,
    EOR(sz, _, e) => if ea_is_dn(e) & size_bytes(sz) == 4 then 4 else 0,
    ADDQ(sz, _, e) => if ea_is_an(e) then (if size_bytes(sz) == 4 then 2 else 4)
                      else if ea_is_dn(e) & size_bytes(sz) == 4 then 4 else 0,
    SUBQ(sz, _, e) => if ea_is_an(e) then (if size_bytes(sz) == 4 then 2 else 4)
                      else if ea_is_dn(e) & size_bytes(sz) == 4 then 4 else 0,
    CLR(sz, e) => if ea_is_dn(e) & size_bytes(sz) == 4 then 2 else 0,
    NEG(sz, e) => if ea_is_dn(e) & size_bytes(sz) == 4 then 2 else 0,
    NEGX(sz, e) => if ea_is_dn(e) & size_bytes(sz) == 4 then 2 else 0,
    NOT(sz, e) => if ea_is_dn(e) & size_bytes(sz) == 4 then 2 else 0,
    ADDX(sz, m, _, _) => if m then 0 else if size_bytes(sz) == 4 then 4 else 0,
    SUBX(sz, m, _, _) => if m then 0 else if size_bytes(sz) == 4 then 4 else 0,
    ABCD(m, _, _) => if m then 0 else 2,
    SBCD(m, _, _) => if m then 0 else 2,
    NBCD(e) => if ea_is_dn(e) then 2 else 0,
    SHIFT_REG(_, _, sz, false, cnt, _) =>
      (if size_bytes(sz) == 4 then 4 else 2) + 2 * (if cnt == 0b000 then 8 else unsigned(cnt)),
    SHIFT_REG(_, _, sz, true, _, _) => if size_bytes(sz) == 4 then 4 else 2,
    BCC(_, _, _) => { if taken then __m68k_cycles(2) else __m68k_cycles(4); 0 },
    BSR(_, _) => 2,
    DBCC(_, _, _) => { if taken then __m68k_cycles(2) else __m68k_cycles(4); 0 },
    EXG(_, _, _) => 2,
    BITOP_D(op, r, e) => if ea_is_dn(e) then bitop_idle(op)
                         else match e { EA_Imm(_) => 2, _ => 0 },
    BITOP_S(op, _, e) => if ea_is_dn(e) then bitop_idle(op) else 0,
    LEA(e, _) => match e { EA_Idx(_, _, _) => 2, EA_PCIdx(_, _, _) => 2, _ => 0 },
    PEA(e) => match e { EA_Idx(_, _, _) => 2, EA_PCIdx(_, _, _) => 2, _ => 0 },
    JMP(e) => match e { EA_Disp(_, _) => 2, EA_PCDisp(_, _) => 2, EA_AbsW(_) => 2,
                        EA_Idx(_, _, _) => 4, EA_PCIdx(_, _, _) => 4, _ => 0 },
    JSR(e) => match e { EA_Disp(_, _) => 2, EA_PCDisp(_, _) => 2, EA_AbsW(_) => 2,
                        EA_Idx(_, _, _) => 4, EA_PCIdx(_, _, _) => 4, _ => 0 },
    ANDI_SR(_) => 12,
    ORI_SR(_) => 12,
    EORI_SR(_) => 12,
    ANDI_CCR(_) => 12,
    ORI_CCR(_) => 12,
    EORI_CCR(_) => 12,
    MOVE_TO_SR(_) => 8,
    MOVE_TO_CCR(_) => 8,
    MOVE_FROM_SR(e) => if ea_is_dn(e) then 2 else 0,
    MOVEM(true, _, _, _) => 4,
    SCC(_, e) => 0,
    CHK(_, _, _) => 6,
    RESET() => 128,
    _ => 0
  }
}

/** the clocks of a transfer whose target is odd, before the fault */
val odd_idle : ast -> int
function odd_idle(i) = match i {
  BCC(_, _, _) => 2,
  BSR(_, _) => 2,
  DBCC(_, _, _) => 2,
  JMP(e) => match e { EA_Disp(_, _) => 2, EA_PCDisp(_, _) => 2, EA_AbsW(_) => 2,
                      EA_Idx(_, _, _) => 4, EA_PCIdx(_, _, _) => 4, _ => 0 },
  _ => 0
}

/** exception processing clocks beyond its bus cycles, per vector */
val m68k_exc_idle : int -> int
function m68k_exc_idle(v) =
  4

/** ---- 3. the decode group and the step body */

/** ---- 4. 68000 address-error rules the model does not have, each read off
   the SingleStepTests 68000 address-error cases (the oracle for them).

   4a. The stacked PC.  The model decodes every extension word before it
   executes, so its fetch cursor is at the end of the instruction when an
   operand access faults.  The 68000 consumes an operand's extension words
   just before that operand's access, and stacks the address of the last
   word consumed: FAULT_POS is the cursor after the extension words of
   the operand being accessed (decode_ea records them, locate_ea picks
   the k-th), and the frame stacks FAULT_POS - 2. */
register EA_NDEC : bits(2) = 0b00
register EA_NUSE : bits(2) = 0b00
register EA_END0 : bits(32)
register EA_END1 : bits(32)
register FAULT_POS : bits(32)
register DEC_END : bits(32)

val ea_decoded : unit -> unit
function ea_decoded() = {
  if EA_NDEC == 0b00 then EA_END0 = FETCH_PC else EA_END1 = FETCH_PC;
  EA_NDEC = EA_NDEC + 0b01
}

function decode_ea(mode, reg, sz) = {
  let e : ea = match mode {
    0b000 => EA_Dn(reg),
    0b001 => EA_An(reg),
    0b010 => EA_Ind(reg),
    0b011 => EA_PostInc(reg),
    0b100 => EA_PreDec(reg),
    0b101 => EA_Disp(reg, fetch_iword()),
    0b110 => {
      let ext = fetch_iword();
      EA_Idx(reg, ext[7 .. 0], decode_idx_word(ext))
    },
    0b111 => match reg {
      0b000 => EA_AbsW(fetch_iword()),
      0b001 => EA_AbsL(fetch_ilong()),
      0b010 => { let here = FETCH_PC; EA_PCDisp(here, fetch_iword()) },
      0b011 => {
        let here = FETCH_PC;
        let ext = fetch_iword();
        EA_PCIdx(here, ext[7 .. 0], decode_idx_word(ext))
      },
      0b100 => EA_Imm(fetch_imm(sz)),
      _     => throw(E_exc(VEC_ILLEGAL, sail_zeros(32)))
    }
  };
  ea_decoded();
  e
}

/** 4b. ADDX.L and SUBX.L -(Ay),-(Ax) move each long low word first: An
   steps down by 2 and the first access is to An - 2, so an odd An faults
   there with An two less, not four (LOWFIRST, set by the patch lines).
   Other long -(An) reads take the high word first, as the model does. */
register LOWFIRST : bool = false

/** section 6: the second -(An) of ADDX/SUBX/ABCD/SBCD and the -(An)
   destination of MOVE take no address-calculation clocks */
register XMEM : bool = false

$relift patch execute let l = locate_ea(EA_PreDec(rx), SizeB); ==> XMEM = true;\n    let l = locate_ea(EA_PreDec(rx), SizeB);

$relift patch execute let s = ea_read(EA_PreDec(ry), sz);\n    let dl = locate_ea(EA_PreDec(rx), sz); ==> LOWFIRST = true;\n    let s = ea_read(EA_PreDec(ry), sz);\n    XMEM = true;\n    let dl = locate_ea(EA_PreDec(rx), sz);

val predec_low_first : (reg3) -> ea_loc
function predec_low_first(r) = {
  let a = areg_read(r) - 0x00000002;
  areg_write(r, a);
  L_Mem(a)
}

function locate_ea(e, sz) = {
  FAULT_POS = if EA_NUSE == 0b00 then EA_END0 else EA_END1;
  EA_NUSE = EA_NUSE + 0b01;
  /** section 6: address calculation clocks, before the access */
  if not_bool(XMEM) then __m68k_cycles(ea_idle(e));
  match e {
    EA_PreDec(r) =>
      if LOWFIRST & size_bytes(sz) == 4 & areg_read(r)[0] == bitone
      then predec_low_first(r)
      else locate_ea_n(e, size_bytes(sz)),
    _ => locate_ea_n(e, size_bytes(sz))
  }
}

/** 4e. MOVE writes its destination with rules of its own: to (An)+ it
   writes before An steps (a fault leaves An alone); to -(An) a long goes
   low word first (4b) and the 68000 has already fetched one more word
   (the stacked PC is the cursor itself); to (xxx).L from a memory source
   it writes before it fetches the address's low word. */
val ea_is_mem : ea -> bool
function ea_is_mem(e) = match e {
  EA_Dn(_) => false,
  EA_An(_) => false,
  EA_Imm(_) => false,
  _ => true
}

function clause execute(MOVE(sz, src, dst)) = {
  let v = ea_read(src, sz);
  cc_logic(sz, v);
  match dst {
    EA_PostInc(r) => {
      FAULT_POS = EA_END1;
      EA_NUSE = EA_NUSE + 0b01;
      let a = areg_read(r);
      mem_write_sz(a, sz, v);
      areg_write(r, a + step_bytes(r, size_bytes(sz)))
    },
    EA_PreDec(r) => {
      LOWFIRST = true;
      XMEM = true;
      let l = locate_ea(dst, sz);
      FAULT_POS = EA_END1 + 0x00000002;
      loc_write(l, sz, v)
    },
    EA_AbsL(_) => {
      let l = locate_ea(dst, sz);
      if ea_is_mem(src) then FAULT_POS = EA_END1 - 0x00000002;
      loc_write(l, sz, v)
    },
    _ => ea_write(dst, sz, v)
  }
}

/** 4f. MOVEM: from memory through (An)+, a fault on the first word leaves
   An two past it; to -(An), longs go low word first, so the first write
   is to An - 2. */
function clause execute(MOVEM(to_regs, sz, mask, e)) = {
  let step = to_bits32(size_bytes(sz));
  if to_regs then {
    var addr : bits(32) = match e {
      EA_PostInc(an) => {
        let a = areg_read(an);
        if a[0] == bitone & mask != 0x0000 then areg_write(an, a + 0x00000002);
        a
      },
      _              => ea_addr(e)
    };
    foreach (i from 0 to 15) {
      if mask[i] == bitone then {
        movem_reg_write(i, sext_sz(sz, mem_read_sz(addr, sz)));
        addr = addr + step
      }
    };
    match e {
      EA_PostInc(an) => areg_write(an, addr),
      _              => ()
    }
  } else {
    match e {
      EA_PreDec(an) => {
        let initial = areg_read(an);
        if initial[0] == bitone & mask != 0x0000 & size_bytes(sz) == 4
        then mem_write_sz(initial - 0x00000002, SizeL, sail_zeros(32));
        var addr : bits(32) = initial;
        foreach (i from 0 to 15) {
          if mask[i] == bitone then {
            let idx = 15 - i;
            addr = addr - step;
            let v = if idx == 8 + unsigned(an) & CHOICE_movem_predec_per_model
                    then (if cpu_gen() >= 2 then initial - step else initial)
                    else movem_reg_read(idx, sz);
            mem_write_sz(addr, sz, v)
          }
        };
        areg_write(an, addr)
      },
      _ => {
        var addr : bits(32) = ea_addr(e);
        foreach (i from 0 to 15) {
          if mask[i] == bitone then {
            mem_write_sz(addr, sz, movem_reg_read(i, sz));
            addr = addr + step
          }
        }
      }
    }
  }
}

/** 4c. A transfer to an odd address faults on the prefetch of the target,
   as an instruction-stream read outside instruction processing (I/N = 1),
   stacking the target less 4.  JMP, Bcc, RTS, RTE and the rest fault
   after their own work (checked at the end of the step); JSR faults
   before it pushes. */
val odd_target : (bits(32), int) -> unit
function odd_target(a, idle) =
  if a[0] == bitone then {
    FAULT_IN = true;
    /** section 6: the instruction's own clocks; the IRC refill behind its
       last extension word never happens */
    __m68k_cycles(idle - (if EXT_N >= 1 then 4 else 0));
    FAULT_POS = a - 0x00000002;
    access_fault(VEC_ADDRESS_ERROR, a, ACC_PROGRAM, true, 2, sail_zeros(32))
  }

function clause execute(JSR(e)) = {
  let a = ea_addr(e);
  odd_target(a, match e { EA_Disp(_, _) => 2, EA_PCDisp(_, _) => 2, EA_AbsW(_) => 2,
                          EA_Idx(_, _, _) => 4, EA_PCIdx(_, _, _) => 4, _ => 0 });
  push32(PC);
  PC = a
}

/** 4d. CLR and MOVE from SR read their destination before they write it
   (a 68000 read-modify-write cycle): an odd destination faults on the
   read, before the flags change. */
function clause execute(CLR(sz, e)) = {
  let l = locate_ea(e, sz);
  let _ = loc_read(l, sz);
  cc_logic(sz, sail_zeros(32));
  loc_write(l, sz, sail_zeros(32))
}

function clause execute(SCC(c, e)) = match e {
  EA_Dn(_) => ea_write(e, SizeB, if cond_test(c) then 0x000000FF else sail_zeros(32)),
  _ => {
    let l = locate_ea(e, SizeB);
    let _ = loc_read(l, SizeB);
    loc_write(l, SizeB, if cond_test(c) then 0x000000FF else sail_zeros(32))
  }
}

function clause execute(MOVE_FROM_SR(e)) = {
  let l = locate_ea(e, SizeW);
  let _ = loc_read(l, SizeW);
  loc_write(l, SizeW, sail_zero_extend(sr_get(), 32))
}

val m68k_step : bits(16) -> unit
function m68k_step(op) = {
  /** fetch_begin(PC) without its odd-PC check: lifted code starts only at
     even addresses, and a transfer to an odd one faults in the transfer
     (section 4) */
  INSTR_PC = PC;
  DECODE_RESERVED = false;
  FETCH_PC = PC + 0x00000002;
  IN_EXCEPTION = false;
  IR = op;
  FAULT_IN = false;
  EA_NDEC = 0b00;
  EA_NUSE = 0b00;
  EXT_N = 0;
  LOWFIRST = false;
  XMEM = false;
  CHOICE_link_a7_pushes_decremented_sp = true;
  let instr = decode(op);
  if EA_NDEC == 0b00 then EA_END0 = FETCH_PC;
  if EA_NDEC != 0b10 then EA_END1 = FETCH_PC;
  FAULT_POS = FETCH_PC;
  DEC_END = FETCH_PC;
  __m68k_ast(instr);
  PC = FETCH_PC;
  m68k_pre(instr);
  execute(instr);
  /** section 4: a transfer to an odd address faults on the prefetch of
     the target, after the instruction's own work, as an instruction-
     stream read outside instruction processing (I/N = 1); the stacked
     PC is the target less 4 [SST 68000 Bcc/JMP/RTS address-error cases] */
  odd_target(PC, odd_idle(instr));
  /** section 6: the prefetch at the end of the instruction.  Straight-line
     code refills IRC once (4); a transfer refills IR and IRC at the
     target (8), and an extension word it consumed (a displacement or an
     address) was already in IRC and is not refilled behind (-4). */
  if PC == FETCH_PC then __m68k_cycles(4)
  else __m68k_cycles(if EXT_N >= 1 then 4 else 8);
  __m68k_cycles(m68k_idle(instr));
  __m68k_end(PC)
}

/** ---- 3b. exception processing as shared templates.  An exception site
   in an instruction template does not inline take_exception: it hands
   the vector number and the model state the frame reads (the fault
   latches, INSTR_PC, FETCH_PC, IR, PC, the fault address) to one shared
   template per vector, generated from this group (the word is the vector
   number).  __m68k_xin(k) is input k of the site, in the order of
   cpus/m68k/gen/src/cut.rs XIN. */
val __m68k_xin : int -> bits(32)

/** the I/N bit of the group-0 status word: set for the prefetch of a
   transfer target (section 4), clear while an instruction runs */
register FAULT_IN : bool = false

/** 68000 group-0 frame [UM000 Figure 6-7] as SingleStepTests records it:
   the status word's unassigned bits 15-5 carry IR bits 15-5, and the
   stacked PC is the fetch cursor less 2 (the model stacks the cursor) */
function push_frame_group0_000(old_sr, pc_val, fault_addr) = {
  let ssw : bits(16) =
    IR[15 .. 5] @ bool_to_bits(FAULT_IS_READ) @ bool_to_bits(FAULT_IN) @ FAULT_FC;
  let pc = pc_val - 0x00000002;
  /** section 6: the words in the order the 68000 writes them, as
     SingleStepTests records the bus (the stack pointer as the model's
     pushes leave it at each write) */
  let sp = sp_read();
  sp_write(sp - 0x00000004);
  mem_write(sp - 0x00000002, 2, pc[15 .. 0]);
  sp_write(sp - 0x00000006);
  mem_write(sp - 0x00000006, 2, old_sr);
  mem_write(sp - 0x00000004, 2, pc[31 .. 16]);
  sp_write(sp - 0x00000008);
  mem_write(sp - 0x00000008, 2, IR);
  sp_write(sp - 0x0000000C);
  mem_write(sp - 0x0000000A, 2, fault_addr[15 .. 0]);
  sp_write(sp - 0x0000000E);
  mem_write(sp - 0x0000000E, 2, ssw);
  mem_write(sp - 0x0000000C, 2, fault_addr[31 .. 16])
}

/** the 68000's three-word frame [UM000 6.3.9] in the order the 68000
   writes it: PC low, SR, PC high (SingleStepTests, ares) */
function push_frame_general(vn, old_sr, pc_val) = {
  let sp = sp_read();
  sp_write(sp - 0x00000004);
  mem_write(sp - 0x00000002, 2, pc_val[15 .. 0]);
  sp_write(sp - 0x00000006);
  mem_write(sp - 0x00000006, 2, old_sr);
  mem_write(sp - 0x00000004, 2, pc_val[31 .. 16])
}

val m68k_exc : bits(8) -> unit
function m68k_exc(v) = {
  INSTR_PC = __m68k_xin(0);
  FETCH_PC = __m68k_xin(1);  /** FAULT_POS at the site */
  IR = __m68k_xin(2)[15 .. 0];
  PC = __m68k_xin(3);
  FAULT_FC = __m68k_xin(4)[2 .. 0];
  FAULT_IS_READ = __m68k_xin(5)[0] == bitone;
  FAULT_IS_PROG = __m68k_xin(6)[0] == bitone;
  FAULT_IN = __m68k_xin(8)[0] == bitone;
  IN_EXCEPTION = false;
  FAULT_POS = sail_zeros(32);
  DEC_END = sail_zeros(32);
  /** section 6: exception processing starts with its own idle clocks
     (m68k_exc_idle) and ends with the refill at the handler, two reads
     with 2 idle clocks between them */
  __m68k_cycles(m68k_exc_idle(unsigned(v)));
  let _ = take_exception(unsigned(v), __m68k_xin(7));
  __m68k_cycles(10);
  __m68k_end(PC)
}

/** ---- 7. the machine's side of STOP, RESET and TAS, and the entry
   blocks the runtime runs: an interrupt, or an exception it raises, at
   ENTRY + vector, and reset at ENTRY + 0 (cpus/m68k/src/lift/mod.rs). */
val __m68k_stop : unit -> unit
val __m68k_reset : unit -> unit
val __m68k_tas : bits(32) -> bits(8)
val __m68k_ret : unit -> bits(32)
val __m68k_level : unit -> bits(3)

/** STOP: the SR write, then the machine waits for an interrupt the new
   mask lets through (the intrinsic, after the instruction's clocks) */
function clause execute(STOP(imm)) = {
  require_supervisor();
  sr_set(imm);
  PROC_STATE = PS_STOPPED;
  __m68k_stop()
}

/** RESET: the reset line is asserted for the 124 clocks after the
   instruction's first 4 [UM000 8, RESET 132(1/0)] */
function clause execute(RESET()) = {
  require_supervisor();
  __m68k_reset()
}

/** TAS to memory: one locked read-modify-write cycle (read, 2 idle
   clocks, write [UM000 Table 8-10, TAS 14(2/1)]) that the machine performs,
   since a bus may refuse the write half (the Mega Drive's does) */
function clause execute(TAS(e)) = match e {
  EA_Dn(r) => {
    let v = dreg_read(r, SizeB);
    cc_logic(SizeB, v);
    dreg_write(r, SizeB, v | 0x00000080)
  },
  _ => {
    let l = locate_ea(e, SizeB);
    match l {
      L_Mem(a) => {
        __m68k_cycles(4);
        let v = __m68k_tas(bus_addr(a));
        cc_logic(SizeB, sail_zero_extend(v, 32));
        __m68k_cycles(6)
      },
      _ => {
        let v = loc_read(l, SizeB);
        cc_logic(SizeB, v);
        loc_write(l, SizeB, v | 0x00000080)
      }
    }
  }
}

/** whether vector v is taken for an interrupt: the autovectors, the
   uninitialized and spurious ones and the user vectors [UM000 6.3] */
val entry_is_irq : bits(8) -> bool
function entry_is_irq(v) = {
  let n = unsigned(v);
  n == 15 | (n >= 24 & n <= 31) | n >= 64
}

/** an entry block.  Reset (vector 0): S set, T clear, the mask 7, then
   SSP and PC from vectors 0 and 1, 40 clocks with the two prefetch reads
   [UM000 Table 8-14].  Any other: the interrupt or exception sequence of
   the 68000 microcode as ares orders it (ISC, m68000.cpp exception):
   6 idle clocks, PC low pushed, for an interrupt the acknowledge cycle
   (18 clocks, autovectored as the Mega Drive answers), SR and PC high
   pushed, the vector read, and the refill with 2 idle clocks between its
   reads.  The mask becomes the level the runtime stored (an exception
   it raises stores the current mask), and the stacked PC is the return
   address it stored. */
val m68k_entry : bits(8) -> unit
function m68k_entry(v) = {
  IN_EXCEPTION = false;
  FAULT_IN = false;
  FAULT_POS = sail_zeros(32);
  DEC_END = sail_zeros(32);
  PROC_STATE = PS_NORMAL;
  if v == 0x00 then {
    SR_T1 = false;
    SR_S = true;
    SR_IPL = 0b111;
    __m68k_cycles(16);
    ISP = mem_read(0x00000000, 4, ACC_DATA);
    PC = mem_read(0x00000004, 4, ACC_DATA);
    __m68k_cycles(8)
  } else {
    let ret = __m68k_ret();
    let old_sr = exception_enter_supervisor();
    SR_IPL = __m68k_level();
    __m68k_cycles(6);
    let sp = sp_read();
    mem_write(sp - 0x00000002, 2, ret[15 .. 0]);
    if entry_is_irq(v) then __m68k_cycles(18);
    mem_write(sp - 0x00000006, 2, old_sr);
    mem_write(sp - 0x00000004, 2, ret[31 .. 16]);
    sp_write(sp - 0x00000006);
    PC = mem_read(vector_addr(unsigned(v)), 4, ACC_DATA);
    __m68k_cycles(10)
  };
  __m68k_end(PC)
}

val __ExcM68K : bits(9) -> unit
scattered function __ExcM68K
function clause __ExcM68K (0b00000 @ r : bits(4)) = m68k_exc(0b0000 @ r)
function clause __ExcM68K (0b00001 @ r : bits(4)) = m68k_exc(0b0001 @ r)
function clause __ExcM68K (0b00010 @ r : bits(4)) = m68k_exc(0b0010 @ r)
function clause __ExcM68K (0b00011 @ r : bits(4)) = m68k_exc(0b0011 @ r)
function clause __ExcM68K (0b1 @ v : bits(8)) = m68k_entry(v)

val __DecodeM68K : bits(16) -> unit
scattered function __DecodeM68K
function clause __DecodeM68K (0b0000 @ r : bits(12)) = m68k_step(0b0000 @ r)
function clause __DecodeM68K (0b0001 @ r : bits(12)) = m68k_step(0b0001 @ r)
function clause __DecodeM68K (0b0010 @ r : bits(12)) = m68k_step(0b0010 @ r)
function clause __DecodeM68K (0b0011 @ r : bits(12)) = m68k_step(0b0011 @ r)
function clause __DecodeM68K (0b0100 @ r : bits(12)) = m68k_step(0b0100 @ r)
function clause __DecodeM68K (0b0101 @ r : bits(12)) = m68k_step(0b0101 @ r)
function clause __DecodeM68K (0b0110 @ r : bits(12)) = m68k_step(0b0110 @ r)
function clause __DecodeM68K (0b0111 @ r : bits(12)) = m68k_step(0b0111 @ r)
function clause __DecodeM68K (0b1000 @ r : bits(12)) = m68k_step(0b1000 @ r)
function clause __DecodeM68K (0b1001 @ r : bits(12)) = m68k_step(0b1001 @ r)
function clause __DecodeM68K (0b1010 @ r : bits(12)) = m68k_step(0b1010 @ r)
function clause __DecodeM68K (0b1011 @ r : bits(12)) = m68k_step(0b1011 @ r)
function clause __DecodeM68K (0b1100 @ r : bits(12)) = m68k_step(0b1100 @ r)
function clause __DecodeM68K (0b1101 @ r : bits(12)) = m68k_step(0b1101 @ r)
function clause __DecodeM68K (0b1110 @ r : bits(12)) = m68k_step(0b1110 @ r)
function clause __DecodeM68K (0b1111 @ r : bits(12)) = m68k_step(0b1111 @ r)
