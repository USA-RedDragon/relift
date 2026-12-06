/*!
The guest state, the cut line and the helpers of relift's Sail model of
the Cell Broadband Engine's Synergistic Processor Unit (`spu.sail`).
Part of relift, MIT licensed.

Written from IBM's Synergistic Processor Unit Instruction Set
Architecture, Version 1.2 (27 January 2007), which gives each
instruction's encoding and its register transfer language.

Bit order. The ISA numbers bits and bytes from the most significant end:
byte 0 of a register is its most significant byte and the first in local
store, and the preferred slot of a register is bytes 0 to 3. This file
uses Sail's `dec` order: bit 0 is the least significant. Element `i` of
`n` bits (element 0 the most significant) is `v[127 - n * i .. 128 - n *
(i + 1)]`; the preferred slot is `v[127 .. 96]`.

The cut (`cpus/spu/gen/src/cut.rs`):
- `rGPR`, `wGPR`: the 128 registers of 128 bits.
- `LSr`, `LSw`: a 16-byte local store access at an address the model has
  already masked by LSLR and aligned (`LSAddr`), so it never leaves the
  256 KiB store.
- `CIA`: the instruction's local store address, known when lifting.
- `BranchTo`, `Halt`, `Stop`: the next PC; a halt that stops the SPU at
  the instruction; a stop after it, with its signal.
- `RdCh`, `WrCh`, `RchCnt`, `ExtCond`, `SetInterrupts`, `Sync`: the
  channel interface and the SPU's other links to the runtime.
- `SRR0`: the interrupt return address, a guest state slot.
- `FPSCR`: the floating-point status and control register, a guest state
  slot; `FpExt`, `FpDbl` and `FpUnknown`, the floating-point cores and
  their exit (see `fp.sail`).
- `Invalid`: an instruction the PS3's Cell does not have; the SPU stops
  at it.
*/

default Order dec

$include <prelude.sail>

union exception = {
  Error_Undefined : unit
}

/* Lift-time value: the instruction's local store address. */
register CIA : bits(32)

val rGPR : bits(7) -> bits(128)
val wGPR : (bits(7), bits(128)) -> unit
val LSr : bits(32) -> bits(128)
val LSw : (bits(32), bits(128)) -> unit
val BranchTo : bits(32) -> unit
val Halt : unit -> unit
val Stop : bits(15) -> unit
val RdCh : bits(7) -> bits(128)
val WrCh : (bits(7), bits(128)) -> unit
val RchCnt : bits(7) -> bits(32)
val ExtCond : unit -> bits(1)
val SetInterrupts : bits(1) -> unit
val Sync : unit -> unit

/* The interrupt return address (SRR0), set when an interrupt is taken. */
register SRR0 : bits(32)

/* The floating-point status and control register (page 200). */
register FPSCR : bits(128)

val FpExt : (bits(4), bits(32), bits(32), bits(32), bits(8)) -> bits(36)
val FpDbl : (bits(4), bits(64), bits(64), bits(64), bits(2)) -> bits(70)
val FpUnknown : unit -> unit
val Invalid : unit -> unit

val EXTS : forall 'n 'm, 'm >= 'n. (implicit('m), bits('n)) -> bits('m)
function EXTS(m, x) = sail_sign_extend(x, m)

val EXTZ : forall 'n 'm, 'm >= 'n. (implicit('m), bits('n)) -> bits('m)
function EXTZ(m, x) = sail_zero_extend(x, m)

/* `x & LSLR & 0xFFFFFFF0`: the local store limit register of a PS3's SPU
   is 0x3FFFF (256 KiB). */
val LSAddr : bits(32) -> bits(32)
function LSAddr(x) = and_vec(x, 0x0003FFF0)

/* The preferred slot (bytes 0 to 3). */
val Pref : bits(128) -> bits(32)
function Pref(v) = v[127 .. 96]

/* Element `i` of `n` bits, zero-extended to 64. */
val El : (bits(128), int, int) -> bits(64)
function El(v, n, i) = zero_extend(slice(v, 128 - n * (i + 1), n), 64)

/* `r` with element `i` of `n` bits set to the low `n` bits of `x`. */
val Put : (bits(128), int, int, bits(64)) -> bits(128)
function Put(r, n, i, x) = set_slice_bits(128, n, r, 128 - n * (i + 1), slice(x, 0, n))

/* Elements of `n` bits in a register. */
val Lanes : int -> int
function Lanes(n) = if n == 8 then 16 else if n == 16 then 8 else if n == 32 then 4 else 2

/* The low `n` bits of `x` sign-extended to 64. */
val Sx : (bits(64), int) -> bits(64)
function Sx(x, n) = sign_extend(slice(x, 0, n), 64)

/* `n` bits of ones in 64. */
val Ones : int -> bits(64)
function Ones(n) = shift_bits_right(0xFFFFFFFFFFFFFFFF, get_slice_int(64, 64 - n, 0))

/* The value `x` replicated into every element of `n` bits. */
val Splat : (bits(64), int) -> bits(128)
function Splat(x, n) = {
  var r : bits(128) = zeros(128);
  foreach (i from 0 to Lanes(n) - 1) {
    r = Put(r, n, i, x)
  };
  r
}

val Bit : bool -> bits(1)
function Bit(b) = if b then 0b1 else 0b0