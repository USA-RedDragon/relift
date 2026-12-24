/** Allegrex (the PSP CPU) integer overlay for the sail-cheri-mips MIPS model.
 *
 * Copyright (c) relift contributors, MIT. Facts only, from two public
 * sources that agree: the instruction table of pspdev's binutils fork
 * (branch allegrex-v2.44, opcodes/mips-opc.c, the entries that name the
 * Allegrex in their ISA column or leave it out of their exclusions) and
 * the PSP developer wiki's Allegrex page with the "yet another
 * PlayStationPortable Documentation" CPU chapter (HALT, MFIC and MTIC).
 *
 * It keeps the MIPS I and II integer clauses, the likely branches, LL and
 * SC, MOVN and MOVZ, and gives them the Allegrex rules: 32-bit registers,
 * little-endian memory, no load delay slot, no 64-bit operations, no trap
 * instructions (the table excludes TGE, TEQ and their immediate forms),
 * no TLB, no EI and DI (MFIC and MTIC instead), no 3-operand MUL.
 *
 * Added encodings, all as the binutils table gives them:
 *   SPECIAL funct 0x16 CLZ, 0x17 CLO, 0x1C MADD, 0x1D MADDU, 0x2C MAX,
 *   0x2D MIN, 0x2E MSUB, 0x2F MSUBU (they sit where MIPS III has the
 *   64-bit operations);
 *   SRL with rs = 1 ROTR, SRLV with sa = 1 ROTRV;
 *   SPECIAL3 funct 0 EXT, funct 4 INS, funct 0x20 (BSHFL) with sa 2 WSBH,
 *   3 WSBW, 0x10 SEB, 0x14 BITREV, 0x18 SEH;
 *   SPECIAL2 0x70000000 HALT, funct 0x24 MFIC, funct 0x26 MTIC.
 *
 * COP1 (FPU) is allegrex-fpu.sail, loaded after this file. COP2 (VFPU) is
 * a later stage: its words have no clause and decode as reserved, which
 * the lifter reports as not yet.
 *
 * Loaded after the model like r3000a.sail: every `function` here replaces
 * the model's function of that name, a `function clause` goes before the
 * model's clauses of its function, and the `$relift` lines edit the model
 * in place or remove decode clauses the Allegrex does not have.
 */

$relift profile allegrex

/** ---- not Allegrex: MIPS32/64 R2 clauses the Allegrex encodes differently
   or lacks, and the BERI and CHERI additions */
