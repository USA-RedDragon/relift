/* The R5900's COP0 (the EE core's system control coprocessor): a Sail
 * model of our own, loaded after gen/r5900.sail.
 *
 * Copyright (c) relift contributors, MIT. Written from the EE Core User's
 * Manual (chapter 5, "System Control Coprocessor") and the EE Core
 * Instruction Set Manual.
 *
 * - MFC0 and MTC0 take the 11 low bits as the EE's register selector
 *   (MFBPC and the other debug moves are register 24, MFPS, MFPC and their
 *   writes register 25). Status, Cause, EPC, BadVAddr and ErrorEPC are
 *   the lifter's slots; every other register (the TLB's, Count, Compare,
 *   Config, PRId, the debug and performance counters) is the runtime's,
 *   through the cut functions EE_Cop0Read and EE_Cop0Write.
 * - A write of Status takes its writable bits (CU, DEV, BEV, CH, EDI, EIE,
 *   IM7, BEM, IM3, IM2, KSU, ERL, EXL, IE); the EE's Cause has no
 *   software-writable bits.
 * - EI and DI set and clear Status.EIE in kernel mode (KSU 0, EXL or ERL)
 *   or with Status.EDI set, and do nothing otherwise.
 * - ERET has no delay slot: it goes to ErrorEPC clearing ERL, or to EPC
 *   clearing EXL.
 * - BC0F, BC0T, BC0FL and BC0TL branch on CPCOND0, which the DMAC drives
 *   (the cut EE_Cpcond0).
 * - A write of Status and EI, DI and ERET call MIPS_Cp0Sync, where the
 *   runtime takes an interrupt that became due.
 */

val EE_Cop0Read : (bits(5), bits(11)) -> bits(32)
val EE_Cop0Write : (bits(5), bits(11), bits(32)) -> unit
val EE_Cpcond0 : unit -> bit
val MIPS_Cp0Sync : unit -> unit
val MIPS_Tlb : bits(2) -> unit
val MIPS_Cache : (bits(5), bits(64)) -> unit

$relift drop_clause decode Some(MFC0(
$relift drop_clause decode Some(MTC0(

/* coverage: ps2/modes cop0.mfc0 */
/* MFC0 and MTC0 */
union clause ast = EE_MF0 : (bool, regno, regno, bits(11))
function clause decode (0b010000 @ 0b00000 @ rt : regno @ rd : regno @ low : bits(11)) = Some(EE_MF0(true, rt, rd, low))
function clause decode (0b010000 @ 0b00100 @ rt : regno @ rd : regno @ low : bits(11)) = Some(EE_MF0(false, rt, rd, low))
function clause execute (EE_MF0(mf, rt, rd, low)) = {
  checkCP0Access();
  if mf then {
    let v : bits(32) = match rd {
      0b01000 => CP0BadVAddr[31 .. 0],
      0b01100 => CP0Status.bits,
      0b01101 => CP0Cause.bits,
      0b01110 => CP0EPC[31 .. 0],
      0b11110 => CP0ErrorEPC[31 .. 0],
      _ => EE_Cop0Read(rd, low)
    };
    wGPR(rt) = sign_extend(v)
  } else {
    let v = rGPR(rt)[31 .. 0];
    match rd {
      0b01000 => CP0BadVAddr = sign_extend(v),
      0b01100 => {
        CP0Status = Mk_StatusReg(v & 0xF0C79C1F);
        MIPS_Cp0Sync()
      },
      0b01101 => (),
      0b01110 => CP0EPC = sign_extend(v),
      0b11110 => CP0ErrorEPC = sign_extend(v),
      _ => EE_Cop0Write(rd, low, v)
    }
  }
}

/* EI and DI */
union clause ast = EE_EI : bool
function clause decode (0b010000 @ 0b1 @ 0b0000000000000000000 @ 0b111000) = Some(EE_EI(true))
function clause decode (0b010000 @ 0b1 @ 0b0000000000000000000 @ 0b111001) = Some(EE_EI(false))
function clause execute (EE_EI(on)) = {
  let st = CP0Status.bits;
  if (st[4 .. 3] == 0b00) | (st[1] == bitone) | (st[2] == bitone) | (st[17] == bitone) then {
    CP0Status = Mk_StatusReg(if on then st | 0x00010000 else st & 0xFFFEFFFF);
    MIPS_Cp0Sync()
  }
}

/* ERET: no delay slot */
function clause execute (ERET()) = {
  checkCP0Access();
  let st = CP0Status.bits;
  if st[2] == bitone then {
    CP0Status = Mk_StatusReg(st & 0xFFFFFFFB);
    NextPC = CP0ErrorEPC
  } else {
    CP0Status = Mk_StatusReg(st & 0xFFFFFFFD);
    NextPC = CP0EPC
  };
  MIPS_Cp0Sync()
}

/* BC0F, BC0T, BC0FL, BC0TL */
union clause ast = EE_BC0 : (bit, bool, imm16)
function clause decode (0b010000 @ 0b01000 @ 0b00000 @ imm : imm16) = Some(EE_BC0(bitzero, false, imm))
function clause decode (0b010000 @ 0b01000 @ 0b00001 @ imm : imm16) = Some(EE_BC0(bitone, false, imm))
function clause decode (0b010000 @ 0b01000 @ 0b00010 @ imm : imm16) = Some(EE_BC0(bitzero, true, imm))
function clause decode (0b010000 @ 0b01000 @ 0b00011 @ imm : imm16) = Some(EE_BC0(bitone, true, imm))
function clause execute (EE_BC0(tf, likely, imm)) = {
  checkCP0Access();
  let offset : bits(64) = sign_extend(imm @ 0b00) + 4;
  if EE_Cpcond0() == tf then {
    execute_branch(PC + offset)
  } else if likely then {
    NextPC = PC + 8
  };
  NextInBranchDelay = 0b1
}

/* the TLB is the runtime's (the kernel's fixed map) */
function clause execute (TLBR()) = { checkCP0Access(); MIPS_Tlb(0b00) }
function clause execute (TLBWI()) = { checkCP0Access(); MIPS_Tlb(0b01) }
function clause execute (TLBWR()) = { checkCP0Access(); MIPS_Tlb(0b10) }
function clause execute (TLBP()) = { checkCP0Access(); MIPS_Tlb(0b11) }

/* CACHE: the runtime keeps no caches; the operation and address go to it */
function clause execute (CACHE(base, op, imm)) = {
  checkCP0Access();
  MIPS_Cache(op, rGPR(base) + sign_extend(imm))
}
