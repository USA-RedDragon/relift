/*! relift MC68008 overlay, loaded by relift-cpu-m68k-gen after
   m68000.sail (which it builds on) for Variant::M68008.
   Copyright (c) relift contributors, MIT.

   Source: Motorola "M68000 8-/16-/32-Bit Microprocessors User's Manual"
   (M68000UM/AD), Section 7 "8-Bit Instruction Execution Times", Tables
   7-1 to 7-15 [UM 7-n], against Section 8, the 68000's [UM 8-n]; the
   MC68008 pages of Sections 1 to 3 for the bus [UM 1.2, UM 3.1].
   Anything the manual does not state is marked [unverified].

   The 68008 is the 68000: the same instruction set and semantics, the
   same internal clocks, exception frames, vectors and address-error rules
   [UM 1.1: "basically the same with the exception of the MC68008"].  The
   model keeps CPU = MC68000 and every rule of m68000.sail.  What differs
   is the bus, and this file changes only that:
   1. the data bus is 8 bits wide [UM 3.2], so every bus cycle moves a
      byte in 4 clocks: a word access (an instruction word, a word
      operand) is two cycles, 8 clocks, and a long four, 16; a byte access
      stays one cycle of 4.  Section 7's counts are Section 8's with each
      word cycle doubled: n(r/w) counts byte cycles;
   2. the address bus of the 48-pin DIP has 20 lines, A0-A19 [UM 1.2,
      Figure 3-4], so every address wraps at 1 MB.  The 52-pin PLCC has 22
      (A0-A21, 4 MB) [UM 1.2, Figure 3-5]: that package is the same
      templates with a 22-bit mask, which relift does not generate.

   The 48-pin package also ties IPL0 and IPL2 together into one pin, so
   only interrupt levels 2, 5 and 7 exist [UM 3.6]: that is the machine's
   wiring of the interrupt lines and needs no template change.

   Constants of m68000.sail that are bus cycles are doubled here; the
   internal ones stay.  MULU/MULS keep the 68000's internal steps: MULU
   42+2n [UM 7-5 notes].

   Four timings are [unverified] against hardware:
   1. MOVE to SR and MOVE to CCR take Table 7-13's 18(4/0) [UM 7-13],
      not the 20 that the 68000's 12(2/0) [UM 8-12] gives with its read
      doubled;
   2. DIVU and DIVS are the 68000's clocks plus 4, the second byte cycle
      of the prefetch, bounded by Table 7-5's maxima, DIVU 144 and DIVS
      162 [UM 7-5];
   3. the interrupt acknowledge is 18 clocks, the autovectored answer of
      m68000.sail, so an interrupt entry is the 68000's plus 28, as
      72(9/6) [UM 7-15] is 28 more than 44(5/3) [UM 8-14];
   4. TAS to memory takes the derived 18 (TAS (An)): the 68000's sequence
      with its read and write as byte cycles of 4 clocks and the prefetch
      as two, since Table 7-7's 14(2/1)+ [UM 7-7], the 68000's count,
      cannot hold the two byte cycles of the prefetch.

   On the bus form a word or long access that may reach a device is moved
   as its byte cycles, 4 clocks apart, the byte at the lower address first
   [UM 4.1.1, 4.1.2, Figure 2-7]: the lifter (src/lift/rt.rs) does that,
   the templates charge the clocks below. */

/** ---- 1. the bus: 20 address lines [UM 1.2] */
function bus_addr(a) = a & 0x000FFFFF

/** a byte cycle is 4 clocks [UM 7 intro]: a byte 4, a word 8, a long 16
   [UM 7-1: (An) 4(1/0), 8(2/0), 16(4/0)] */