$relift drop_clause decode Some(MUL(
$relift drop_clause decode Some(MADD(
$relift drop_clause decode Some(MADDU(
$relift drop_clause decode Some(MSUB(
$relift drop_clause decode Some(MSUBU(
$relift drop_clause decode Some(WAIT(
$relift drop_clause decode Some(RDHWR(
$relift drop_clause decode Some(HCF(
$relift drop_clause decode Some(PREF(

/** ---- not Allegrex: 64-bit operations */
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
$relift drop_clause decode Some(Load(W, false, false
$relift drop_clause decode Some(Load(D,
$relift drop_clause decode Some(Store(D,
$relift drop_clause decode Some(LDL(
$relift drop_clause decode Some(LDR(
$relift drop_clause decode Some(SDL(
$relift drop_clause decode Some(SDR(

/** ---- not Allegrex: traps, the TLB, ERET; SYSCALL, MFC0 and MTC0 are
   replaced below */
$relift drop_clause decode Some(TRAPREG(
$relift drop_clause decode Some(TRAPIMM(
$relift drop_clause decode Some(TLBWI(
$relift drop_clause decode Some(TLBWR(
$relift drop_clause decode Some(TLBR(
$relift drop_clause decode Some(TLBP(
$relift drop_clause decode Some(ERET(
$relift drop_clause decode Some(SYSCALL(
$relift drop_clause decode Some(MFC0(
$relift drop_clause decode Some(MTC0(

/** ---- SC stores whenever LLbit is set: the address is not compared, and
   SC leaves LLbit as it is; only LL sets it and an exception (SYSCALL or
   an interrupt) clears it.
   fact: hardware results recorded by pspautotests cpu/lsu/llsc */
$relift patch execute CP0LLBit[0] & (CP0LLAddr == pAddr) ==> CP0LLBit[0]

val mips_run : option(ast) -> unit
function mips_run(x) = match x {
  Some(a) => execute(a),
  None() => SignalException(ResI)
}

/** ---- cut functions (the lifter's St and the runtime) */
val MIPS_Branch : bits(64) -> unit
val MIPS_Cp0Sync : unit -> unit
val MIPS_Cache : (bits(5), bits(64)) -> unit
val MIPS_Syscall : bits(20) -> unit
val MIPS_SysRead : (bits(3), bits(5)) -> bits(32)
val MIPS_SysWrite : (bits(3), bits(5), bits(32)) -> unit

function execute_branch(pc) = MIPS_Branch(pc)

/** natural alignment: the Allegrex raises an address error for any access
   that is not aligned to its size */
function isAddressAligned (addr, wordType) = match wordType {
  B => true,
  H => addr[0] == bitzero,
  W => addr[1 .. 0] == 0b00,
  D => addr[2 .. 0] == 0b000
}

/** the registers are always sign-extended 32-bit values */
function NotWordVal (word) = false

enum Exception = {
   Interrupt, TLBMod, TLBL, TLBS, AdEL, AdES, Sys, Bp, ResI, CpU, Ov, Tr, C2E, C2Trap,
   XTLBRefillL, XTLBRefillS, XTLBInvL, XTLBInvS, MCheck, FPE
}

/** ---- DIV family. A zero divisor leaves the dividend in HI. DIV puts 1
   in LO for a negative dividend and 0xFFFFFFFF otherwise; DIVU puts
   0xFFFF in LO for a dividend up to 0xFFFF and 0xFFFFFFFF above it.
   fact: hardware results recorded by pspautotests cpu/cpu_alu/cpu_div */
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
    LO = if n <= 65535 then 0x000000000000FFFF else 0xFFFFFFFFFFFFFFFF;
    HI = sign_extend(a[31 .. 0])
  } else {
    LO = sign_extend(get_slice_int(32, quot_round_zero(n, d), 0));
    HI = sign_extend(get_slice_int(32, rem_round_zero(n, d), 0))
  }
}

/** ---- LWL, LWR, SWL and SWR on little-endian memory */
function clause execute(LWL(base, rt, offset)) = {
  let (vAddr, size) = addrWrapperUnaligned(sign_extend(offset) + rGPR(base), LoadData, WR);
  let pAddr = (TLBTranslate(vAddr, LoadData)) in {
    reg_val = rGPR(rt);
    result : bits(32) = match size {
      1 => MEMr_wrapper(pAddr, 1) @ reg_val[23 .. 0],
      2 => MEMr_wrapper(pAddr, 2) @ reg_val[15 .. 0],
      3 => MEMr_wrapper(pAddr, 3) @ reg_val[7 .. 0],
      _ => MEMr_wrapper(pAddr, 4)
    };
    wGPR(rt) = sign_extend(result)
  }
}
function clause execute(LWR(base, rt, offset)) = {
  let (vAddr, size) = addrWrapperUnaligned(sign_extend(offset) + rGPR(base), LoadData, WL);
  let pAddr = (TLBTranslate(vAddr, LoadData)) in {
    reg_val = rGPR(rt);
    result : bits(32) = match size {
      1 => reg_val[31 .. 8] @ MEMr_wrapper(pAddr, 1),
      2 => reg_val[31 .. 16] @ MEMr_wrapper(pAddr, 2),
      3 => reg_val[31 .. 24] @ MEMr_wrapper(pAddr, 3),
      _ => MEMr_wrapper(pAddr, 4)
    };
    wGPR(rt) = sign_extend(result)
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

/** ---- SYNC: a barrier; CACHE: the runtime keeps no caches, so the
   operation and address go to it */
function clause execute (SYNC()) = ()
function clause execute (CACHE(base, op, imm)) = {
  checkCP0Access();
  MIPS_Cache(op, rGPR(base) + sign_extend(imm))
}

/** ---- SYSCALL: the 20-bit code is the HLE call index the PSP kernel
   resolves; the runtime sees it through the cut and the call returns to
   the next instruction */
union clause ast = AL_SYSCALL : bits(20)
function clause decode (0b000000 @ code : bits(20) @ 0b001100) = Some(AL_SYSCALL(code))
function clause execute (AL_SYSCALL(code)) = {
  CP0LLBit = 0b0;
  MIPS_Syscall(code)
}

/** ---- COP0: Status, Cause, EPC and BadVAddr are slots; every other
   register is the runtime's (the PSP has no TLB, so those are the
   firmware's control registers). The selector field is ignored. */
union clause ast = AL_MFC0 : (regno, regno)
function clause decode (0b010000 @ 0b00000 @ rt : regno @ rd : regno @ _low : bits(11)) = Some(AL_MFC0(rt, rd))
function clause execute (AL_MFC0(rt, rd)) = {
  checkCP0Access();
  let v : bits(32) = match rd {
    0b01000 => CP0BadVAddr[31 .. 0],
    0b01100 => CP0Status.bits,
    0b01101 => CP0Cause.bits,
    0b01110 => CP0EPC[31 .. 0],
    _ => MIPS_SysRead(0b000, rd)
  };
  wGPR(rt) = sign_extend(v)
}

union clause ast = AL_MTC0 : (regno, regno)
function clause decode (0b010000 @ 0b00100 @ rt : regno @ rd : regno @ _low : bits(11)) = Some(AL_MTC0(rt, rd))
function clause execute (AL_MTC0(rt, rd)) = {
  checkCP0Access();
  let v = rGPR(rt)[31 .. 0];
  match rd {
    0b01000 => (),
    0b01100 => {
      CP0Status = Mk_StatusReg(v);
      MIPS_Cp0Sync()
    },
    0b01101 => {
      CP0Cause = Mk_CauseReg((CP0Cause.bits & 0xFFFFFCFF) | (v & 0x00000300));
      MIPS_Cp0Sync()
    },
    0b01110 => CP0EPC = sign_extend(v),
    _ => MIPS_SysWrite(0b000, rd, v)
  }
}

/** ---- HALT, MFIC and MTIC: the interrupt controller state is the
   runtime's; HALT waits for an interrupt */
union clause ast = AL_HALT : unit
function clause decode (0b011100 @ 0b00000 @ 0b00000 @ 0b00000 @ 0b00000 @ 0b000000) = Some(AL_HALT())
function clause execute (AL_HALT()) = {
  checkCP0Access();
  MIPS_SysWrite(0b010, 0b00000, 0x00000000)
}

union clause ast = AL_MFIC : (regno, regno)
function clause decode (0b011100 @ 0b00000 @ rt : regno @ rd : regno @ 0b00000 @ 0b100100) = Some(AL_MFIC(rt, rd))
function clause execute (AL_MFIC(rt, rd)) = {
  checkCP0Access();
  wGPR(rt) = sign_extend(MIPS_SysRead(0b001, rd))
}

union clause ast = AL_MTIC : (regno, regno)
function clause decode (0b011100 @ 0b00000 @ rt : regno @ rd : regno @ 0b00000 @ 0b100110) = Some(AL_MTIC(rt, rd))
function clause execute (AL_MTIC(rt, rd)) = {
  checkCP0Access();
  MIPS_SysWrite(0b001, rd, rGPR(rt)[31 .. 0])
}

/** ---- CLZ and CLO */
union clause ast = AL_CLZ : (regno, regno)
function clause decode (0b000000 @ rs : regno @ 0b00000 @ rd : regno @ 0b00000 @ 0b010110) = Some(AL_CLZ(rs, rd))
function clause execute (AL_CLZ(rs, rd)) = {
  let x = rGPR(rs)[31 .. 0];
  wGPR(rd) = sign_extend(to_bits(32, count_leading_zeros(x)))
}

union clause ast = AL_CLO : (regno, regno)
function clause decode (0b000000 @ rs : regno @ 0b00000 @ rd : regno @ 0b00000 @ 0b010111) = Some(AL_CLO(rs, rd))
function clause execute (AL_CLO(rs, rd)) = {
  let x = rGPR(rs)[31 .. 0];
  wGPR(rd) = sign_extend(to_bits(32, count_leading_zeros(~(x))))
}

/** ---- MAX and MIN: signed */
union clause ast = AL_MAX : (regno, regno, regno)
function clause decode (0b000000 @ rs : regno @ rt : regno @ rd : regno @ 0b00000 @ 0b101100) = Some(AL_MAX(rs, rt, rd))
function clause execute (AL_MAX(rs, rt, rd)) = {
  let a = rGPR(rs)[31 .. 0];
  let b = rGPR(rt)[31 .. 0];
  wGPR(rd) = sign_extend(if a <_s b then b else a)
}

union clause ast = AL_MIN : (regno, regno, regno)
function clause decode (0b000000 @ rs : regno @ rt : regno @ rd : regno @ 0b00000 @ 0b101101) = Some(AL_MIN(rs, rt, rd))
function clause execute (AL_MIN(rs, rt, rd)) = {
  let a = rGPR(rs)[31 .. 0];
  let b = rGPR(rt)[31 .. 0];
  wGPR(rd) = sign_extend(if a <_s b then a else b)
}

/** ---- MADD, MADDU, MSUB and MSUBU: HI:LO plus or minus a 32 x 32
   product, wrapping at 64 bits */
union clause ast = AL_MADD : (regno, regno)
function clause decode (0b000000 @ rs : regno @ rt : regno @ 0b00000 @ 0b00000 @ 0b011100) = Some(AL_MADD(rs, rt))
function clause execute (AL_MADD(rs, rt)) = {
  let p : bits(64) = rGPR(rs)[31 .. 0] *_s rGPR(rt)[31 .. 0];
  let t : bits(64) = (HI[31 .. 0] @ LO[31 .. 0]) + p;
  HI = sign_extend(t[63 .. 32]);
  LO = sign_extend(t[31 .. 0])
}

union clause ast = AL_MADDU : (regno, regno)
function clause decode (0b000000 @ rs : regno @ rt : regno @ 0b00000 @ 0b00000 @ 0b011101) = Some(AL_MADDU(rs, rt))
function clause execute (AL_MADDU(rs, rt)) = {
  let p : bits(64) = rGPR(rs)[31 .. 0] *_u rGPR(rt)[31 .. 0];
  let t : bits(64) = (HI[31 .. 0] @ LO[31 .. 0]) + p;
  HI = sign_extend(t[63 .. 32]);
  LO = sign_extend(t[31 .. 0])
}

union clause ast = AL_MSUB : (regno, regno)
function clause decode (0b000000 @ rs : regno @ rt : regno @ 0b00000 @ 0b00000 @ 0b101110) = Some(AL_MSUB(rs, rt))
function clause execute (AL_MSUB(rs, rt)) = {
  let p : bits(64) = rGPR(rs)[31 .. 0] *_s rGPR(rt)[31 .. 0];
  let t : bits(64) = (HI[31 .. 0] @ LO[31 .. 0]) - p;
  HI = sign_extend(t[63 .. 32]);
  LO = sign_extend(t[31 .. 0])
}

union clause ast = AL_MSUBU : (regno, regno)
function clause decode (0b000000 @ rs : regno @ rt : regno @ 0b00000 @ 0b00000 @ 0b101111) = Some(AL_MSUBU(rs, rt))
function clause execute (AL_MSUBU(rs, rt)) = {
  let p : bits(64) = rGPR(rs)[31 .. 0] *_u rGPR(rt)[31 .. 0];
  let t : bits(64) = (HI[31 .. 0] @ LO[31 .. 0]) - p;
  HI = sign_extend(t[63 .. 32]);
  LO = sign_extend(t[31 .. 0])
}

/** ---- ROTR and ROTRV */
union clause ast = AL_ROTR : (regno, regno, regno)
function clause decode (0b000000 @ 0b00001 @ rt : regno @ rd : regno @ sa : regno @ 0b000010) = Some(AL_ROTR(rt, rd, sa))
function clause execute (AL_ROTR(rt, rd, sa)) = {
  let x = rGPR(rt)[31 .. 0];
  let n = unsigned(sa);
  wGPR(rd) = sign_extend((x >> n) | (x << (32 - n)))
}

union clause ast = AL_ROTRV : (regno, regno, regno)
function clause decode (0b000000 @ rs : regno @ rt : regno @ rd : regno @ 0b00001 @ 0b000110) = Some(AL_ROTRV(rs, rt, rd))
function clause execute (AL_ROTRV(rs, rt, rd)) = {
  let x = rGPR(rt)[31 .. 0];
  let n = unsigned(rGPR(rs)[4 .. 0]);
  wGPR(rd) = sign_extend((x >> n) | (x << (32 - n)))
}

/** ---- SEB, SEH, WSBH, WSBW and BITREV (SPECIAL3 BSHFL) */
union clause ast = AL_SEB : (regno, regno)
function clause decode (0b011111 @ 0b00000 @ rt : regno @ rd : regno @ 0b10000 @ 0b100000) = Some(AL_SEB(rt, rd))
function clause execute (AL_SEB(rt, rd)) = wGPR(rd) = sign_extend(rGPR(rt)[7 .. 0])

union clause ast = AL_SEH : (regno, regno)
function clause decode (0b011111 @ 0b00000 @ rt : regno @ rd : regno @ 0b11000 @ 0b100000) = Some(AL_SEH(rt, rd))
function clause execute (AL_SEH(rt, rd)) = wGPR(rd) = sign_extend(rGPR(rt)[15 .. 0])

union clause ast = AL_WSBH : (regno, regno)
function clause decode (0b011111 @ 0b00000 @ rt : regno @ rd : regno @ 0b00010 @ 0b100000) = Some(AL_WSBH(rt, rd))
function clause execute (AL_WSBH(rt, rd)) = {
  let x = rGPR(rt)[31 .. 0];
  wGPR(rd) = sign_extend(x[23 .. 16] @ x[31 .. 24] @ x[7 .. 0] @ x[15 .. 8])
}

union clause ast = AL_WSBW : (regno, regno)
function clause decode (0b011111 @ 0b00000 @ rt : regno @ rd : regno @ 0b00011 @ 0b100000) = Some(AL_WSBW(rt, rd))
function clause execute (AL_WSBW(rt, rd)) = {
  let x = rGPR(rt)[31 .. 0];
  wGPR(rd) = sign_extend(x[7 .. 0] @ x[15 .. 8] @ x[23 .. 16] @ x[31 .. 24])
}

union clause ast = AL_BITREV : (regno, regno)
function clause decode (0b011111 @ 0b00000 @ rt : regno @ rd : regno @ 0b10100 @ 0b100000) = Some(AL_BITREV(rt, rd))
function clause execute (AL_BITREV(rt, rd)) = {
  let x = rGPR(rt)[31 .. 0];
  var r : bits(32) = sail_zeros(32);
  foreach (i from 0 to 31) {
    r[31 - i .. 31 - i] = x[i .. i]
  };
  wGPR(rd) = sign_extend(r)
}

/** ---- EXT and INS: with the field's last bit past bit 31 EXT reads zeros
   above it, and INS with msb below lsb leaves rt unchanged */
union clause ast = AL_EXT : (regno, regno, regno, regno)
function clause decode (0b011111 @ rs : regno @ rt : regno @ msbd : regno @ lsb : regno @ 0b000000) = Some(AL_EXT(rs, rt, msbd, lsb))
function clause execute (AL_EXT(rs, rt, msbd, lsb)) = {
  let x = rGPR(rs)[31 .. 0];
  let m : bits(32) = 0xFFFFFFFF >> (31 - unsigned(msbd));
  wGPR(rt) = sign_extend((x >> unsigned(lsb)) & m)
}

union clause ast = AL_INS : (regno, regno, regno, regno)
function clause decode (0b011111 @ rs : regno @ rt : regno @ msb : regno @ lsb : regno @ 0b000100) = Some(AL_INS(rs, rt, msb, lsb))
function clause execute (AL_INS(rs, rt, msb, lsb)) = {
  let x = rGPR(rs)[31 .. 0];
  let y = rGPR(rt)[31 .. 0];
  let m : bits(32) = (0xFFFFFFFF >> (31 - unsigned(msb))) & (0xFFFFFFFF << unsigned(lsb));
  wGPR(rt) = sign_extend((y & ~(m)) | ((x << unsigned(lsb)) & m))
}
