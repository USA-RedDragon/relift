/* R3000A (the PlayStation CPU) overlay for the sail-cheri-mips MIPS model.
 *
 * Copyright (c) relift contributors, MIT. Behavior references: the LSI
 * LR33300 and R3000 manuals and psx-spx.
 *
 * It keeps the MIPS I decode clauses and gives them the R3000A rules:
 * 32-bit registers, little-endian memory, the load delay slot (loads write
 * through the cut `wGPR_load`, LWL and LWR read through `rGPR_merge`),
 * the R3000A COP0 with RFE, and COP2 (the GTE, gte.sail).
 *
 * Loaded after the model like vr4300.sail: every `function` here replaces
 * the model's function of that name, a `function clause` goes before the
 * model's clauses of its function, and the `$relift` lines edit the model
 * in place or remove decode clauses that are not MIPS I.
 */

$relift profile r3000a

/* ---- not MIPS I (MIPS32/64 R2, BERI and CHERI additions) */
$relift drop_clause decode Some(MUL(
$relift drop_clause decode Some(MADD(
$relift drop_clause decode Some(MADDU(
$relift drop_clause decode Some(MSUB(
$relift drop_clause decode Some(MSUBU(
$relift drop_clause decode Some(MOVN(
$relift drop_clause decode Some(MOVZ(
$relift drop_clause decode Some(WAIT(
$relift drop_clause decode Some(RDHWR(
$relift drop_clause decode Some(HCF(
$relift drop_clause decode Some(PREF(

/* ---- not MIPS I (MIPS II and III) */
$relift drop_clause decode Some(DADDIU(
$relift drop_clause decode Some(DADDU(
$relift drop_clause decode Some(DADDI(
$relift drop_clause decode Some(DADD(
$relift drop_clause decode Some(DSUBU(
$relift drop_clause decode Some(DSUB(
$relift drop_clause decode Some(DSLL(
$relift drop_clause decode Some(DSLL32(
$relift drop_clause decode Some(DSLLV(
$relift drop_clause decode Some(DSRA(
$relift drop_clause decode Some(DSRA32(
$relift drop_clause decode Some(DSRAV(
$relift drop_clause decode Some(DSRL(
$relift drop_clause decode Some(DSRL32(
$relift drop_clause decode Some(DSRLV(
$relift drop_clause decode Some(DMULT(
$relift drop_clause decode Some(DMULTU(
$relift drop_clause decode Some(DDIV(
$relift drop_clause decode Some(DDIVU(
$relift drop_clause decode Some(BEQ(rs, rt, imm, false, true))
$relift drop_clause decode Some(BEQ(rs, rt, imm, true , true))
$relift drop_clause decode Some(BCMPZ(rs, imm, LT, false, true))
$relift drop_clause decode Some(BCMPZ(rs, imm, LT, true, true))
$relift drop_clause decode Some(BCMPZ(rs, imm, GE, false, true))
$relift drop_clause decode Some(BCMPZ(rs, imm, GE, true, true))
$relift drop_clause decode Some(BCMPZ(rs, imm, GT, false, true))
$relift drop_clause decode Some(BCMPZ(rs, imm, LE, false, true))
$relift drop_clause decode Some(TRAPREG(
$relift drop_clause decode Some(TRAPIMM(
$relift drop_clause decode Some(Load(W, false, false
$relift drop_clause decode Some(Load(D,
$relift drop_clause decode true, base, rt, offset))
$relift drop_clause decode Some(Store(D,
$relift drop_clause decode Some(LDL(
$relift drop_clause decode Some(LDR(
$relift drop_clause decode Some(SDL(
$relift drop_clause decode Some(SDR(
$relift drop_clause decode Some(CACHE(
$relift drop_clause decode Some(SYNC(
$relift drop_clause decode sel, true))
$relift drop_clause decode Some(ERET(

/* ---- no TLB on the console: the TLB instructions are reserved */
$relift drop_clause decode Some(TLBWI(
$relift drop_clause decode Some(TLBWR(
$relift drop_clause decode Some(TLBR(
$relift drop_clause decode Some(TLBP(

val mips_run : option(ast) -> unit
function mips_run(x) = match x {
  Some(a) => execute(a),
  None() => SignalException(ResI)
}

/* ---- cut functions (the lifter's St and the runtime) */
val MIPS_Branch : bits(64) -> unit
val MIPS_Cp0Sync : unit -> unit
val MIPS_Cop2Usable : unit -> unit
val rGPR_merge : bits(5) -> bits(64)
val wGPR_load : (bits(5), bits(64)) -> unit

function execute_branch(pc) = MIPS_Branch(pc)

/* a load's value reaches its register one instruction late */
$relift patch execute wGPR(rt) = memResult ==> wGPR_load(rt, memResult)

/* natural alignment: the R3000A raises an address error for any access that is not aligned to its size (the model's BERI rule allows some) */
function isAddressAligned (addr, wordType) = match wordType {
  B => true,
  H => addr[0] == bitzero,
  W => addr[1 .. 0] == 0b00,
  D => addr[2 .. 0] == 0b000
}

/* the registers are always sign-extended 32-bit values */
function NotWordVal (word) = false

enum Exception = {
   Interrupt, TLBMod, TLBL, TLBS, AdEL, AdES, Sys, Bp, ResI, CpU, Ov, Tr, C2E, C2Trap,
   XTLBRefillL, XTLBRefillS, XTLBInvL, XTLBInvS, MCheck, FPE
}

/* DIV family: results for a zero divisor (psx-spx) */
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

/* ---- LWL, LWR, SWL and SWR on little-endian memory: the model's helper
   for the opposite side gives the bytes the access touches */
function clause execute(LWL(base, rt, offset)) = {
  let (vAddr, size) = addrWrapperUnaligned(sign_extend(offset) + rGPR(base), LoadData, WR);
  let pAddr = (TLBTranslate(vAddr, LoadData)) in {
    reg_val = rGPR_merge(rt);
    result : bits(32) = match size {
      1 => MEMr_wrapper(pAddr, 1) @ reg_val[23 .. 0],
      2 => MEMr_wrapper(pAddr, 2) @ reg_val[15 .. 0],
      3 => MEMr_wrapper(pAddr, 3) @ reg_val[7 .. 0],
      _ => MEMr_wrapper(pAddr, 4)
    };
    wGPR_load(rt, sign_extend(result))
  }
}
function clause execute(LWR(base, rt, offset)) = {
  let (vAddr, size) = addrWrapperUnaligned(sign_extend(offset) + rGPR(base), LoadData, WL);
  let pAddr = (TLBTranslate(vAddr, LoadData)) in {
    reg_val = rGPR_merge(rt);
    result : bits(32) = match size {
      1 => reg_val[31 .. 8] @ MEMr_wrapper(pAddr, 1),
      2 => reg_val[31 .. 16] @ MEMr_wrapper(pAddr, 2),
      3 => reg_val[31 .. 24] @ MEMr_wrapper(pAddr, 3),
      _ => MEMr_wrapper(pAddr, 4)
    };
    wGPR_load(rt, sign_extend(result))
  }
}
function clause execute(SWL(base, rt, offset)) = {
  let (vAddr, size) = addrWrapperUnaligned(sign_extend(offset) + rGPR(base), StoreData, WR);
  let pAddr = TLBTranslate(vAddr, StoreData) in {
    reg_val = rGPR(rt);
    match size {
      1 => (MEMw_wrapper(pAddr, 1) = reg_val[31 .. 24]),
      2 => (MEMw_wrapper(pAddr, 2) = reg_val[31 .. 16]),
      3 => (MEMw_wrapper(pAddr, 3) = reg_val[31 .. 8]),
      _ => (MEMw_wrapper(pAddr, 4) = reg_val[31 .. 0])
    }
  }
}
function clause execute(SWR(base, rt, offset)) = {
  let (vAddr, size) = addrWrapperUnaligned(sign_extend(offset) + rGPR(base), StoreData, WL);
  let pAddr = TLBTranslate(vAddr, StoreData) in {
    reg_val = rGPR(rt);
    match size {
      1 => (MEMw_wrapper(pAddr, 1) = reg_val[7 .. 0]),
      2 => (MEMw_wrapper(pAddr, 2) = reg_val[15 .. 0]),
      3 => (MEMw_wrapper(pAddr, 3) = reg_val[23 .. 0]),
      _ => (MEMw_wrapper(pAddr, 4) = reg_val[31 .. 0])
    }
  }
}

/* ---- COP0 of the R3000A: no TLB; SR, CAUSE, EPC, BadVAddr, PRID and the
   breakpoint registers. Reads of the other numbers give 0. The breakpoint
   registers hold their values; the breakpoints themselves do not fire. */
register BPC : bits(32)
register BDA : bits(32)
register JUMPDEST : bits(32)
register DCIC : bits(32)
register BDAM : bits(32)
register BPCM : bits(32)

val cp0_read : bits(5) -> bits(32)
function cp0_read (rd) = match rd {
  // coverage: ps1/modes cop0.r3
  0b00011 => BPC,
  // coverage: ps1/modes cop0.r5
  0b00101 => BDA,
  // coverage: ps1/modes cop0.r6
  0b00110 => JUMPDEST,
  // coverage: ps1/modes cop0.r7
  0b00111 => DCIC,
  // coverage: ps1/modes cop0.r8
  0b01000 => CP0BadVAddr[31 .. 0],
  // coverage: ps1/modes cop0.r9
  0b01001 => BDAM,
  // coverage: ps1/modes cop0.r11
  0b01011 => BPCM,
  // coverage: ps1/modes cop0.r12
  0b01100 => CP0Status.bits,
  // coverage: ps1/modes cop0.r13
  0b01101 => CP0Cause.bits,
  // coverage: ps1/modes cop0.r14
  0b01110 => CP0EPC[31 .. 0],
  // coverage: ps1/modes cop0.r15
  0b01111 => 0x00000002,
  _ => 0x00000000
}

val cp0_write : (bits(5), bits(32)) -> unit
function cp0_write (rd, v) = match rd {
  0b00011 => BPC = v,
  0b00101 => BDA = v,
  0b00111 => DCIC = v & 0xFF80F03F,
  0b01001 => BDAM = v,
  0b01011 => BPCM = v,
  0b01100 => {
    CP0Status = Mk_StatusReg((v & 0xF24FFF3F) | (CP0Status.bits & 0x0DB000C0));
    MIPS_Cp0Sync()
  },
  0b01101 => {
    // coverage: ps1/modes cop0.swirq
    CP0Cause = Mk_CauseReg((CP0Cause.bits & 0xFFFFFCFF) | (v & 0x00000300));
    MIPS_Cp0Sync()
  },
  _ => ()
}

function clause execute (MFC0(rt, rd, sel, double)) = {
  checkCP0Access();
  wGPR_load(rt, sign_extend(cp0_read(rd)))
}
function clause execute (MTC0(rt, rd, sel, double)) = {
  checkCP0Access();
  cp0_write(rd, rGPR(rt)[31 .. 0])
}

/* RFE: pop the KU/IE stack */
union clause ast = RFE : unit
function clause decode (0b01000010000000000000000000010000) = Some(RFE())
function clause assembly (RFE()) = "rfe"
// coverage: ps1/modes cop0.rfe
function clause execute (RFE()) = {
  checkCP0Access();
  let sr = CP0Status.bits;
  CP0Status = Mk_StatusReg(sr[31 .. 4] @ sr[5 .. 2]);
  MIPS_Cp0Sync()
}
