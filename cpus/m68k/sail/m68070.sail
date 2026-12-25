/*! relift SCC68070 overlay, loaded by relift-cpu-m68k-gen after
   m68000.sail (which it builds on) for Variant::M68070.
   Copyright (c) relift contributors, MIT.

   Source: Philips "PCB68070 16-bit microprocessor" development data,
   November 1985 [DS070], cited by table and figure; anything it does not
   state is marked [unverified].  The model keeps CPU = MC68000: the
   68070 runs the 68000 user and supervisor instruction set [DS070
   General description], so the decoder and every instruction's semantics
   are the 68000's.  What this file changes, in order:
   1. the address is never cut to 24 bits: the 68070 decodes A31 and A30
      of its 32-bit internal address (on-chip peripherals at 0x80000000,
      [DS070 Tables 1 and 2]), so the bus sees all 32 bits and the machine
      decides what the pins A1-A23 see;
   2. exception frames carry the format/vector word, 68010-style: the
      short format $0 (4 words) for every exception but bus and address
      error, which stack the 68070 long format $F (17 words) [DS070
      Fig. 13, Fig. 15]; the vector table is fixed at 0 (no VBR: the model's
      have_vbr stays false, [DS070 AV pin: "a fixed vector table"]);
   3. RTE reads the format word: $0 pops 4 words, $F 17, any other format
      is a format error, vector 14 [DS070 68070 stack format, Table 4];
   4. the 68070 clocks [DS070 Tables 7-19].

   MOVE from SR stays unprivileged, as on the 68000: [DS070 Table 5 and
   Table 18] list it with no privilege note [unverified against the user
   manual]. */

/** ---- 1. the 32-bit address */
function bus_addr(a) = a

/** ---- 2. frames */
function have_frame_format_word() = true

/** the short format $0 [DS070 Fig. 13]: SR, PC high, PC low, format and
   vector, from the lowest address up; the order of the four writes is
   [unverified] (the model's push order) */
function push_frame_general(vn, old_sr, pc_val) = {
  push16(fmt_vec_word(0x0, vn));
  push32(pc_val);
  push16(old_sr)
}

/** the special status word [DS070 Fig. 14]: RR 15 (0: rerun on RTE), IF
   13 (instruction fetch), DF 12 (data fetch), RM 11, HB 10, BY 9, RW 8
   (read), HW 7, LC 6, BM 5 (the on-chip MMU), FC2-FC0 2-0.  RM, HB, HW
   and LC are written as 0 [unverified]: the model does not track them */
val ssw_070 : unit -> bits(16)
function ssw_070() =
  0b00 @ bool_to_bits(FAULT_IS_PROG) @ bool_to_bits(not_bool(FAULT_IS_PROG))
  @ 0b000 @ bool_to_bits(FAULT_IS_READ) @ 0b00000 @ FAULT_FC

/** the long format $F, 17 words [DS070 Fig. 13], from the lowest address
   up: SR, PCH, PCL, format/vector, SSW, MM, two internal words, TPDH,
   TPDL, TPFH, TPFL, DBINH, DBINL, IR, IRC, one internal word.  The fault
   address goes in TPF [unverified: the datasheet says only that the
   address of the aborted cycle is saved]; the internal words, MM, TPD,
   DBIN and IRC are 0, the stacked PC is the model's [unverified] */
val push_frame_format_f : (range(0, 255), bits(16), bits(32), bits(32)) -> unit
function push_frame_format_f(vn, old_sr, pc_val, fault_addr) = {
  push16(sail_zeros(16));
  push16(sail_zeros(16));
  push16(IR);
  push32(sail_zeros(32));
  push32(fault_addr);
  push32(sail_zeros(32));
  push32(sail_zeros(32));
  push16(sail_zeros(16));
  push16(ssw_070());
  push16(fmt_vec_word(0xF, vn));
  push32(pc_val);
  push16(old_sr)
}

function raise_access_fault(vn, fault_addr, pc_val, instr_addr) = {
  if IN_EXCEPTION then { PROC_STATE = PS_HALTED }
  else {
    IN_EXCEPTION = true;
    let old_sr = exception_enter_supervisor();
    push_frame_format_f(vn, old_sr, pc_val, fault_addr);
    PC = mem_read(vector_addr(vn), 4, ACC_DATA)
  }
}

/** ---- 3. RTE: format $0 pops 4 words, $F 17; any other format is a
   format error, which leaves the frame where it was.  A long frame is
   popped whole and its bus cycle is not rerun [unverified: the 68070
   reruns it unless RR is set].  Its clocks beyond the 3 of every
   instruction: short 39 (5/0), long without rerun 140 (18/0) [Table 18];
   the 13 words of a long frame not read here are charged as idle
   clocks. */
