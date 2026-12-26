/*!
The relift side of the PowerPC model: the operators, the guest state, the
cut line and the helpers that `power.sail` (the rems-project Sail POWER
model, ported to current Sail) uses. Part of relift, MIT licensed.

Bit order. The ISA books and the original model number bits from the most
significant end (IBM order: bit 0 of a 64-bit register is its top bit).
This file and the port use Sail's `dec` order: bit 0 is the least
significant. A model slice `x[a .. b]` of a 64-bit `x` is `x[63 - a .. 63 -
b]` here, and the CR bit the ISA calls `CR[32 + i]` is `rCR(i)`.

Modes. `Impl64` says the CPU is a 64-bit implementation (Xenon) and
`Mode64` is MSR[SF], both lift-time values. Xbox 360 titles run Xenon with
SF = 0, so carries, overflows, CR0, the CTR test of a branch and effective
addresses use the low word while the 64-bit registers keep their high
words; 64-bit Linux runs with SF = 1. Gekko and Broadway are 32-bit
implementations, whose cut keeps the high words zero. `HasVMX` says the
CPU has VMX and with it the VRSAVE register (SPR 256), a lift-time value.

Changes from the original model, besides the syntax and bit order:
- carry and overflow follow the mode (AddFlags): the original always took
  the 64-bit carry, and its `subfo` overflow from two chained additions was
  wrong when the first overflowed and the second came back;
- shifts and rotates by a register amount use shifts instead of `MASK` and
  `ROTL` with a run-time integer, with the same results;
- `dcbz` zeroes its block (the original made it a no-op), and the
  other cache hints stay no-ops; `sync` with L = 1 is `lwsync`;
- `lswi`, `stswi`, `lmw` and `stmw` move one word or byte per access, in
  the ISA's order, instead of one wide access;
- `mtocrf` and `mfocrf` with other than one FXM bit are undefined
  encodings (the ISA leaves the result undefined);
- division goes through `PPC_Div`, which the cut makes an IR division of a
  divisor never zero, and results the ISA leaves undefined (division by
  zero and overflow, the high word of `mulhw`, `mulhwu`, `divw`, `divwu`)
  come from the profile (`UndefDiv`, `UndefHigh`).
*/

default Order dec

$include <prelude.sail>

infix 4 <_s
infix 4 >_s
infix 4 <_u
infix 4 >_u

val operator <_s : forall 'n, 'n > 0. (bits('n), bits('n)) -> bool
val operator >_s : forall 'n, 'n > 0. (bits('n), bits('n)) -> bool
val operator <_u : forall 'n, 'n >= 0. (bits('n), bits('n)) -> bool
val operator >_u : forall 'n, 'n >= 0. (bits('n), bits('n)) -> bool

function operator <_s (x, y) = signed(x) < signed(y)
function operator >_s (x, y) = signed(x) > signed(y)
function operator <_u (x, y) = unsigned(x) < unsigned(y)
function operator >_u (x, y) = unsigned(x) > unsigned(y)

infix 7 *_s
val operator *_s = "mults_vec" : forall 'n . (bits('n), bits('n)) -> bits(2 * 'n)
infix 7 *_u
val operator *_u = "mult_vec" : forall 'n . (bits('n), bits('n)) -> bits(2 * 'n)

union exception = {
  Error_Undefined : unit
}

register LR : bits(64)
register CTR : bits(64)
register SO : bits(1)
register OV : bits(1)
register CA : bits(1)
register XERBC : bits(7)
register FPSCR : bits(32)

/* Xenon's vector status and control register: NJ is bit 16, SAT bit 0. */
register VSCR : bits(32)

/* The 750's graphics quantization registers and HID2. */
register GQR0 : bits(32)
register GQR1 : bits(32)
register GQR2 : bits(32)
register GQR3 : bits(32)
register GQR4 : bits(32)
register GQR5 : bits(32)
register GQR6 : bits(32)
register GQR7 : bits(32)
register HID2 : bits(32)

/** VMX's register save mask (SPR 256): software reads and writes it, and
    nothing else uses it. */
register VRSAVE : bits(32)

/* The 750's machine state register (system.sail). */
register MSR : bits(32)

/* Lift-time values: the instruction's address and the profile's mode. */
register CIA : bits(64)
register Mode64 : bits(1)
register Impl64 : bits(1)
register HasVMX : bits(1)
register DcbzAll : bits(1)
/** 1 when the guest runs privileged (MSR[PR] = 0: the consoles and the
   Power Mac's kernel), 0 for user programs. `Paired` is 1 on the CPUs with
   the 750CL extensions (Gekko, Broadway): paired singles, GQRs, HID2, the
   locked cache, the write gather pipe, the extra BATs and HID4. `Pvr` is
   the profile's processor version register. */
register Supervisor : bits(1)
register Paired : bits(1)
register Pvr : bits(32)

