/* The SPU's floating-point instructions (SPU ISA 1.2 chapter 9):
extended-range single precision, its compares, conversions and
estimates, double precision and the FPSCR moves: relift's own model, MIT,
written from IBM's Synergistic Processor Unit Instruction Set
Architecture, Version 1.2, with what the ISA leaves to the
implementation measured on a PS3 (the probe in `cpus/spu/tests/probe`).

The cut these use (see `prelude.sail`):
- `FpExt`: one word slot of extended-range arithmetic, conversion or
  estimate (`cpus/spu/src/fpcore.rs`), giving the result and its OVF,
  UNF, DIFF and DBZ flags;
- `FpDbl`: one doubleword slot of double-precision arithmetic or
  conversion in the slot's rounding mode, giving the result and its six
  flags;
- `FpUnknown`: an exit for an instruction or operand whose result on the
  PS3's Cell no source gives, so the runtime stops with a report;
- `Invalid`: an exit for an instruction the PS3's Cell does not have: the
  SPU stops at it.

Where the ISA leaves a choice, the console decides (hardware wins):
- `frest`, `frsqest` (pages 215 and 217) give only the result's format
  and accuracy bounds: the tables are the Cell's, measured; `fi` (page
  219) truncates, measured. At an estimate exponent of 0 or 1 (probe 2,
  `tests/probe2`): a zero exponent makes the estimate zero and the result
  +0; a result exponent that drops to 0 underflows to +0 with UNF.
- Double precision (page 198): the Cell reads a denormal operand as a
  zero of its sign and sets DENORM, and gives the default QNaN for every
  NaN result, setting NAN when an input is a NaN; both measured.
- The conversions with a scale outside 0 to 127 (I8 outside 46 to 173
  for `cflts` and `cfltu`, 28 to 155 for `csflt` and `cuflt`) are
  undefined (pages 220 to 223). Measured (probe 2, every such I8): the
  Cell applies the same formula with the scale `bias - I8` as a signed
  number; `cflts` and `cfltu` saturate once the exponent field plus the
  scale reaches 158 (159), a zero exponent included (`fpcore.rs`). Where
  that sum passes 413 for `cflts` (414 for a positive `cfltu` operand)
  the console gives values the probe's few operands there do not
  determine; those leave through `FpUnknown`.
- `fscrwr` keeps only the FPSCR's defined bits; `fscrrd` reads unused
  bits as zero either way (page 236).
- The double-precision compares and `dftsv` (pages 226 to 230) are
  optional instructions of version 1.2, which the PS3's Cell does not
  have: on the console (probe 2) each stops the SPU at the instruction.
  The model decodes them and leaves through `Invalid`. */

/* FPSCR bits that are defined (page 200): RN0, RN1, the single-precision
   flags of every slot, the double-precision flags of both slots, DBZ. */
val FpscrDefined : unit -> bits(128)
function FpscrDefined() = 0x00000F07_00003F07_00003F07_00000F07

/* Sets slot `i`'s single-precision flags (OVF, UNF, DIFF in bits 2 to 0
   of its FPSCR word) and its DBZ flag (bit 11 - i of the last word). */
val SingleFlags : (int, bits(4)) -> unit
function SingleFlags(i, f) = {
  FPSCR = or_vec(FPSCR, Put(zeros(128), 32, i, zero_extend(f[2 .. 0], 64)));
  if f[3] == bitone then FPSCR = or_vec(FPSCR, Put(zeros(128), 32, 3, shift_bits_right(0x0000000000000800, get_slice_int(64, i, 0))))
}

/* One extended-range operation on every word slot. */
val FpExtAll : (bits(4), bits(128), bits(128), bits(128), bits(8)) -> bits(128)
function FpExtAll(op, a, b, c, k) = {
  var r : bits(128) = zeros(128);
  foreach (i from 0 to 3) {
    let x : bits(36) = FpExt(op, slice(a, 96 - 32 * i, 32), slice(b, 96 - 32 * i, 32), slice(c, 96 - 32 * i, 32), k);
    r = Put(r, 32, i, zero_extend(x[31 .. 0], 64));
    SingleFlags(i, x[35 .. 32])
  };
  r
}

