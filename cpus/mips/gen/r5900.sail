/* R5900 (the Emotion Engine core of the PlayStation 2) overlay for the
 * sail-cheri-mips MIPS model.
 *
 * Copyright (c) relift contributors, MIT. Behavior references: the EE Core
 * Instruction Set Manual; results not in the manual are the hand-worked
 * known answers of cpus/mips/tests/r5900.rs.
 *
 * It keeps the MIPS III clauses the R5900 has, plus MOVN and MOVZ (MIPS
 * IV), and gives them the R5900 rules: no 64-bit multiply or divide, no
 * LL/SC, no DMFC0/DMTC0, the three-operand MULT and MULTU (LO also goes
 * to rd), the divide-by-zero results of DIV and DIVU, and PREF. The
 * general registers are 128 bits: every instruction here reads and writes
 * their low 64 bits through rGPR and wGPR (the lifter keeps bits 127..64).
 * The MMI, the second multiply/divide pipeline and SA are r5900-mmi.sail.
 *
 * Loaded after the model like vr4300.sail: every `function` here replaces
 * the model's function of that name, a `function clause` goes before the
 * model's clauses of its function, and the `$relift` lines remove decode
 * clauses that are not R5900.
 */

$relift profile r5900

/* ---- not R5900 (MIPS32/64 R2, BERI and CHERI additions). MADD, MADDU,
   MUL, MSUB and MSUBU share the SPECIAL2 opcode with the MMI, whose own
   MADD and MADDU (with rd) are in r5900-mmi.sail. */
$relift drop_clause decode Some(MUL(
$relift drop_clause decode Some(MADD(
$relift drop_clause decode Some(MADDU(
$relift drop_clause decode Some(MSUB(
$relift drop_clause decode Some(MSUBU(
$relift drop_clause decode Some(WAIT(
$relift drop_clause decode Some(RDHWR(
$relift drop_clause decode Some(HCF(

/* ---- MIPS III the R5900 lacks: 64-bit multiply and divide, LL, LLD, SC,
   SCD, DMFC0 and DMTC0 */
$relift drop_clause decode Some(DMULT(
$relift drop_clause decode Some(DMULTU(
$relift drop_clause decode Some(DDIV(
$relift drop_clause decode Some(DDIVU(
$relift drop_clause decode true, base, rt, offset))
$relift drop_clause decode sel, true))

/* ---- MULT and MULTU take rd on the R5900 (replaced below) */
$relift drop_clause decode Some(MULT(
$relift drop_clause decode Some(MULTU(

val mips_run : option(ast) -> unit
function mips_run(x) = match x {
  Some(a) => execute(a),
  None() => SignalException(ResI)
}

/* ---- cut functions (the lifter's St and the runtime) */
val MIPS_Branch : bits(64) -> unit

function execute_branch(pc) = MIPS_Branch(pc)

/* natural alignment (BERI relaxes it) */
function isAddressAligned (addr, wordType) = match wordType {
  B => true,
  H => addr[0] == bitzero,
  W => addr[1 .. 0] == 0b00,
  D => addr[2 .. 0] == 0b000
}

/* 32-bit operations read the low word of any 64-bit value */
function NotWordVal (word) = false

enum Exception = {
   Interrupt, TLBMod, TLBL, TLBS, AdEL, AdES, Sys, Bp, ResI, CpU, Ov, Tr, C2E, C2Trap,
   XTLBRefillL, XTLBRefillS, XTLBInvL, XTLBInvS, MCheck, FPE
}

/* ---- MULT and MULTU: 32 x 32 to 64 bits into HI and LO, each half
   sign-extended, and LO also to rd (rd = 0 is the plain MIPS form) */
union clause ast = MULT_R5900 : (regno, regno, regno, bool)
function clause decode (0b000000 @ rs : regno @ rt : regno @ rd : regno @ 0b00000 @ 0b011000) = Some(MULT_R5900(rs, rt, rd, true))
function clause decode (0b000000 @ rs : regno @ rt : regno @ rd : regno @ 0b00000 @ 0b011001) = Some(MULT_R5900(rs, rt, rd, false))
/* coverage: ps2/modes ee.cpu.int */
function clause execute (MULT_R5900(rs, rt, rd, sgn)) = {
  let a = rGPR(rs)[31 .. 0];
  let b = rGPR(rt)[31 .. 0];
  let p : bits(64) = if sgn then a *_s b else a *_u b;
  LO = sign_extend(p[31 .. 0]);
  HI = sign_extend(p[63 .. 32]);
  wGPR(rd) = sign_extend(p[31 .. 0])
}

/* DIV and DIVU on the low words, with the results for a zero divisor and
   for 0x80000000 / -1 */
function clause execute (DIV(rs, rt)) = {
  let a = rGPR(rs);
  let n = signed(a[31 .. 0]);
  let d = signed(rGPR(rt)[31 .. 0]);
  if d == 0 then {
    LO = if n < 0 then 0x0000000000000001 else 0xFFFFFFFFFFFFFFFF;
    HI = sign_extend(a[31 .. 0])
  } else {
    LO = sign_extend(get_slice_int(32, quot_round_zero(n, d), 0));
    HI = sign_extend(get_slice_int(32, rem_round_zero(n, d), 0))
  }
}
function clause execute (DIVU(rs, rt)) = {
  let a = rGPR(rs);
  let n = unsigned(a[31 .. 0]);
  let d = unsigned(rGPR(rt)[31 .. 0]);
  if d == 0 then {
    LO = 0xFFFFFFFFFFFFFFFF;
    HI = sign_extend(a[31 .. 0])
  } else {
    LO = sign_extend(get_slice_int(32, quot_round_zero(n, d), 0));
    HI = sign_extend(get_slice_int(32, rem_round_zero(n, d), 0))
  }
}

/* PREF: a hint; the lifter keeps no caches */
union clause ast = PREF : (regno, regno, bits(16))
function clause decode (0b110011 @ base : regno @ hint : regno @ imm : imm16) = Some(PREF(base, hint, imm))
function clause execute (PREF(base, hint, imm)) = ()
