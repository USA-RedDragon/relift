/*!
The supervisor-level instructions and state of the 32-bit profiles, as a
GameCube or Wii program or a Power Mac kernel runs them (MSR[PR] = 0),
written by relift from the IBM PowerPC 750CL RISC Microprocessor User's
Manual 1.0 (2007), the IBM PowerPC 740/PowerPC 750 RISC Microprocessor
User's Manual (G3), the MPC7410/MPC7400 RISC Microprocessor User's Manual
Rev. 1 (2002, G4) and the Programming Environments Manual for 32-bit
Implementations of the PowerPC Architecture. Part of relift, MIT licensed.

`Paired` is 1 on Gekko and Broadway. Their 750CL extensions are SPRs the
stock 750 and the 7400 do not have, so without it these are undefined:
IBAT4 to IBAT7 and DBAT4 to DBAT7 (SPRs 560 to 575; both manuals list four
BAT pairs of each kind), WPAR, DMAU and DMAL (921 to 923), HID4 (1011),
and `dcbz_l` (the decoder drops it with the paired singles). `HasVMX` here
(only 32-bit profiles reach this file) means the G4: the 7400's MMCR2
(944), BAMR (951), MSSCR0 (1014) and MSSCR1 (1015) take plain slots 26 to
29 (IBAT4U to IBAT5L, which `SprCheck` leaves to the 750CL), and its user-level UMMCR2 (928)
and UBAMR (935) read them and ignore writes, as UPMC1 to UPMC4 do. The
7410's L2PMCR (1016) is not modelled: the G4 profile reads the 7400's PVR.
`Pvr` is the profile's processor version register (`Profile::pvr`).

The rest is the 750's and serves all four 32-bit profiles: the BATs 0 to
3, SDR1, the segment registers, SPRG0 to SPRG3, SRR0 and SRR1, DAR, DSISR,
EAR, the decrementer and time base writes, HID0 and HID1, IABR, DABR, the
performance monitor, L2CR, ICTC and THRM1 to THRM3 (each in the 750's
register table and the 7400's). The 7400's rfi restores MSR bits 0, 5 to
9 and 16 to 31, which covers MSR[VEC] (bit 6), so one mask serves both.

`Supervisor` is a lift-time value: 1 when the guest runs privileged (the
consoles), 0 for user programs (Linux), where every instruction here is
undefined, as the privileged-instruction program interrupt makes it.

Where the manual leaves room, the behaviour is Dolphin's interpreter's
(facts from its source, GPL-2.0-or-later, never code), each marked
"Dolphin:" below:
- rfi restores MSR bits 0x87C0FFFF from SRR1 (the manual names
  0x87C0FF73 and allows an implementation to restore more), clears
  MSR[13] (POW) and branches to SRR0 with its low two bits clear;
- PVR reads 0x00083214 on Gekko and 0x00087102 on Broadway and ignores
  writes (on every profile); HID1 keeps only bits 0xF8000000 of a write; HID2 keeps its
  DMAQL field (0x0F000000) and takes the rest of 0xF0FF0000; HID0's ICFI
  bit (0x800) reads back 0 and flash-invalidates the instruction cache;
  IABR reads back with bit 0 clear; UPMC1 to UPMC4 read PMC1 to PMC4;
- dcbz_l is illegal when HID2[LCE] is 0 and raises the alignment
  interrupt when HID0[DCE] is 0.

Inferred (no data cache is modelled, as Dolphin's default): dcbi, dcbf
and dcbst touch no memory. On hardware dcbi drops a modified line, so a
program that stores and then invalidates sees the old memory; relift
sees the store (docs: GAPS.md).

What only the runtime knows goes through `SupOp` (the guest layer's hook,
`rl_ppc_sup`): the decrementer, writes of the time base, WPAR's
buffer-not-empty bit and gather pipe reset, the locked-cache DMA of a
DMAL write, and instruction cache invalidation (`icbi`, HID0[ICFI]).
*/