val bus_clocks : forall 'n, 'n in {1, 2, 4}. int('n) -> int
function bus_clocks(size) = if size == 4 then 16 else if size == 2 then 8 else 4

/** the extension words not yet fetched at a faulting operand access,
   two byte cycles each */
function fault_unfetched(addr, size) =
  if size > 1 & addr[0] == bitone then
    { let k = DEC_END - FAULT_POS; __m68k_cycles_dyn(sail_zeros(32) - (k + k + k + k)) }

function mem_read_acc(addr, size, acc) = {
  fault_unfetched(addr, size);
  check_data_align(addr, acc);
  __m68k_cycles(bus_clocks(size));
  __m68k_read(bus_addr(addr), size, acc.fc)
}

function mem_write_acc(addr, size, acc) = {
  fault_unfetched(addr, size);
  check_data_align(addr, acc);
  __m68k_cycles(bus_clocks(size));
  __m68k_write(bus_addr(addr), size, acc.fc, acc.data[8 * size - 1 .. 0])
}

/** an instruction word is two byte reads [UM 7-1: #<data> byte and word
   8(2/0)] */
function fetch_iword() = {
  let w = __m68k_iword(FETCH_PC);
  FETCH_PC = FETCH_PC + 0x00000002;
  EXT_N = EXT_N + 1;
  __m68k_cycles(8);
  w
}

/** ---- 2. the internal clocks of m68000.sail section 6, with the bus
   cycles it charges as constants doubled.  The 68000's ANDI/ORI/EORI to
   SR and CCR (20(3/0)) and MOVEM to registers (12+4n (3+n/0)) charge a
   read among their 12 and 4 clocks [UM 8-12, 8-10]: 16 here, for 32(6/0)
   [UM 7-13] and 24+8n (6+2n/0) [UM 7-11].  MOVE to SR and to CCR take
   Table 7-13's 18(4/0) [UM 7-13]: 10 here [unverified].
   DBcc with the count expired reads the word after it and drops it, with
   2 internal clocks: 14(3/0) [UM 8-9], 26(6/0) [UM 7-10], so 10 here
   beyond its two reads; with cc true the 4 clocks are internal (12(2/0)
   [UM 8-9], 20(4/0) [UM 7-10]). */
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
    DBCC(c, _, _) => {
      if taken then __m68k_cycles(2)
      else if cond_test(c) then __m68k_cycles(4)
      else __m68k_cycles(10);
      0
    },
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
    ANDI_SR(_) => 16,
    ORI_SR(_) => 16,
    EORI_SR(_) => 16,
    ANDI_CCR(_) => 16,
    ORI_CCR(_) => 16,
    EORI_CCR(_) => 16,
    MOVE_TO_SR(_) => 10,
    MOVE_TO_CCR(_) => 10,
    MOVE_FROM_SR(e) => if ea_is_dn(e) then 2 else 0,
    MOVEM(true, _, _, _) => 8,
    SCC(_, e) => 0,
    CHK(_, _, _) => 6,
    RESET() => 128,
    _ => 0
  }
}

/** a transfer to an odd address: the refill behind its last extension
   word that never happens is two byte reads */
function odd_target(a, idle) =
  if a[0] == bitone then {
    FAULT_IN = true;
    __m68k_cycles(idle - (if EXT_N >= 1 then 8 else 0));
    FAULT_POS = a - 0x00000002;
    access_fault(VEC_ADDRESS_ERROR, a, ACC_PROGRAM, true, 2, sail_zeros(32))
  }

/** the step body of m68000.sail with the 68008's prefetch: straight-line
   code refills IRC with two byte reads (8: NOP 8(2/0) [UM 7-13]); a
   transfer refills IR and IRC (16: JMP (An) 16(4/0) [UM 7-11]), less the
   extension word it consumed (Bcc.W taken 18(4/0) [UM 7-10]) */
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
  if PC == FETCH_PC then __m68k_cycles(8)
  else __m68k_cycles(if EXT_N >= 1 then 8 else 16);
  __m68k_cycles(m68k_idle(instr));
  __m68k_end(PC)
}

/** exception processing: the 68000's 4 idle clocks, the frame and the
   vector through the bus, and the refill at the handler as four byte
   reads with the 68000's 2 idle clocks among them (18): TRAP, illegal
   instruction and privilege violation 62(8/6), address and bus error
   94(8/14) [UM 7-15] */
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
  __m68k_cycles(18);
  __m68k_end(PC)
}

/** an entry block, the 68000's sequence on the 8-bit bus.  Reset: the
   16 internal clocks, SSP and PC as eight byte reads and the refill as
   four, 64(12/0) [UM 7-15].  An interrupt or an exception the runtime
   raises: the 68000's 6 internal clocks, the frame and the vector through
   the bus, the interrupt acknowledge as 18 clocks (one byte cycle on
   either bus, the autovectored answer of m68000.sail) [unverified] and
   the refill as four byte reads with 2 idle clocks: the entry is the
   68000's plus 28 [unverified], as 72(9/6) [UM 7-15] is 28 more than
   44(5/3) [UM 8-14] */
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
    __m68k_cycles(16)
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
    __m68k_cycles(18)
  };
  __m68k_end(PC)
}