/* fa, fs, fm (pages 202 to 206) */
union clause ast = FArith : (bits(7), bits(7), bits(7), bits(4))
function clause decode (0b01011000100 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(FArith(RB, RA, RT, 0x0))
function clause decode (0b01011000101 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(FArith(RB, RA, RT, 0x1))
function clause decode (0b01011000110 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(FArith(RB, RA, RT, 0x2))
function clause execute (FArith(RB, RA, RT, op)) =
  wGPR(RT, FpExtAll(op, rGPR(RA), rGPR(RB), zeros(128), 0x00))

/* fma, fms, fnms (pages 208, 212, 210): RT = RA * RB + RC, RA * RB - RC,
   RC - RA * RB. */
union clause ast = FMulAdd : (bits(7), bits(7), bits(7), bits(7), bits(4))
function clause decode (0b1110 @ RT : bits(7) @ RB : bits(7) @ RA : bits(7) @ RC : bits(7)) = Some(FMulAdd(RT, RB, RA, RC, 0x3))
function clause decode (0b1111 @ RT : bits(7) @ RB : bits(7) @ RA : bits(7) @ RC : bits(7)) = Some(FMulAdd(RT, RB, RA, RC, 0x4))
function clause decode (0b1101 @ RT : bits(7) @ RB : bits(7) @ RA : bits(7) @ RC : bits(7)) = Some(FMulAdd(RT, RB, RA, RC, 0x5))
function clause execute (FMulAdd(RT, RB, RA, RC, op)) =
  wGPR(RT, FpExtAll(op, rGPR(RA), rGPR(RB), rGPR(RC), 0x00))

/* Compares (pages 231 to 234), always in extended range: a zero exponent
   is zero whatever the fraction and sign; otherwise sign and magnitude,
   with exponent 255 an ordinary number. No flags (table 9-2). */

/* The magnitude of `x` with every zero as 0. */
val FMag : bits(32) -> bits(32)
function FMag(x) = if x[30 .. 23] == 0x00 then zeros(32) else 0b0 @ x[30 .. 0]

/* `x` as a signed key that orders as the value. */
val FKey : bits(32) -> bits(33)
function FKey(x) = {
  let m : bits(33) = zero_extend(FMag(x), 33);
  if x[31] == bitone then sub_bits(zeros(33), m) else m
}

val FCmp : (bits(2), bits(32), bits(32)) -> bool
function FCmp(op, x, y) =
  if op == 0b00 then FKey(x) == FKey(y)
  else if op == 0b01 then signed(FKey(x)) > signed(FKey(y))
  else if op == 0b10 then FMag(x) == FMag(y)
  else unsigned(FMag(x)) > unsigned(FMag(y))

union clause ast = FCompare : (bits(7), bits(7), bits(7), bits(2))
function clause decode (0b01111000010 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(FCompare(RB, RA, RT, 0b00))
function clause decode (0b01011000010 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(FCompare(RB, RA, RT, 0b01))
function clause decode (0b01111001010 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(FCompare(RB, RA, RT, 0b10))
function clause decode (0b01011001010 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(FCompare(RB, RA, RT, 0b11))
function clause execute (FCompare(RB, RA, RT, op)) = {
  let a : bits(128) = rGPR(RA);
  let b : bits(128) = rGPR(RB);
  var r : bits(128) = zeros(128);
  foreach (i from 0 to 3) {
    r = Put(r, 32, i, if FCmp(op, slice(a, 96 - 32 * i, 32), slice(b, 96 - 32 * i, 32)) then ones(64) else zeros(64))
  };
  wGPR(RT, r)
}

/* Conversions (pages 220 to 223). The scale is `bias - I8`: 155 for the
   integer to float forms, 173 for the float to integer ones. */
union clause ast = FConvert : (bits(8), bits(7), bits(7), bits(4), int)
function clause decode (0b0111011010 @ I8 : bits(8) @ RA : bits(7) @ RT : bits(7)) = Some(FConvert(I8, RA, RT, 0x6, 155))
function clause decode (0b0111011011 @ I8 : bits(8) @ RA : bits(7) @ RT : bits(7)) = Some(FConvert(I8, RA, RT, 0x7, 155))
function clause decode (0b0111011000 @ I8 : bits(8) @ RA : bits(7) @ RT : bits(7)) = Some(FConvert(I8, RA, RT, 0x8, 173))
function clause decode (0b0111011001 @ I8 : bits(8) @ RA : bits(7) @ RT : bits(7)) = Some(FConvert(I8, RA, RT, 0x9, 173))
function clause execute (FConvert(I8, RA, RT, op, bias)) = {
  let a : bits(128) = rGPR(RA);
  /* cflts, cfltu: the exponent field of a slot from which the field plus
     the scale passes 413 (cflts) or 414 (cfltu, positive operands). */
  let edge : int = if op == 0x8 then 241 + unsigned(I8) else 242 + unsigned(I8);
  let toint : bool = op == 0x8 | op == 0x9;
  var unknown : bool = false;
  foreach (i from 0 to 3) {
    let e : bits(8) = slice(a, 119 - 32 * i, 8);
    let pos : bool = slice(a, 127 - 32 * i, 1) == 0b0;
    unknown = unknown | (toint & unsigned(e) >= edge & (op == 0x8 | pos))
  };
  if unknown then FpUnknown()
  else wGPR(RT, FpExtAll(op, a, zeros(128), zeros(128), I8))
}

/* frest, frsqest (pages 215 and 217): RB is not used. */
union clause ast = FEstimate : (bits(7), bits(7), bits(4))
function clause decode (0b00110111000 @ _ : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(FEstimate(RA, RT, 0xA))
function clause decode (0b00110111001 @ _ : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(FEstimate(RA, RT, 0xB))
function clause execute (FEstimate(RA, RT, op)) =
  wGPR(RT, FpExtAll(op, rGPR(RA), zeros(128), zeros(128), 0x00))

/* fi (page 219): RB holds the estimate, RA the operand. */
union clause ast = FInterp : (bits(7), bits(7), bits(7))
function clause decode (0b01111010100 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(FInterp(RB, RA, RT))
function clause execute (FInterp(RB, RA, RT)) =
  wGPR(RT, FpExtAll(0xC, rGPR(RA), rGPR(RB), zeros(128), 0x00))

/* dfceq, dfcmeq, dfcgt, dfcmgt (pages 226 to 229) and dftsv (page 230):
   optional in version 1.2 and absent from the PS3's Cell, whose SPU stops
   at each (probe 2). */
union clause ast = DAbsent : unit
function clause decode (0b01111000011 @ _ : bits(21)) = Some(DAbsent())
function clause decode (0b01111001011 @ _ : bits(21)) = Some(DAbsent())
function clause decode (0b01011000011 @ _ : bits(21)) = Some(DAbsent())
function clause decode (0b01011001011 @ _ : bits(21)) = Some(DAbsent())
function clause decode (0b01110111111 @ _ : bits(21)) = Some(DAbsent())
function clause execute (DAbsent()) = Invalid()

/* Double precision (pages 203 to 214, 224, 225). Slot `i`'s rounding mode
   is RN0 (FPSCR bits 11:10 of the first word) or RN1 (bits 9:8). */
val RoundMode : int -> bits(2)
function RoundMode(i) = if i == 0 then slice(FPSCR, 106, 2) else slice(FPSCR, 104, 2)

/* Sets doubleword slot `i`'s six flags (OVF, UNF, INX, INV, NAN, DENORM in
   bits 13 to 8 of FPSCR word 1 + i). */
val DoubleFlags : (int, bits(6)) -> unit
function DoubleFlags(i, f) =
  FPSCR = or_vec(FPSCR, Put(zeros(128), 32, 1 + i, shift_bits_left(zero_extend(f, 64), 0x0000000000000008)))

val FpDblAll : (bits(4), bits(128), bits(128), bits(128)) -> bits(128)
function FpDblAll(op, a, b, c) = {
  var r : bits(128) = zeros(128);
  foreach (i from 0 to 1) {
    let x : bits(70) = FpDbl(op, slice(a, 64 - 64 * i, 64), slice(b, 64 - 64 * i, 64), slice(c, 64 - 64 * i, 64), RoundMode(i));
    r = Put(r, 64, i, x[63 .. 0]);
    DoubleFlags(i, x[69 .. 64])
  };
  r
}

/* dfa, dfs, dfm (RT = RA op RB). */
union clause ast = DArith : (bits(7), bits(7), bits(7), bits(4))
function clause decode (0b01011001100 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(DArith(RB, RA, RT, 0x0))
function clause decode (0b01011001101 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(DArith(RB, RA, RT, 0x1))
function clause decode (0b01011001110 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(DArith(RB, RA, RT, 0x2))
function clause execute (DArith(RB, RA, RT, op)) =
  wGPR(RT, FpDblAll(op, rGPR(RA), rGPR(RB), zeros(128)))

/* dfma, dfms, dfnms, dfnma: RT is the addend and the target. */
union clause ast = DMulAdd : (bits(7), bits(7), bits(7), bits(4))
function clause decode (0b01101011100 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(DMulAdd(RB, RA, RT, 0x3))
function clause decode (0b01101011101 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(DMulAdd(RB, RA, RT, 0x4))
function clause decode (0b01101011110 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(DMulAdd(RB, RA, RT, 0x5))
function clause decode (0b01101011111 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(DMulAdd(RB, RA, RT, 0x6))
function clause execute (DMulAdd(RB, RA, RT, op)) =
  wGPR(RT, FpDblAll(op, rGPR(RA), rGPR(RB), rGPR(RT)))

/* frds, fesd (pages 224 and 225): RB is not used. */
union clause ast = DConvert : (bits(7), bits(7), bits(4))
function clause decode (0b01110111001 @ _ : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(DConvert(RA, RT, 0x7))
function clause decode (0b01110111000 @ _ : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(DConvert(RA, RT, 0x8))
function clause execute (DConvert(RA, RT, op)) =
  wGPR(RT, FpDblAll(op, rGPR(RA), zeros(128), zeros(128)))

/* fscrrd, fscrwr (pages 236 and 235); fscrwr's RT is a false target. */
union clause ast = Fscrrd : bits(7)
function clause decode (0b01110011000 @ _ : bits(14) @ RT : bits(7)) = Some(Fscrrd(RT))
function clause execute (Fscrrd(RT)) = wGPR(RT, and_vec(FPSCR, FpscrDefined()))

union clause ast = Fscrwr : bits(7)
function clause decode (0b01110111010 @ _ : bits(7) @ RA : bits(7) @ _ : bits(7)) = Some(Fscrwr(RA))
function clause execute (Fscrwr(RA)) = FPSCR = and_vec(rGPR(RA), FpscrDefined())