/* SupOp operations (rl_ppc_sup in relift/ppc/abi.h). */
let SUP_DEC_READ : int = 0
let SUP_DEC_WRITE : int = 1
let SUP_TBL_WRITE : int = 2
let SUP_TBU_WRITE : int = 3
let SUP_WPAR_READ : int = 4
let SUP_WPAR_WRITE : int = 5
let SUP_DMA : int = 6
let SUP_ICBI : int = 7
let SUP_ICFI : int = 8

val SupCheck : unit -> unit
function SupCheck() = if Supervisor == 0b0 then throw(Error_Undefined())

/** Whether SPR n is one of the 750CL's own: IBAT4 to IBAT7, DBAT4 to
   DBAT7, WPAR, DMAU, DMAL and HID4. */
val PairedSpr : bits(10) -> bool
function PairedSpr(n) = n[9 .. 4] == 0b100011 | n == 0b1110011001 | n == 0b1110011010
  | n == 0b1110011011 | n == 0b1111110011

/** Whether SPR n is one of the 7400's own: MMCR2, BAMR, MSSCR0, MSSCR1 and
   the user-level UMMCR2 and UBAMR. */
val G4Spr : bits(10) -> bool
function G4Spr(n) = n == 0b1110110000 | n == 0b1110110111 | n == 0b1111110110
  | n == 0b1111110111 | n == 0b1110100000 | n == 0b1110100111

/** SPR n is undefined on this profile. */
val SprCheck : bits(10) -> unit
function SprCheck(n) = {
  if Paired == 0b0 & PairedSpr(n) then throw(Error_Undefined());
  if HasVMX == 0b0 & G4Spr(n) then throw(Error_Undefined())
}