val rGPR : bits(5) -> bits(64)
val wGPR : (bits(5), bits(64)) -> unit
val rCR : bits(5) -> bits(1)
val wCR : (bits(5), bits(1)) -> unit
val MEMr : forall 'n, 'n in {1, 2, 4, 8, 16}. (bits(64), int('n)) -> bits(8 * 'n)
val MEMw : forall 'n, 'n in {1, 2, 4, 8, 16}. (bits(64), int('n), bits(8 * 'n)) -> unit
val BranchTo : bits(64) -> unit
val MEMr_reserve : forall 'n, 'n in {4, 8}. (bits(64), int('n)) -> bits(8 * 'n)
val MEMw_conditional : forall 'n, 'n in {4, 8}. (bits(64), int('n), bits(8 * 'n)) -> bits(1)
val H_Sync : unit -> unit
val LW_Sync : unit -> unit
val EIEIO_Sync : unit -> unit
val I_Sync : unit -> unit
val Trap : unit -> unit
val TimeBase : unit -> bits(64)
val rFPR : bits(5) -> bits(64)
val wFPR : (bits(5), bits(64)) -> unit
val rVR : bits(7) -> bits(128)
val wVR : (bits(7), bits(128)) -> unit
val rPS1 : bits(5) -> bits(64)
val wPS1 : (bits(5), bits(64)) -> unit
val FpCore : (bits(4), bits(64), bits(64), bits(64), bits(7)) -> bits(69)
val FpUnknown : unit -> unit
val SystemCall : unit -> unit
/* Supervisor state (system.sail): plain SPR slot k (a constant), segment
   register i, the guest layer's operations on run-time state, and the
   illegal-instruction and alignment interrupts. */
val rSPR : int -> bits(32)
val wSPR : (int, bits(32)) -> unit
val rSR : bits(4) -> bits(32)
val wSR : (bits(4), bits(32)) -> unit
val SupOp : (int, bits(64)) -> bits(64)
val Illegal : unit -> unit
val Alignment : unit -> unit
val SupMfspr : (bits(5), bits(10)) -> unit
val SupMtspr : (bits(5), bits(10)) -> unit
val PPC_Div : forall 'n. (bits('n), bits('n), bool) -> bits('n)
val UndefDiv : forall 'n. (bits('n), bits('n), bool) -> bits('n)
val UndefHigh : (bits(32), int) -> bits(32)