function do_rte() = {
  let frame_sp = sp_read();
  let sr = pop16();
  let pc = pop32();
  let fmt = pop16()[15 .. 12];
  let long = fmt == 0xF;
  if not_bool(fmt == 0x0 | long) then {
    sp_write(frame_sp);
    throw(E_exc(VEC_FORMAT_ERROR, sail_zeros(32)))
  };
  sp_write(frame_sp + (if long then 0x00000022 else 0x00000008));
  __m68k_cycles_dyn(if long then 0x00000075 else 0x00000010);
  sr_set(sr);
  PC = pc
}

/** ---- 4. timing [DS070 Tables 7-19].  Every instruction ends with one
   instruction-stream read (4 clocks), taken or not; an extension word or
   an operand word is a read or write of 4 clocks (the counts in brackets,
   reads/writes); every instruction has 3 internal clocks on top (NOP,
   MOVE Rn,Rn, ADD <ea>,Dn: 7 (1/0)), and m68k_idle adds what the tables
   say beyond that. */

/** Table 7: -(An) 7 (1/0), d(An) and d(PC) 11 (2/0), d(An,Xi) and
   d(PC,Xi) 14 (2/0): the clocks beyond the reads */
function ea_idle(e) = match e {
  EA_PreDec(_) => 3,
  EA_Disp(_, _) => 3,
  EA_PCDisp(_, _) => 3,
  EA_Idx(_, _, _) => 6,
  EA_PCIdx(_, _, _) => 6,
  _ => 0
}

/** every -(An) takes its calculation clocks (Table 17 ADDX/ABCD -(Ay),-(Ax)
   and Table 8 MOVE to -(An) include both) */
function locate_ea(e, sz) = {
  FAULT_POS = if EA_NUSE == 0b00 then EA_END0 else EA_END1;
  EA_NUSE = EA_NUSE + 0b01;
  __m68k_cycles(ea_idle(e));
  match e {
    EA_PreDec(r) =>
      if LOWFIRST & size_bytes(sz) == 4 & areg_read(r)[0] == bitone
      then predec_low_first(r)
      else locate_ea_n(e, size_bytes(sz)),
    _ => locate_ea_n(e, size_bytes(sz))
  }
}

/** Table 13: a register shift is 13 + 3n (1/0) */
function m68k_pre(i) = match i {
  /** Table 15 DBcc: cc true 14 (2/0), cc false 17 (2/0) */
  DBCC(c, _, _) => __m68k_cycles_dyn(if cond_test(c) then 0x00000003 else 0x00000006),
  SHIFT_REG(_, _, sz, true, cnt, _) =>
    { let k = __m68k_D(cnt) & 0x0000003F; __m68k_cycles_dyn(k + k + k) },
  _ => ()
}

val ea_is_abs : ea -> bool
function ea_is_abs(e) = match e { EA_AbsW(_) => true, EA_AbsL(_) => true, _ => false }

/** Table 16 MOVEM: 26+7n (M to R) and 23+7n (R to M) for (An), n the
   register count and 11n for longs; d(An), xxx.S and d(PC) are 4 more
   (their extension word), xxx.L 8, d(An,Xi) and d(PC,Xi) 7: the
   address calculation of Table 7 less 3.  (An)+ and -(An) are (An)'s */
val movem_ea_070 : ea -> int
function movem_ea_070(e) = match e {
  EA_Disp(_, _) => -3,
  EA_PCDisp(_, _) => -3,
  EA_Idx(_, _, _) => -3,
  EA_PCIdx(_, _, _) => -3,
  _ => 0
}

/** Table 10: MULU and MULS 76 (1/0) whatever the operands */
function mul_clocks(signed_mul, s) = __m68k_cycles(69)

/** Table 14: a static bit number costs 3, a changing operation 3 */
val bit_idle_070 : (bits(2), bool) -> int
function bit_idle_070(op, static_n) =
  (if static_n then 3 else 0) + (if op != 0b00 then 3 else 0)

/** Table 10: DIVU 130 (1/0) whatever the operands; DIVS at most 169
   (1/0), charged as 169 [unverified: the datasheet gives only the
   maximum].  An overflowing divide is charged the same [unverified]. */
function divu_clocks(dvd, dvs) = __m68k_cycles(123)

function divs_clocks(dvd, dvs) = __m68k_cycles(162)

/** the internal clocks beyond the 3 every instruction has, after
   execute; PC != FETCH_PC is a taken transfer.  Each line names its
   table; the forms the tables do not give (MULU/MULS, CHK, TRAP,
   TRAPV, BSR, the SR/CCR immediates, MOVEA, MOVEQ) are
   [unverified] */