/* The slot of plain supervisor SPR n (its number in SPR order), or -1. */
val SprIndex : bits(10) -> int
function SprIndex(n) = {
  if n == 0b0000011010 then 0 /* srr0 */
  else if n == 0b0000011011 then 1 /* srr1 */
  else if n == 0b0100010000 then 2 /* sprg0 */
  else if n == 0b0100010001 then 3 /* sprg1 */
  else if n == 0b0100010010 then 4 /* sprg2 */
  else if n == 0b0100010011 then 5 /* sprg3 */
  else if n == 0b0000010011 then 6 /* dar */
  else if n == 0b0000010010 then 7 /* dsisr */
  else if n == 0b0000011001 then 8 /* sdr1 */
  else if n == 0b0100011010 then 9 /* ear */
  else if n == 0b1000010000 then 10 /* ibat0u */
  else if n == 0b1000010001 then 11 /* ibat0l */
  else if n == 0b1000010010 then 12 /* ibat1u */
  else if n == 0b1000010011 then 13 /* ibat1l */
  else if n == 0b1000010100 then 14 /* ibat2u */
  else if n == 0b1000010101 then 15 /* ibat2l */
  else if n == 0b1000010110 then 16 /* ibat3u */
  else if n == 0b1000010111 then 17 /* ibat3l */
  else if n == 0b1000011000 then 18 /* dbat0u */
  else if n == 0b1000011001 then 19 /* dbat0l */
  else if n == 0b1000011010 then 20 /* dbat1u */
  else if n == 0b1000011011 then 21 /* dbat1l */
  else if n == 0b1000011100 then 22 /* dbat2u */
  else if n == 0b1000011101 then 23 /* dbat2l */
  else if n == 0b1000011110 then 24 /* dbat3u */
  else if n == 0b1000011111 then 25 /* dbat3l */
  else if n == 0b1000110000 then 26 /* ibat4u */
  else if n == 0b1000110001 then 27 /* ibat4l */
  else if n == 0b1000110010 then 28 /* ibat5u */
  else if n == 0b1000110011 then 29 /* ibat5l */
  else if n == 0b1000110100 then 30 /* ibat6u */
  else if n == 0b1000110101 then 31 /* ibat6l */
  else if n == 0b1000110110 then 32 /* ibat7u */
  else if n == 0b1000110111 then 33 /* ibat7l */
  else if n == 0b1000111000 then 34 /* dbat4u */
  else if n == 0b1000111001 then 35 /* dbat4l */
  else if n == 0b1000111010 then 36 /* dbat5u */
  else if n == 0b1000111011 then 37 /* dbat5l */
  else if n == 0b1000111100 then 38 /* dbat6u */
  else if n == 0b1000111101 then 39 /* dbat6l */
  else if n == 0b1000111110 then 40 /* dbat7u */
  else if n == 0b1000111111 then 41 /* dbat7l */
  else if n == 0b1110011001 then 42 /* wpar */
  else if n == 0b1110011010 then 43 /* dmau */
  else if n == 0b1110011011 then 44 /* dmal */
  else if n == 0b1110111000 then 45 /* mmcr0 */
  else if n == 0b1110111001 then 46 /* pmc1 */
  else if n == 0b1110111010 then 47 /* pmc2 */
  else if n == 0b1110111011 then 48 /* sia */
  else if n == 0b1110111100 then 49 /* mmcr1 */
  else if n == 0b1110111101 then 50 /* pmc3 */
  else if n == 0b1110111110 then 51 /* pmc4 */
  else if n == 0b1110101000 then 52 /* ummcr0 */
  else if n == 0b1110101011 then 53 /* usia */
  else if n == 0b1110101100 then 54 /* ummcr1 */
  else if n == 0b1111110000 then 55 /* hid0 */
  else if n == 0b1111110001 then 56 /* hid1 */
  else if n == 0b1111110010 then 57 /* iabr */
  else if n == 0b1111110011 then 58 /* hid4 */
  else if n == 0b1111110101 then 59 /* dabr */
  else if n == 0b1111111001 then 60 /* l2cr */
  else if n == 0b1111111011 then 61 /* ictc */
  else if n == 0b1111111100 then 62 /* thrm1 */
  else if n == 0b1111111101 then 63 /* thrm2 */
  else if n == 0b1111111110 then 64 /* thrm3 */
  else if n == 0b0100011000 then 65
  else if n == 0b1110101111 then 66
  else if n == 0b1110111111 then 67
  else if n == 0b1110110000 then 26
  else if n == 0b1110110111 then 27
  else if n == 0b1111110110 then 28
  else if n == 0b1111110111 then 29
  else -1
}

val SupMfspr : (bits(5), bits(10)) -> unit
function SupMfspr(RT, n) = {
  SupCheck();
  SprCheck(n);
  let v : bits(32) =
    if n == 0b0000010110 then SupOp(SUP_DEC_READ, zeros(64))[31 .. 0]
    else if n == 0b0100011111 then Pvr
    else if n == 0b1110011001 then SupOp(SUP_WPAR_READ, EXTZ(rSPR(42)))[31 .. 0]
    else if n == 0b1110100000 then rSPR(26)
    else if n == 0b1110100111 then rSPR(27)
    else if n == 0b1111110010 then and_vec(rSPR(57), 0xFFFFFFFE)
    else if n == 0b1110101001 then rSPR(46)
    else if n == 0b1110101010 then rSPR(47)
    else if n == 0b1110101101 then rSPR(50)
    else if n == 0b1110101110 then rSPR(51)
    else {
      let k = SprIndex(n);
      if k < 0 then throw(Error_Undefined());
      rSPR(k)
    };
  wGPR(RT, EXTZ(v))
}