val EXTS : forall 'n 'm, 'm >= 'n. (implicit('m), bits('n)) -> bits('m)
function EXTS(m, x) = sail_sign_extend(x, m)

val EXTZ : forall 'n 'm, 'm >= 'n. (implicit('m), bits('n)) -> bits('m)
function EXTZ(m, x) = sail_zero_extend(x, m)

val Bit : bool -> bits(1)
function Bit(b) = if b then 0b1 else 0b0

val IsMode64 : unit -> bool
function IsMode64() = Mode64 == 0b1

/* An effective address or branch target in the current mode. */
val EA : bits(64) -> bits(64)
function EA(x) = if IsMode64() then x else EXTZ(x[31 .. 0])

/* The ISA's MASK(mstart, mstop) in IBM bit numbers, as a dec-order value:
   bits mstart to mstop set, wrapping past 63 when mstart > mstop. */
val MASK : (int, int) -> bits(64)
function MASK(mstart, mstop) = {
  let lo_part : bits(64) = sail_shiftright(sail_ones(64), mstart);
  let upto : bits(64) = sail_shiftleft(sail_ones(64), 63 - mstop);
  if mstart <= mstop then and_vec(lo_part, upto) else or_vec(lo_part, upto)
}

/* The ISA's ROTL64 by a lift-time amount. */
val ROTL : (bits(64), int) -> bits(64)
function ROTL(v, n) =
  if n == 0 then v else or_vec(sail_shiftleft(v, n), sail_shiftright(v, 64 - n))

/* The ISA's ROTL32 by a lift-time amount, as ROTL64 of the doubled word. */
val ROTL32 : (bits(32), int) -> bits(64)
function ROTL32(v, n) = ROTL(v @ v, n)

/* ROTL32 by a run-time amount of 0 to 31. */
val ROTL32R : (bits(32), bits(5)) -> bits(64)
function ROTL32R(v, n) = {
  let l : bits(32) = shift_bits_left(v, n);
  let r : bits(32) = shift_bits_right(v, sub_bits(0b00000, n));
  let x : bits(32) = if n == 0b00000 then v else or_vec(l, r);
  x @ x
}

/* ROTL64 by a run-time amount of 0 to 63. */
val ROTLR : (bits(64), bits(6)) -> bits(64)
function ROTLR(v, n) = {
  let l : bits(64) = shift_bits_left(v, n);
  let r : bits(64) = shift_bits_right(v, sub_bits(0b000000, n));
  if n == 0b000000 then v else or_vec(l, r)
}

/* x + y + c with the carry and signed overflow of the current mode. */
val AddFlags : (bits(64), bits(64), bits(1)) -> (bits(64), bits(1), bits(1))
function AddFlags(x, y, c) = {
  let s : bits(65) = add_bits(add_bits(sail_zero_extend(x, 65), sail_zero_extend(y, 65)), sail_zero_extend(c, 65));
  let r : bits(64) = s[63 .. 0];
  if IsMode64() then {
    let ov = (x[63] == y[63]) & (r[63] != x[63]);
    (r, Bit(ov), s[64 .. 64])
  } else {
    let s32 : bits(33) = add_bits(add_bits(sail_zero_extend(x[31 .. 0], 33), sail_zero_extend(y[31 .. 0], 33)), sail_zero_extend(c, 33));
    let ov = (x[31] == y[31]) & (r[31] != x[31]);
    (r, Bit(ov), s32[32 .. 32])
  }
}

/* The ISA's CR0 setting: LT GT EQ from the mode's view of the result, SO. */
val set_overflow_cr0 : (bits(64), bits(1)) -> unit
function set_overflow_cr0(target_register, new_xer_so) = {
  let lt : bool = if IsMode64() then target_register <_s zeros(64) else target_register[31 .. 0] <_s zeros(32);
  let gt : bool = if IsMode64() then target_register >_s zeros(64) else target_register[31 .. 0] >_s zeros(32);
  wCR(0b00000, Bit(lt));
  wCR(0b00001, Bit(gt));
  wCR(0b00010, Bit(not_bool(lt) & not_bool(gt)));
  wCR(0b00011, new_xer_so)
}

val set_SO_OV : bits(1) -> unit
function set_SO_OV(overflow) = {
  OV = overflow;
  SO = or_vec(SO, overflow)
}

/* CR field BF (0 to 7) := c @ so, the field's LT GT EQ SO. */
val wCRField : (bits(3), bits(4)) -> unit
function wCRField(bf, v) = {
  let base : bits(5) = bf @ 0b00;
  wCR(base, v[3 .. 3]);
  wCR(add_bits(base, 0b00001), v[2 .. 2]);
  wCR(add_bits(base, 0b00010), v[1 .. 1]);
  wCR(add_bits(base, 0b00011), v[0 .. 0])
}

val rCRField : bits(3) -> bits(4)
function rCRField(bf) = {
  let base : bits(5) = bf @ 0b00;
  rCR(base) @ rCR(add_bits(base, 0b00001)) @ rCR(add_bits(base, 0b00010)) @ rCR(add_bits(base, 0b00011))
}

/* The whole CR as the 32-bit value mfcr gives. */
val rCRAll : unit -> bits(32)
function rCRAll() =
  rCRField(0b000) @ rCRField(0b001) @ rCRField(0b010) @ rCRField(0b011) @
  rCRField(0b100) @ rCRField(0b101) @ rCRField(0b110) @ rCRField(0b111)

/* mfcr: the whole CR in the low word. */
val MfcrAll : bits(5) -> unit
function MfcrAll(RT) = wGPR(RT, EXTZ(rCRAll()))

/* mtcrf: the CR fields FXM selects from the low word of RS. */
val MtcrfAll : (bits(5), bits(8)) -> unit
function MtcrfAll(RS, FXM) = {
  let v : bits(32) = rGPR(RS)[31 .. 0];
  if FXM[7] == bitone then wCRField(0b000, v[31 .. 28]);
  if FXM[6] == bitone then wCRField(0b001, v[27 .. 24]);
  if FXM[5] == bitone then wCRField(0b010, v[23 .. 20]);
  if FXM[4] == bitone then wCRField(0b011, v[19 .. 16]);
  if FXM[3] == bitone then wCRField(0b100, v[15 .. 12]);
  if FXM[2] == bitone then wCRField(0b101, v[11 .. 8]);
  if FXM[1] == bitone then wCRField(0b110, v[7 .. 4]);
  if FXM[0] == bitone then wCRField(0b111, v[3 .. 0])
}

val rXER : unit -> bits(64)
function rXER() = zeros(32) @ SO @ OV @ CA @ zeros(22) @ XERBC

val wXER : bits(64) -> unit
function wXER(v) = {
  SO = v[31 .. 31];
  OV = v[30 .. 30];
  CA = v[29 .. 29];
  XERBC = v[6 .. 0]
}

/** The 750CL's GQR `i` (a constant at lift time); SPRs 912 to 919 are
   undefined on a CPU without paired singles. */
val rGQR : bits(3) -> bits(32)
function rGQR(i) = {
  if Paired == 0b0 then throw(Error_Undefined());
  if i == 0b000 then GQR0 else if i == 0b001 then GQR1 else if i == 0b010 then GQR2
  else if i == 0b011 then GQR3 else if i == 0b100 then GQR4 else if i == 0b101 then GQR5
  else if i == 0b110 then GQR6 else GQR7
}

val wGQR : (bits(3), bits(32)) -> unit
function wGQR(i, v) = {
  if Paired == 0b0 then throw(Error_Undefined());
  if i == 0b000 then GQR0 = v else if i == 0b001 then GQR1 = v else if i == 0b010 then GQR2 = v
  else if i == 0b011 then GQR3 = v else if i == 0b100 then GQR4 = v else if i == 0b101 then GQR5 = v
  else if i == 0b110 then GQR6 = v else GQR7 = v
}