function m68k_idle(i) = {
  let taken = PC != FETCH_PC;
  3 + (match i {
    ADDI(_, _, _) => 3,
    SUBI(_, _, _) => 3,
    ANDI(_, _, _) => 3,
    ORI(_, _, _) => 3,
    EORI(_, _, _) => 3,
    CMPI(_, _, _) => 3,
    ADDX(_, m, _, _) => if m then 3 else 0,
    SUBX(_, m, _, _) => if m then 3 else 0,
    ABCD(m, _, _) => if m then 6 else 3,
    SBCD(m, _, _) => if m then 6 else 3,
    CMPM(_, _, _) => 3,
    NBCD(_) => 3,
    SCC(_, _) => 6,
    TAS(e) => if ea_is_dn(e) then 3 else 0,
    SHIFT_REG(_, _, _, false, cnt, _) =>
      6 + 3 * (if cnt == 0b000 then 8 else unsigned(cnt)),
    SHIFT_REG(_, _, _, true, _, _) => 6,
    SHIFT_MEM(_, _, _) => 3,
    BITOP_D(op, _, _) => bit_idle_070(op, false),
    BITOP_S(op, _, _) => bit_idle_070(op, true),
    MOVEM(to_regs, _, mask, e) => {
      let n = popcount16(mask);
      __m68k_cycles_dyn(n + n + n);
      (if to_regs then 15 else 12) + movem_ea_070(e)
    },
    BCC(_, _, _) => if EXT_N >= 1 then 3 else 6,
    BSR(_, _) => 3,
    JMP(e) => if ea_is_abs(e) then 3 else 0,
    LEA(e, _) => if ea_is_abs(e) then 3 else 0,
    JSR(e) => if ea_is_abs(e) then 6 else 3,
    PEA(e) => if ea_is_abs(e) then 6 else 3,
    MOVE_TO_SR(_) => 3,
    MOVE_TO_CCR(_) => 3,
    ANDI_SR(_) => 3,
    ORI_SR(_) => 3,
    EORI_SR(_) => 3,
    ANDI_CCR(_) => 3,
    ORI_CCR(_) => 3,
    EORI_CCR(_) => 3,
    MOVEP(sz, to_mem, _, _, _) =>
      if to_mem then (if size_bytes(sz) == 4 then 12 else 6)
      else (if size_bytes(sz) == 4 then 9 else 3),
    EXG(_, _, _) => 6,
    LINK(_, _, _) => 6,
    RESET() => 147,
    RTR() => 3,
    STOP(_) => 2,
    _ => 0
  })
}

/** TAS to memory: read and write, 4 clocks each, in one locked cycle
   (Table 12: 15 (1/1) with one read less in the address calculation) */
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
        __m68k_cycles(4)
      },
      _ => {
        let v = loc_read(l, SizeB);
        cc_logic(SizeB, v);
        loc_write(l, SizeB, v | 0x00000080)
      }
    }
  }
}

/** CLR does not read its destination (Table 12: one read cycle less
   than the address calculation) */
function clause execute(CLR(sz, e)) = {
  cc_logic(sz, sail_zeros(32));
  ea_write(e, sz, sail_zeros(32))
}

/** Scc and MOVE from SR to memory keep the 68000's read before the
   write: Table 12 (Scc 17 (1/1)+) and Table 18 (MOVE from SR 11 (1/1)+)
   add the address calculation with its read, where CLR and TAS take one
   read off it */
/** the step body of m68000.sail with the 68070's single end-of-
   instruction fetch */
function m68k_step(op) = {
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
  odd_target(PC, odd_idle(instr));
  __m68k_cycles(4);
  __m68k_cycles(m68k_idle(instr));
  __m68k_end(PC)
}

/** Table 19: illegal instruction, privilege violation and trace 55
   (3/4), bus and address error 158 (3/17): 4 or 17 writes, the vector's
   two reads and the handler's first fetch, so 27 and 78 internal clocks.
   The other exceptions (TRAP, TRAPV, CHK, zero divide, format error,
   line A and F) are charged as 55 [unverified]. */
function m68k_exc_idle(v) = if v == 2 | v == 3 then 78 else 27

function m68k_exc(v) = {
  INSTR_PC = __m68k_xin(0);
  FETCH_PC = __m68k_xin(1);
  IR = __m68k_xin(2)[15 .. 0];
  PC = __m68k_xin(3);
  FAULT_FC = __m68k_xin(4)[2 .. 0];
  FAULT_IS_READ = __m68k_xin(5)[0] == bitone;
  FAULT_IS_PROG = __m68k_xin(6)[0] == bitone;
  FAULT_IN = __m68k_xin(8)[0] == bitone;
  IN_EXCEPTION = false;
  FAULT_POS = sail_zeros(32);
  DEC_END = sail_zeros(32);
  __m68k_cycles(m68k_exc_idle(unsigned(v)));
  let _ = take_exception(unsigned(v), __m68k_xin(7));
  __m68k_cycles(4);
  __m68k_end(PC)
}

/** an entry block.  Reset as on the 68000 [unverified for the 68070].
   An interrupt is 65 (4/4) [Table 19]: the acknowledge cycle (4, as the
   table assumes), the four writes of the short frame, the vector's two
   reads and the first fetch, so 33 internal clocks; an exception the
   runtime raises is charged as the 55 of Table 19 */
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
    __m68k_cycles(if entry_is_irq(v) then 37 else 27);
    push16(fmt_vec_word(0x0, unsigned(v)));
    push32(ret);
    push16(old_sr);
    PC = mem_read(vector_addr(unsigned(v)), 4, ACC_DATA);
    __m68k_cycles(4)
  };
  __m68k_end(PC)
}