val SupMtspr : (bits(5), bits(10)) -> unit
function SupMtspr(RS, n) = {
  SupCheck();
  SprCheck(n);
  let v : bits(32) = rGPR(RS)[31 .. 0];
  if n == 0b0000010110 then { let _ = SupOp(SUP_DEC_WRITE, EXTZ(v)); () }
  else if n == 0b0100011100 then { let _ = SupOp(SUP_TBL_WRITE, EXTZ(v)); () }
  else if n == 0b0100011101 then { let _ = SupOp(SUP_TBU_WRITE, EXTZ(v)); () }
  else if n == 0b0100011111 then ()
  else if n == 0b1111110000 then {
    wSPR(55, and_vec(v, 0xFFFFF7FF));
    if v[11] == bitone then { let _ = SupOp(SUP_ICFI, zeros(64)); () }
  }
  else if n == 0b1111110001 then wSPR(56, and_vec(v, 0xF8000000))
  else if n == 0b1110011001 then { wSPR(42, v); let _ = SupOp(SUP_WPAR_WRITE, EXTZ(v)); () }
  else if n == 0b1110011011 then {
    let _ = SupOp(SUP_DMA, rSPR(43) @ v);
    wSPR(44, and_vec(v, 0xFFFFFFFD))
  }
  else if n == 0b1110101001 | n == 0b1110101010 | n == 0b1110101101 | n == 0b1110101110 then ()
  else if n == 0b1110100000 | n == 0b1110100111 then ()
  else {
    let k = SprIndex(n);
    if k < 0 then throw(Error_Undefined());
    wSPR(k, v)
  }
}

union clause ast = Mfmsr : bits(5)
function clause decode (0b011111 @ RT : bits(5) @ _ : bits(10) @ 0b0001010011 @ _ : bits(1)) = Some(Mfmsr(RT))
function clause execute (Mfmsr(RT)) = { SupCheck(); wGPR(RT, EXTZ(MSR)) }

union clause ast = Mtmsr : bits(5)
function clause decode (0b011111 @ RS : bits(5) @ _ : bits(10) @ 0b0010010010 @ _ : bits(1)) = Some(Mtmsr(RS))
function clause execute (Mtmsr(RS)) = { SupCheck(); MSR = rGPR(RS)[31 .. 0] }

union clause ast = Rfi : unit
function clause decode (0b010011 @ _ : bits(15) @ 0b0000110010 @ _ : bits(1)) = Some(Rfi())
function clause execute (Rfi()) = {
  SupCheck();
  let mask : bits(32) = 0x87C0FFFF;
  let m : bits(32) = or_vec(and_vec(MSR, not_vec(mask)), and_vec(rSPR(1), mask));
  MSR = and_vec(m, 0xFFFBFFFF);
  BranchTo(EXTZ(and_vec(rSPR(0), 0xFFFFFFFC)))
}

union clause ast = Mtsr : (bits(5), bits(4))
function clause decode (0b011111 @ RS : bits(5) @ 0b0 @ SR : bits(4) @ _ : bits(5) @ 0b0011010010 @ _ : bits(1)) = Some(Mtsr(RS, SR))
function clause execute (Mtsr(RS, SR)) = { SupCheck(); wSR(SR, rGPR(RS)[31 .. 0]) }

union clause ast = Mfsr : (bits(5), bits(4))
function clause decode (0b011111 @ RT : bits(5) @ 0b0 @ SR : bits(4) @ _ : bits(5) @ 0b1001010011 @ _ : bits(1)) = Some(Mfsr(RT, SR))
function clause execute (Mfsr(RT, SR)) = { SupCheck(); wGPR(RT, EXTZ(rSR(SR))) }

