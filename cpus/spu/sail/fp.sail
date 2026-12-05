/* The SPU's single-precision floating-point instructions (SPU ISA 1.2
chapter 9: extended-range arithmetic, compares, conversions, the FPSCR
moves) and the estimates: relift's own model, MIT, written from IBM's
Synergistic Processor Unit Instruction Set Architecture, Version 1.2.

The cut these use (see `prelude.sail`):
- `FpExt`: one word slot of extended-range arithmetic or conversion,
  exact to the ISA's rules (`cpus/spu/src/fpcore.rs`), giving the result
  and its OVF, UNF and DIFF flags;
- `FpUnknown`: an exit for an instruction or operand whose result on the
  PS3's Cell no source gives, so the runtime stops with a report.

Where the ISA leaves a choice:
- `frest`, `frsqest` (pages 215 and 217) give only the result's format
  and accuracy bounds: the table values are the implementation's, and no
  measured source for the Cell's exists yet. Both leave through
  `FpUnknown`, and so does `fi` (page 219), whose result rounding the
  ISA does not give.
- The conversions with a scale outside 0 to 127 (I8 outside 46 to 173
  for `cflts` and `cfltu`, 28 to 155 for `csflt` and `cuflt`) are
  undefined (pages 220 to 223) and leave through `FpUnknown`.
- `fscrwr` keeps only the FPSCR's defined bits; `fscrrd` reads unused
  bits as zero either way (page 236).
- The double-precision compares and `dftsv` (pages 226 to 230) are
  optional instructions of version 1.2, which the PS3's Cell does not
  have; they are not in the model. */

/* FPSCR bits that are defined (page 200): RN0, RN1, the single-precision
   flags of every slot, the double-precision flags of both slots, DBZ. */
val FpscrDefined : unit -> bits(128)
function FpscrDefined() = 0x00000F07_00003F07_00003F07_00000F07

/* Sets slot `i`'s single-precision flags (OVF, UNF, DIFF in bits 2 to 0
   of its FPSCR word). */
val SingleFlags : (int, bits(3)) -> unit
function SingleFlags(i, f) =
  FPSCR = or_vec(FPSCR, Put(zeros(128), 32, i, zero_extend(f, 64)))

/* One extended-range operation on every word slot. */
val FpExtAll : (bits(4), bits(128), bits(128), bits(128), bits(8)) -> bits(128)
function FpExtAll(op, a, b, c, k) = {
  var r : bits(128) = zeros(128);
  foreach (i from 0 to 3) {
    let x : bits(35) = FpExt(op, slice(a, 96 - 32 * i, 32), slice(b, 96 - 32 * i, 32), slice(c, 96 - 32 * i, 32), k);
    r = Put(r, 32, i, zero_extend(x[31 .. 0], 64));
    SingleFlags(i, x[34 .. 32])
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
  let scale : int = bias - unsigned(I8);
  if scale < 0 | scale > 127 then FpUnknown()
  else wGPR(RT, FpExtAll(op, rGPR(RA), zeros(128), zeros(128), get_slice_int(8, scale, 0)))
}

/* The estimates (pages 215 to 219): see the header. */
union clause ast = FEstimate : unit
function clause decode (0b00110111000 @ _ : bits(21)) = Some(FEstimate())
function clause decode (0b00110111001 @ _ : bits(21)) = Some(FEstimate())
function clause decode (0b01111010100 @ _ : bits(21)) = Some(FEstimate())
function clause execute (FEstimate()) = FpUnknown()

/* fscrrd, fscrwr (pages 236 and 235); fscrwr's RT is a false target. */
union clause ast = Fscrrd : bits(7)
function clause decode (0b01110011000 @ _ : bits(14) @ RT : bits(7)) = Some(Fscrrd(RT))
function clause execute (Fscrrd(RT)) = wGPR(RT, and_vec(FPSCR, FpscrDefined()))

union clause ast = Fscrwr : bits(7)
function clause decode (0b01110111010 @ _ : bits(7) @ RA : bits(7) @ _ : bits(7)) = Some(Fscrwr(RA))
function clause execute (Fscrwr(RA)) = FPSCR = and_vec(rGPR(RA), FpscrDefined())