/* Segment register i (known only at run time) for mtsrin and mfsrin. */
val wSRAny : (bits(4), bits(32)) -> unit
function wSRAny(i, v) = {
  if i == 0b0000 then wSR(0b0000, v)
  else if i == 0b0001 then wSR(0b0001, v)
  else if i == 0b0010 then wSR(0b0010, v)
  else if i == 0b0011 then wSR(0b0011, v)
  else if i == 0b0100 then wSR(0b0100, v)
  else if i == 0b0101 then wSR(0b0101, v)
  else if i == 0b0110 then wSR(0b0110, v)
  else if i == 0b0111 then wSR(0b0111, v)
  else if i == 0b1000 then wSR(0b1000, v)
  else if i == 0b1001 then wSR(0b1001, v)
  else if i == 0b1010 then wSR(0b1010, v)
  else if i == 0b1011 then wSR(0b1011, v)
  else if i == 0b1100 then wSR(0b1100, v)
  else if i == 0b1101 then wSR(0b1101, v)
  else if i == 0b1110 then wSR(0b1110, v)
  else if i == 0b1111 then wSR(0b1111, v)
}

val rSRAny : bits(4) -> bits(32)
function rSRAny(i) = {
  if i == 0b0000 then rSR(0b0000)
  else if i == 0b0001 then rSR(0b0001)
  else if i == 0b0010 then rSR(0b0010)
  else if i == 0b0011 then rSR(0b0011)
  else if i == 0b0100 then rSR(0b0100)
  else if i == 0b0101 then rSR(0b0101)
  else if i == 0b0110 then rSR(0b0110)
  else if i == 0b0111 then rSR(0b0111)
  else if i == 0b1000 then rSR(0b1000)
  else if i == 0b1001 then rSR(0b1001)
  else if i == 0b1010 then rSR(0b1010)
  else if i == 0b1011 then rSR(0b1011)
  else if i == 0b1100 then rSR(0b1100)
  else if i == 0b1101 then rSR(0b1101)
  else if i == 0b1110 then rSR(0b1110)
  else rSR(0b1111)
}

union clause ast = Mtsrin : (bits(5), bits(5))
function clause decode (0b011111 @ RS : bits(5) @ _ : bits(5) @ RB : bits(5) @ 0b0011110010 @ _ : bits(1)) = Some(Mtsrin(RS, RB))
function clause execute (Mtsrin(RS, RB)) = { SupCheck(); wSRAny(rGPR(RB)[31 .. 28], rGPR(RS)[31 .. 0]) }

union clause ast = Mfsrin : (bits(5), bits(5))
function clause decode (0b011111 @ RT : bits(5) @ _ : bits(5) @ RB : bits(5) @ 0b1010010011 @ _ : bits(1)) = Some(Mfsrin(RT, RB))
function clause execute (Mfsrin(RT, RB)) = { SupCheck(); wGPR(RT, EXTZ(rSRAny(rGPR(RB)[31 .. 28]))) }

union clause ast = Dcbi : (bits(5), bits(5))
function clause decode (0b011111 @ _ : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0111010110 @ _ : bits(1)) = Some(Dcbi(RA, RB))
function clause execute (Dcbi(RA, RB)) = SupCheck()

union clause ast = Tlbie : bits(5)
function clause decode (0b011111 @ _ : bits(10) @ RB : bits(5) @ 0b0100110010 @ _ : bits(1)) = Some(Tlbie(RB))
function clause execute (Tlbie(RB)) = SupCheck()

union clause ast = Tlbsync : unit
function clause decode (0b011111 @ _ : bits(15) @ 0b1000110110 @ _ : bits(1)) = Some(Tlbsync())
function clause execute (Tlbsync()) = SupCheck()

union clause ast = Dcbzl : (bits(5), bits(5))
function clause decode (0b000100 @ _ : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1111110110 @ _ : bits(1)) = Some(Dcbzl(RA, RB))
function clause execute (Dcbzl(RA, RB)) = {
  if HID2[28] == bitzero then Illegal();
  if rSPR(55)[14] == bitzero then Alignment();
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, rGPR(RB)));
  let base : bits(64) = ea[63 .. 5] @ 0b00000;
  foreach (k from 0 to 7) {
    MEMw(add_bits(base, get_slice_int(64, 4 * k, 0)), 4, zeros(32))
  }
}