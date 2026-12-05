/* The VMX (AltiVec) integer, logical, permute, load and store
instructions of Xenon: relift's own model, written from the AltiVec
Technology Programming Environments Manual (rev. 3) and checked against
Xenia's vector tests and QEMU (`qemu-ppc64`, AltiVec). The floating-point
instructions are in `vmxfp.sail`, the VMX128 encodings in `vmx128.sail`.

Elements are numbered as the manual does: element 0 is the most
significant (the first in memory), so element `i` of `n` bits is
`v[127 - n * i .. 128 - n * (i + 1)]` in this file's bit order.

Where the manual leaves a result undefined:
- `lvebx`, `lvehx` and `lvewx` load the whole aligned quadword (Xenia
  does; the manual defines only the addressed element).
- `vsl` and `vsr` shift by the low 3 bits of element 15 of vB (the
  manual requires every byte of vB to hold the same count).

The Cell PPE's `lvlx`, `lvrx`, `stvlx` and `stvrx` (and their `l`
forms), which Xenon has, move the part of a quadword on one side of an
unaligned address: `lvrx` and `stvrx` at an aligned address touch no
memory (Xenia notes code that relies on it at the end of a buffer). */

/* Element `i` of `n` bits. */
val VEl : (bits(128), int, int) -> bits(64)
function VEl(v, n, i) = zero_extend(slice(v, 128 - n * (i + 1), n), 64)

/* `r` with element `i` of `n` bits set to the low `n` bits of `x`. */
val VPut : (bits(128), int, int, bits(64)) -> bits(128)
function VPut(r, n, i, x) = set_slice_bits(128, n, r, 128 - n * (i + 1), slice(x, 0, n))

/* Elements of `n` bits in a register. */
val VLanes : int -> int
function VLanes(n) = if n == 8 then 16 else if n == 16 then 8 else if n == 32 then 4 else 2

/* The low `n` bits of `x` as a signed value in 64 bits. */
val VSx : (bits(64), int) -> bits(64)
function VSx(x, n) = sign_extend(slice(x, 0, n), 64)

/* The largest and smallest signed and the largest unsigned `n`-bit
   values, in 64 bits. */
val VSMax : int -> bits(64)
function VSMax(n) = shift_bits_right(0x7FFFFFFFFFFFFFFF, get_slice_int(64, 64 - n, 0))

val VSMin : int -> bits(64)
function VSMin(n) = not_vec(VSMax(n))

val VUMax : int -> bits(64)
function VUMax(n) = shift_bits_right(0xFFFFFFFFFFFFFFFF, get_slice_int(64, 64 - n, 0))

/* `x` (a signed value) saturated to the signed `n`-bit range. */
val VSatS : (bits(64), int) -> (bits(64), bool)
function VSatS(x, n) =
  if x >_s VSMax(n) then (VSMax(n), true)
  else if x <_s VSMin(n) then (VSMin(n), true)
  else (x, false)

/* `x` (a signed value) saturated to the unsigned `n`-bit range. */
val VSatSU : (bits(64), int) -> (bits(64), bool)
function VSatSU(x, n) =
  if x <_s zeros(64) then (zeros(64), true)
  else if x >_s VUMax(n) then (VUMax(n), true)
  else (x, false)

/* `x` (an unsigned value) saturated to the unsigned `n`-bit range. */
val VSatU : (bits(64), int) -> (bits(64), bool)
function VSatU(x, n) = if x >_u VUMax(n) then (VUMax(n), true) else (x, false)

/* The count of a shift or rotate of `n`-bit elements by `y`. */
val VAmt : (bits(64), int) -> bits(64)
function VAmt(y, n) = and_vec(y, get_slice_int(64, n - 1, 0))

/* One element of a two-operand integer instruction on `n`-bit elements:
   the result and whether it saturated. */
val VIntOp : (bits(5), int, bits(64), bits(64)) -> (bits(64), bool)
function VIntOp(op, n, x, y) = {
  let sx : bits(64) = VSx(x, n);
  let sy : bits(64) = VSx(y, n);
  if op == 0b00000 then (add_bits(x, y), false)
  else if op == 0b00001 then (sub_bits(x, y), false)
  else if op == 0b00010 then VSatU(add_bits(x, y), n)
  else if op == 0b00011 then VSatS(add_bits(sx, sy), n)
  else if op == 0b00100 then (if x <_u y then (zeros(64), true) else (sub_bits(x, y), false))
  else if op == 0b00101 then VSatS(sub_bits(sx, sy), n)
  else if op == 0b00110 then (shift_bits_right(add_bits(x, y), get_slice_int(64, n, 0)), false)
  else if op == 0b00111 then (if x <_u y then zeros(64) else 0x0000000000000001, false)
  else if op == 0b01000 then (shift_bits_right(add_bits(add_bits(x, y), 0x0000000000000001), 0x0000000000000001), false)
  else if op == 0b01001 then (shift_bits_right_arith(add_bits(add_bits(sx, sy), 0x0000000000000001), 0x0000000000000001), false)
  else if op == 0b01010 then (if x >_u y then x else y, false)
  else if op == 0b01011 then (if sx >_s sy then x else y, false)
  else if op == 0b01100 then (if x <_u y then x else y, false)
  else if op == 0b01101 then (if sx <_s sy then x else y, false)
  else if op == 0b01110 then (if x == y then ones(64) else zeros(64), false)
  else if op == 0b01111 then (if x >_u y then ones(64) else zeros(64), false)
  else if op == 0b10000 then (if sx >_s sy then ones(64) else zeros(64), false)
  else if op == 0b10001 then (shift_bits_left(x, VAmt(y, n)), false)
  else if op == 0b10010 then (shift_bits_right(x, VAmt(y, n)), false)
  else if op == 0b10011 then (shift_bits_right_arith(sx, VAmt(y, n)), false)
  else {
    let k : bits(64) = VAmt(y, n);
    (or_vec(shift_bits_left(x, k), shift_bits_right(x, sub_bits(get_slice_int(64, n, 0), k))), false)
  }
}

/* A two-operand integer instruction on every `n`-bit element. */
val VBin : (bits(128), bits(128), int, bits(5)) -> (bits(128), bool)
function VBin(a, b, n, op) = {
  var r : bits(128) = zeros(128);
  var sat : bool = false;
  foreach (i from 0 to VLanes(n) - 1) {
    let (x, s) = VIntOp(op, n, VEl(a, n, i), VEl(b, n, i));
    r = VPut(r, n, i, x);
    sat = sat | s
  };
  (r, sat)
}

/* Sets VSCR[SAT] when `s` holds. */
val VSat : bool -> unit
function VSat(s) = if s then VSCR = or_vec(VSCR, 0x00000001)

/* CR6 of a vector compare with Rc = 1: all true, all false. */
val VCR6 : bits(128) -> unit
function VCR6(r) = wCRField(0b110, Bit(r == ones(128)) @ 0b0 @ Bit(r == zeros(128)) @ 0b0)

val VR5 : bits(5) -> bits(7)
function VR5(r) = 0b00 @ r

/* Integer arithmetic, logical, compare, shift and rotate */

union clause ast = VArith : (bits(5), bits(5), bits(5), int, bits(5))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00000000000) = Some(VArith(VD, VA, VB, 8, 0b00000))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00001000000) = Some(VArith(VD, VA, VB, 16, 0b00000))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00010000000) = Some(VArith(VD, VA, VB, 32, 0b00000))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b10000000000) = Some(VArith(VD, VA, VB, 8, 0b00001))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b10001000000) = Some(VArith(VD, VA, VB, 16, 0b00001))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b10010000000) = Some(VArith(VD, VA, VB, 32, 0b00001))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b01000000000) = Some(VArith(VD, VA, VB, 8, 0b00010))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b01001000000) = Some(VArith(VD, VA, VB, 16, 0b00010))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b01010000000) = Some(VArith(VD, VA, VB, 32, 0b00010))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b01100000000) = Some(VArith(VD, VA, VB, 8, 0b00011))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b01101000000) = Some(VArith(VD, VA, VB, 16, 0b00011))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b01110000000) = Some(VArith(VD, VA, VB, 32, 0b00011))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b11000000000) = Some(VArith(VD, VA, VB, 8, 0b00100))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b11001000000) = Some(VArith(VD, VA, VB, 16, 0b00100))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b11010000000) = Some(VArith(VD, VA, VB, 32, 0b00100))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b11100000000) = Some(VArith(VD, VA, VB, 8, 0b00101))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b11101000000) = Some(VArith(VD, VA, VB, 16, 0b00101))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b11110000000) = Some(VArith(VD, VA, VB, 32, 0b00101))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00110000000) = Some(VArith(VD, VA, VB, 32, 0b00110))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b10110000000) = Some(VArith(VD, VA, VB, 32, 0b00111))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b10000000010) = Some(VArith(VD, VA, VB, 8, 0b01000))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b10001000010) = Some(VArith(VD, VA, VB, 16, 0b01000))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b10010000010) = Some(VArith(VD, VA, VB, 32, 0b01000))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b10100000010) = Some(VArith(VD, VA, VB, 8, 0b01001))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b10101000010) = Some(VArith(VD, VA, VB, 16, 0b01001))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b10110000010) = Some(VArith(VD, VA, VB, 32, 0b01001))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00000000010) = Some(VArith(VD, VA, VB, 8, 0b01010))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00001000010) = Some(VArith(VD, VA, VB, 16, 0b01010))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00010000010) = Some(VArith(VD, VA, VB, 32, 0b01010))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00100000010) = Some(VArith(VD, VA, VB, 8, 0b01011))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00101000010) = Some(VArith(VD, VA, VB, 16, 0b01011))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00110000010) = Some(VArith(VD, VA, VB, 32, 0b01011))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b01000000010) = Some(VArith(VD, VA, VB, 8, 0b01100))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b01001000010) = Some(VArith(VD, VA, VB, 16, 0b01100))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b01010000010) = Some(VArith(VD, VA, VB, 32, 0b01100))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b01100000010) = Some(VArith(VD, VA, VB, 8, 0b01101))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b01101000010) = Some(VArith(VD, VA, VB, 16, 0b01101))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b01110000010) = Some(VArith(VD, VA, VB, 32, 0b01101))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00100000100) = Some(VArith(VD, VA, VB, 8, 0b10001))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00101000100) = Some(VArith(VD, VA, VB, 16, 0b10001))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00110000100) = Some(VArith(VD, VA, VB, 32, 0b10001))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b01000000100) = Some(VArith(VD, VA, VB, 8, 0b10010))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b01001000100) = Some(VArith(VD, VA, VB, 16, 0b10010))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b01010000100) = Some(VArith(VD, VA, VB, 32, 0b10010))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b01100000100) = Some(VArith(VD, VA, VB, 8, 0b10011))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b01101000100) = Some(VArith(VD, VA, VB, 16, 0b10011))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b01110000100) = Some(VArith(VD, VA, VB, 32, 0b10011))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00000000100) = Some(VArith(VD, VA, VB, 8, 0b10100))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00001000100) = Some(VArith(VD, VA, VB, 16, 0b10100))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00010000100) = Some(VArith(VD, VA, VB, 32, 0b10100))
function clause execute (VArith(VD, VA, VB, n, op)) = {
  let (r, s) = VBin(rVR(VR5(VA)), rVR(VR5(VB)), n, op);
  wVR(VR5(VD), r);
  VSat(s)
}

union clause ast = VCmpInt : (bits(5), bits(5), bits(5), int, bits(5), bits(1))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ Rc : bits(1) @ 0b0000000110) = Some(VCmpInt(VD, VA, VB, 8, 0b01110, Rc))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ Rc : bits(1) @ 0b0001000110) = Some(VCmpInt(VD, VA, VB, 16, 0b01110, Rc))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ Rc : bits(1) @ 0b0010000110) = Some(VCmpInt(VD, VA, VB, 32, 0b01110, Rc))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ Rc : bits(1) @ 0b1000000110) = Some(VCmpInt(VD, VA, VB, 8, 0b01111, Rc))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ Rc : bits(1) @ 0b1001000110) = Some(VCmpInt(VD, VA, VB, 16, 0b01111, Rc))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ Rc : bits(1) @ 0b1010000110) = Some(VCmpInt(VD, VA, VB, 32, 0b01111, Rc))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ Rc : bits(1) @ 0b1100000110) = Some(VCmpInt(VD, VA, VB, 8, 0b10000, Rc))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ Rc : bits(1) @ 0b1101000110) = Some(VCmpInt(VD, VA, VB, 16, 0b10000, Rc))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ Rc : bits(1) @ 0b1110000110) = Some(VCmpInt(VD, VA, VB, 32, 0b10000, Rc))
function clause execute (VCmpInt(VD, VA, VB, n, op, Rc)) = {
  let (r, _) = VBin(rVR(VR5(VA)), rVR(VR5(VB)), n, op);
  wVR(VR5(VD), r);
  if Rc == 0b1 then VCR6(r)
}

/* op: 0b000 and, 0b001 andc, 0b010 or, 0b011 xor, 0b100 nor. */
val VLogic : (bits(128), bits(128), bits(3)) -> bits(128)
function VLogic(a, b, op) =
  if op == 0b000 then and_vec(a, b)
  else if op == 0b001 then and_vec(a, not_vec(b))
  else if op == 0b010 then or_vec(a, b)
  else if op == 0b011 then xor_vec(a, b)
  else not_vec(or_vec(a, b))

union clause ast = VLogical : (bits(5), bits(5), bits(5), bits(3))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b10000000100) = Some(VLogical(VD, VA, VB, 0b000))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b10001000100) = Some(VLogical(VD, VA, VB, 0b001))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b10010000100) = Some(VLogical(VD, VA, VB, 0b010))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b10011000100) = Some(VLogical(VD, VA, VB, 0b011))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b10100000100) = Some(VLogical(VD, VA, VB, 0b100))
function clause execute (VLogical(VD, VA, VB, op)) = wVR(VR5(VD), VLogic(rVR(VR5(VA)), rVR(VR5(VB)), op))

/* Whole-register shifts: by bits (vsl, vsr, the low 3 bits of element
   15 of vB) and by octets (vslo, vsro, bits 3 to 6 of it). */
union clause ast = VShiftAll : (bits(5), bits(5), bits(5), bool, bool)
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00111000100) = Some(VShiftAll(VD, VA, VB, true, false))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b01011000100) = Some(VShiftAll(VD, VA, VB, false, false))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b10000001100) = Some(VShiftAll(VD, VA, VB, true, true))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b10001001100) = Some(VShiftAll(VD, VA, VB, false, true))
function clause execute (VShiftAll(VD, VA, VB, left, octets)) = {
  let b : bits(128) = rVR(VR5(VB));
  let k : bits(128) = if octets then zero_extend(b[6 .. 3] @ 0b000, 128) else zero_extend(b[2 .. 0], 128);
  let a : bits(128) = rVR(VR5(VA));
  wVR(VR5(VD), if left then shift_bits_left(a, k) else shift_bits_right(a, k))
}

/* Merge, splat, permute, select and shift by octets */

/* vmrgh and vmrgl: elements of the high (or low) halves of vA and vB,
   interleaved. */
union clause ast = VMerge : (bits(5), bits(5), bits(5), int, bool)
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00000001100) = Some(VMerge(VD, VA, VB, 8, true))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00001001100) = Some(VMerge(VD, VA, VB, 16, true))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00010001100) = Some(VMerge(VD, VA, VB, 32, true))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00100001100) = Some(VMerge(VD, VA, VB, 8, false))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00101001100) = Some(VMerge(VD, VA, VB, 16, false))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00110001100) = Some(VMerge(VD, VA, VB, 32, false))
function clause execute (VMerge(VD, VA, VB, n, high)) = {
  let a : bits(128) = rVR(VR5(VA));
  let b : bits(128) = rVR(VR5(VB));
  let half : int = VLanes(2 * n);
  let base : int = if high then 0 else half;
  var r : bits(128) = zeros(128);
  foreach (i from 0 to half - 1) {
    r = VPut(r, n, 2 * i, VEl(a, n, base + i));
    r = VPut(r, n, 2 * i + 1, VEl(b, n, base + i))
  };
  wVR(VR5(VD), r)
}

union clause ast = VSplat : (bits(5), bits(5), bits(5), int)
function clause decode (0b000100 @ VD : bits(5) @ UIMM : bits(5) @ VB : bits(5) @ 0b01000001100) = Some(VSplat(VD, UIMM, VB, 8))
function clause decode (0b000100 @ VD : bits(5) @ UIMM : bits(5) @ VB : bits(5) @ 0b01001001100) = Some(VSplat(VD, UIMM, VB, 16))
function clause decode (0b000100 @ VD : bits(5) @ UIMM : bits(5) @ VB : bits(5) @ 0b01010001100) = Some(VSplat(VD, UIMM, VB, 32))
function clause execute (VSplat(VD, UIMM, VB, n)) = {
  let b : bits(128) = rVR(VR5(VB));
  let i : int = if n == 8 then unsigned(UIMM[3 .. 0]) else if n == 16 then unsigned(UIMM[2 .. 0]) else unsigned(UIMM[1 .. 0]);
  let x : bits(64) = VEl(b, n, i);
  var r : bits(128) = zeros(128);
  foreach (j from 0 to VLanes(n) - 1) {
    r = VPut(r, n, j, x)
  };
  wVR(VR5(VD), r)
}

union clause ast = VSplatImm : (bits(5), bits(5), int)
function clause decode (0b000100 @ VD : bits(5) @ SIMM : bits(5) @ 0b00000 @ 0b01100001100) = Some(VSplatImm(VD, SIMM, 8))
function clause decode (0b000100 @ VD : bits(5) @ SIMM : bits(5) @ 0b00000 @ 0b01101001100) = Some(VSplatImm(VD, SIMM, 16))
function clause decode (0b000100 @ VD : bits(5) @ SIMM : bits(5) @ 0b00000 @ 0b01110001100) = Some(VSplatImm(VD, SIMM, 32))
function clause execute (VSplatImm(VD, SIMM, n)) = {
  let x : bits(64) = sign_extend(SIMM, 64);
  var r : bits(128) = zeros(128);
  foreach (j from 0 to VLanes(n) - 1) {
    r = VPut(r, n, j, x)
  };
  wVR(VR5(VD), r)
}

/* Byte `k` (0 to 31) of vA || vB, `k` known only at run time. */
val VByteOf : (bits(128), bits(128), bits(5)) -> bits(8)
function VByteOf(a, b, k) = {
  let s : bits(128) = zero_extend(k[3 .. 0] @ 0b000, 128);
  let x : bits(128) = if k[4] == bitzero then a else b;
  shift_bits_left(x, s)[127 .. 120]
}

val VPermute : (bits(128), bits(128), bits(128)) -> bits(128)
function VPermute(a, b, c) = {
  var r : bits(128) = zeros(128);
  foreach (i from 0 to 15) {
    r = VPut(r, 8, i, zero_extend(VByteOf(a, b, slice(c, 120 - 8 * i, 5)), 64))
  };
  r
}

union clause ast = VPerm : (bits(5), bits(5), bits(5), bits(5))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ VC : bits(5) @ 0b101011) = Some(VPerm(VD, VA, VB, VC))
function clause execute (VPerm(VD, VA, VB, VC)) =
  wVR(VR5(VD), VPermute(rVR(VR5(VA)), rVR(VR5(VB)), rVR(VR5(VC))))

union clause ast = VSel : (bits(5), bits(5), bits(5), bits(5))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ VC : bits(5) @ 0b101010) = Some(VSel(VD, VA, VB, VC))
function clause execute (VSel(VD, VA, VB, VC)) = {
  let c : bits(128) = rVR(VR5(VC));
  wVR(VR5(VD), or_vec(and_vec(rVR(VR5(VB)), c), and_vec(rVR(VR5(VA)), not_vec(c))))
}

/* vsldoi: bytes SH to SH + 15 of vA || vB. */
val VShiftOctets : (bits(128), bits(128), int) -> bits(128)
function VShiftOctets(a, b, sh) =
  if sh == 0 then a
  else or_vec(shift_bits_left(a, get_slice_int(128, 8 * sh, 0)), shift_bits_right(b, get_slice_int(128, 128 - 8 * sh, 0)))

union clause ast = VSldoi : (bits(5), bits(5), bits(5), bits(4))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b0 @ SH : bits(4) @ 0b101100) = Some(VSldoi(VD, VA, VB, SH))
function clause execute (VSldoi(VD, VA, VB, SH)) =
  wVR(VR5(VD), VShiftOctets(rVR(VR5(VA)), rVR(VR5(VB)), unsigned(SH)))

/* Pack and unpack */

/* Packs the `2m`-bit elements of vA then vB into `m`-bit ones: kind 0
   truncates, 1 unsigned to unsigned saturating, 2 signed to signed, 3
   signed to unsigned. */
val VPackOf : (bits(128), bits(128), int, bits(2)) -> (bits(128), bool)
function VPackOf(a, b, m, kind) = {
  let w : int = 2 * m;
  let k : int = VLanes(w);
  var r : bits(128) = zeros(128);
  var sat : bool = false;
  foreach (i from 0 to 2 * k - 1) {
    let x : bits(64) = if i < k then VEl(a, w, i) else VEl(b, w, i - k);
    let (y, s) =
      if kind == 0b00 then (x, false)
      else if kind == 0b01 then VSatU(x, m)
      else if kind == 0b10 then VSatS(VSx(x, w), m)
      else VSatSU(VSx(x, w), m);
    r = VPut(r, m, i, y);
    sat = sat | s
  };
  (r, sat)
}

union clause ast = VPack : (bits(5), bits(5), bits(5), int, bits(2))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00000001110) = Some(VPack(VD, VA, VB, 8, 0b00))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00001001110) = Some(VPack(VD, VA, VB, 16, 0b00))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00010001110) = Some(VPack(VD, VA, VB, 8, 0b01))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00011001110) = Some(VPack(VD, VA, VB, 16, 0b01))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00110001110) = Some(VPack(VD, VA, VB, 8, 0b10))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00111001110) = Some(VPack(VD, VA, VB, 16, 0b10))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00100001110) = Some(VPack(VD, VA, VB, 8, 0b11))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00101001110) = Some(VPack(VD, VA, VB, 16, 0b11))
function clause execute (VPack(VD, VA, VB, m, kind)) = {
  let (r, s) = VPackOf(rVR(VR5(VA)), rVR(VR5(VB)), m, kind);
  wVR(VR5(VD), r);
  VSat(s)
}

/* vpkpx: each word of vA then vB as a 1:5:5:5 pixel. */
union clause ast = VPkpx : (bits(5), bits(5), bits(5))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b01100001110) = Some(VPkpx(VD, VA, VB))
function clause execute (VPkpx(VD, VA, VB)) = {
  let a : bits(128) = rVR(VR5(VA));
  let b : bits(128) = rVR(VR5(VB));
  var r : bits(128) = zeros(128);
  foreach (i from 0 to 7) {
    let w : bits(64) = if i < 4 then VEl(a, 32, i) else VEl(b, 32, i - 4);
    r = VPut(r, 16, i, zero_extend(w[24 .. 24] @ w[23 .. 19] @ w[15 .. 11] @ w[7 .. 3], 64))
  };
  wVR(VR5(VD), r)
}

/* vupkh and vupkl: the high (or low) `n`-bit elements of vB, sign
   extended to `2n` bits. */
union clause ast = VUnpack : (bits(5), bits(5), int, bool)
function clause decode (0b000100 @ VD : bits(5) @ 0b00000 @ VB : bits(5) @ 0b01000001110) = Some(VUnpack(VD, VB, 8, true))
function clause decode (0b000100 @ VD : bits(5) @ 0b00000 @ VB : bits(5) @ 0b01001001110) = Some(VUnpack(VD, VB, 16, true))
function clause decode (0b000100 @ VD : bits(5) @ 0b00000 @ VB : bits(5) @ 0b01010001110) = Some(VUnpack(VD, VB, 8, false))
function clause decode (0b000100 @ VD : bits(5) @ 0b00000 @ VB : bits(5) @ 0b01011001110) = Some(VUnpack(VD, VB, 16, false))
function clause execute (VUnpack(VD, VB, n, high)) = {
  let b : bits(128) = rVR(VR5(VB));
  let k : int = VLanes(2 * n);
  let base : int = if high then 0 else k;
  var r : bits(128) = zeros(128);
  foreach (i from 0 to k - 1) {
    r = VPut(r, 2 * n, i, VSx(VEl(b, n, base + i), n))
  };
  wVR(VR5(VD), r)
}

/* vupkhpx and vupklpx: 1:5:5:5 pixels to 8:8:8:8, the first channel the
   sign extension of the 1-bit one. */
union clause ast = VUnpackPx : (bits(5), bits(5), bool)
function clause decode (0b000100 @ VD : bits(5) @ 0b00000 @ VB : bits(5) @ 0b01101001110) = Some(VUnpackPx(VD, VB, true))
function clause decode (0b000100 @ VD : bits(5) @ 0b00000 @ VB : bits(5) @ 0b01111001110) = Some(VUnpackPx(VD, VB, false))
function clause execute (VUnpackPx(VD, VB, high)) = {
  let b : bits(128) = rVR(VR5(VB));
  let base : int = if high then 0 else 4;
  var r : bits(128) = zeros(128);
  foreach (i from 0 to 3) {
    let h : bits(64) = VEl(b, 16, base + i);
    r = VPut(r, 32, i, zero_extend(sign_extend(h[15 .. 15], 8) @ 0b000 @ h[14 .. 10] @ 0b000 @ h[9 .. 5] @ 0b000 @ h[4 .. 0], 64))
  };
  wVR(VR5(VD), r)
}

/* Multiply and multiply-sum */

/* vmule and vmulo: the even (or odd) `n`-bit elements multiplied to
   `2n` bits. */
union clause ast = VMulEO : (bits(5), bits(5), bits(5), int, bool, bool)
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b01000001000) = Some(VMulEO(VD, VA, VB, 8, true, false))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b01001001000) = Some(VMulEO(VD, VA, VB, 16, true, false))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b01100001000) = Some(VMulEO(VD, VA, VB, 8, true, true))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b01101001000) = Some(VMulEO(VD, VA, VB, 16, true, true))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00000001000) = Some(VMulEO(VD, VA, VB, 8, false, false))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00001001000) = Some(VMulEO(VD, VA, VB, 16, false, false))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00100001000) = Some(VMulEO(VD, VA, VB, 8, false, true))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b00101001000) = Some(VMulEO(VD, VA, VB, 16, false, true))
function clause execute (VMulEO(VD, VA, VB, n, even, signed)) = {
  let a : bits(128) = rVR(VR5(VA));
  let b : bits(128) = rVR(VR5(VB));
  let off : int = if even then 0 else 1;
  var r : bits(128) = zeros(128);
  foreach (i from 0 to VLanes(2 * n) - 1) {
    let x : bits(64) = VEl(a, n, 2 * i + off);
    let y : bits(64) = VEl(b, n, 2 * i + off);
    let p : bits(64) = if signed then mult_bits(VSx(x, n), VSx(y, n)) else mult_bits(x, y);
    r = VPut(r, 2 * n, i, p)
  };
  wVR(VR5(VD), r)
}

/* vmhaddshs, vmhraddshs and vmladduhm, on halfwords. */
union clause ast = VMulHalf : (bits(5), bits(5), bits(5), bits(5), bits(2))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ VC : bits(5) @ 0b100000) = Some(VMulHalf(VD, VA, VB, VC, 0b00))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ VC : bits(5) @ 0b100001) = Some(VMulHalf(VD, VA, VB, VC, 0b01))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ VC : bits(5) @ 0b100010) = Some(VMulHalf(VD, VA, VB, VC, 0b10))
function clause execute (VMulHalf(VD, VA, VB, VC, op)) = {
  let a : bits(128) = rVR(VR5(VA));
  let b : bits(128) = rVR(VR5(VB));
  let c : bits(128) = rVR(VR5(VC));
  var r : bits(128) = zeros(128);
  var sat : bool = false;
  foreach (i from 0 to 7) {
    let x : bits(64) = VEl(a, 16, i);
    let y : bits(64) = VEl(b, 16, i);
    let z : bits(64) = VEl(c, 16, i);
    if op == 0b10 then r = VPut(r, 16, i, add_bits(mult_bits(x, y), z))
    else {
      let p : bits(64) = mult_bits(VSx(x, 16), VSx(y, 16));
      let q : bits(64) = if op == 0b01 then add_bits(p, 0x0000000000004000) else p;
      let (t, s) = VSatS(add_bits(shift_bits_right_arith(q, 0x000000000000000F), VSx(z, 16)), 16);
      r = VPut(r, 16, i, t);
      sat = sat | s
    }
  };
  wVR(VR5(VD), r);
  VSat(sat)
}

/* vmsum: per word, the products of the `n`-bit elements in it plus the
   word of vC. kind: 0 unsigned modulo, 1 unsigned saturating, 2 signed
   modulo, 3 signed saturating, 4 signed vA times unsigned vB modulo. */
union clause ast = VMsum : (bits(5), bits(5), bits(5), bits(5), int, bits(3))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ VC : bits(5) @ 0b100100) = Some(VMsum(VD, VA, VB, VC, 8, 0b000))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ VC : bits(5) @ 0b100101) = Some(VMsum(VD, VA, VB, VC, 8, 0b100))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ VC : bits(5) @ 0b100110) = Some(VMsum(VD, VA, VB, VC, 16, 0b000))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ VC : bits(5) @ 0b100111) = Some(VMsum(VD, VA, VB, VC, 16, 0b001))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ VC : bits(5) @ 0b101000) = Some(VMsum(VD, VA, VB, VC, 16, 0b010))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ VC : bits(5) @ 0b101001) = Some(VMsum(VD, VA, VB, VC, 16, 0b011))
function clause execute (VMsum(VD, VA, VB, VC, n, kind)) = {
  let a : bits(128) = rVR(VR5(VA));
  let b : bits(128) = rVR(VR5(VB));
  let c : bits(128) = rVR(VR5(VC));
  let per : int = if n == 8 then 4 else 2;
  var r : bits(128) = zeros(128);
  var sat : bool = false;
  foreach (i from 0 to 3) {
    let cw : bits(64) = VEl(c, 32, i);
    var t : bits(64) = if kind == 0b000 | kind == 0b001 then cw else VSx(cw, 32);
    foreach (j from 0 to per - 1) {
      let x : bits(64) = VEl(a, n, per * i + j);
      let y : bits(64) = VEl(b, n, per * i + j);
      let p : bits(64) =
        if kind == 0b000 | kind == 0b001 then mult_bits(x, y)
        else if kind == 0b100 then mult_bits(VSx(x, n), y)
        else mult_bits(VSx(x, n), VSx(y, n));
      t = add_bits(t, p)
    };
    let (u, s) =
      if kind == 0b001 then VSatU(t, 32)
      else if kind == 0b011 then VSatS(t, 32)
      else (t, false);
    r = VPut(r, 32, i, u);
    sat = sat | s
  };
  wVR(VR5(VD), r);
  VSat(sat)
}

/* vsum4ubs, vsum4sbs and vsum4shs: per word, the `n`-bit elements of vA
   in it plus the word of vB, saturated. */
union clause ast = VSum4 : (bits(5), bits(5), bits(5), int, bool)
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b11000001000) = Some(VSum4(VD, VA, VB, 8, false))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b11100001000) = Some(VSum4(VD, VA, VB, 8, true))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b11001001000) = Some(VSum4(VD, VA, VB, 16, true))
function clause execute (VSum4(VD, VA, VB, n, signed)) = {
  let a : bits(128) = rVR(VR5(VA));
  let b : bits(128) = rVR(VR5(VB));
  let per : int = if n == 8 then 4 else 2;
  var r : bits(128) = zeros(128);
  var sat : bool = false;
  foreach (i from 0 to 3) {
    let bw : bits(64) = VEl(b, 32, i);
    var t : bits(64) = if signed then VSx(bw, 32) else bw;
    foreach (j from 0 to per - 1) {
      let x : bits(64) = VEl(a, n, per * i + j);
      t = add_bits(t, if signed then VSx(x, n) else x)
    };
    let (u, s) = if signed then VSatS(t, 32) else VSatU(t, 32);
    r = VPut(r, 32, i, u);
    sat = sat | s
  };
  wVR(VR5(VD), r);
  VSat(sat)
}

/* vsum2sws (pairs of words into words 1 and 3) and vsumsws (all four into
   word 3), signed and saturated; the other words are 0. */
union clause ast = VSumWords : (bits(5), bits(5), bits(5), bool)
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b11010001000) = Some(VSumWords(VD, VA, VB, false))
function clause decode (0b000100 @ VD : bits(5) @ VA : bits(5) @ VB : bits(5) @ 0b11110001000) = Some(VSumWords(VD, VA, VB, true))
function clause execute (VSumWords(VD, VA, VB, all)) = {
  let a : bits(128) = rVR(VR5(VA));
  let b : bits(128) = rVR(VR5(VB));
  var r : bits(128) = zeros(128);
  var sat : bool = false;
  if all then {
    var t : bits(64) = VSx(VEl(b, 32, 3), 32);
    foreach (j from 0 to 3) {
      t = add_bits(t, VSx(VEl(a, 32, j), 32))
    };
    let (u, s) = VSatS(t, 32);
    r = VPut(r, 32, 3, u);
    sat = s
  } else {
    foreach (i from 0 to 1) {
      let t : bits(64) = add_bits(add_bits(VSx(VEl(a, 32, 2 * i), 32), VSx(VEl(a, 32, 2 * i + 1), 32)), VSx(VEl(b, 32, 2 * i + 1), 32));
      let (u, s) = VSatS(t, 32);
      r = VPut(r, 32, 2 * i + 1, u);
      sat = sat | s
    }
  };
  wVR(VR5(VD), r);
  VSat(sat)
}

/* VSCR moves */

union clause ast = Mfvscr : bits(5)
function clause decode (0b000100 @ VD : bits(5) @ 0b00000 @ 0b00000 @ 0b11000000100) = Some(Mfvscr(VD))
function clause execute (Mfvscr(VD)) = wVR(VR5(VD), zero_extend(VSCR, 128))

union clause ast = Mtvscr : bits(5)
function clause decode (0b000100 @ 0b00000 @ 0b00000 @ VB : bits(5) @ 0b11001000100) = Some(Mtvscr(VB))
function clause execute (Mtvscr(VB)) = VSCR = and_vec(rVR(VR5(VB))[31 .. 0], 0x00010001)

/* Loads and stores */

/* The effective address of an X-form vector access. */
val VEA : (bits(5), bits(5)) -> bits(64)
function VEA(RA, RB) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  EA(add_bits(b, rGPR(RB)))
}

val VAlign : (bits(64), bits(64)) -> bits(64)
function VAlign(ea, m) = and_vec(ea, not_vec(m))

/* lvx, lvxl and the element loads, which load the aligned quadword. */
val VLoadQ : (bits(7), bits(64)) -> unit
function VLoadQ(VD, ea) = wVR(VD, MEMr(VAlign(ea, 0x000000000000000F), 16))

val VStoreQ : (bits(7), bits(64)) -> unit
function VStoreQ(VS, ea) = MEMw(VAlign(ea, 0x000000000000000F), 16, rVR(VS))

/* stvebx, stvehx and stvewx: the element at the address's position. */
val VStoreEl : (bits(7), bits(64), int) -> unit
function VStoreEl(VS, ea, size) = {
  let a : bits(64) = VAlign(ea, get_slice_int(64, size - 1, 0));
  let k : bits(128) = zero_extend(a[3 .. 0] @ 0b000, 128);
  let v : bits(128) = shift_bits_left(rVR(VS), k);
  if size == 1 then MEMw(a, 1, v[127 .. 120])
  else if size == 2 then MEMw(a, 2, v[127 .. 112])
  else MEMw(a, 4, v[127 .. 96])
}

/* lvsl and lvsr: the permute control for a shift by the address's low
   4 bits. */
val VShiftCtl : (bits(64), bool) -> bits(128)
function VShiftCtl(ea, left) = {
  let sh : bits(8) = zero_extend(ea[3 .. 0], 8);
  let s0 : bits(8) = if left then sh else sub_bits(0x10, sh);
  var r : bits(128) = zeros(128);
  foreach (i from 0 to 15) {
    r = VPut(r, 8, i, zero_extend(add_bits(s0, get_slice_int(8, i, 0)), 64))
  };
  r
}

/* lvlx: the bytes from the address to the end of its quadword, at the
   left; lvrx: the bytes from the start of the quadword to the address, at
   the right (no load when the address is aligned). */
val VLoadLR : (bits(7), bits(64), bool) -> unit
function VLoadLR(VD, ea, left) = {
  let q : bits(64) = VAlign(ea, 0x000000000000000F);
  let k : bits(128) = zero_extend(ea[3 .. 0] @ 0b000, 128);
  if left then wVR(VD, shift_bits_left(MEMr(q, 16), k))
  else if ea[3 .. 0] == 0x0 then wVR(VD, zeros(128))
  else wVR(VD, shift_bits_right(MEMr(q, 16), sub_bits(0x00000000000000000000000000000080, k)))
}

/* stvlx: the left bytes of vS to the address up to the end of its
   quadword; stvrx: the right bytes of vS from the start of the quadword
   up to the address. One byte store each, so no other byte is written. */
val VStoreLR : (bits(7), bits(64), bool) -> unit
function VStoreLR(VS, ea, left) = {
  let q : bits(64) = VAlign(ea, 0x000000000000000F);
  let e : bits(4) = ea[3 .. 0];
  let v : bits(128) = rVR(VS);
  foreach (j from 0 to 15) {
    let jb : bits(4) = get_slice_int(4, j, 0);
    let on : bool = if left then not_bool(jb <_u e) else jb <_u e;
    let k : bits(128) = zero_extend(sub_bits(jb, e) @ 0b000, 128);
    if on then MEMw(add_bits(q, get_slice_int(64, j, 0)), 1, shift_bits_left(v, k)[127 .. 120])
  }
}

/* kind: 0 the quadword, 1 lvsl, 2 lvsr, 3 lvlx, 4 lvrx. */
val VLoadKind : (bits(7), bits(64), bits(3)) -> unit
function VLoadKind(VD, ea, kind) =
  if kind == 0b000 then VLoadQ(VD, ea)
  else if kind == 0b001 then wVR(VD, VShiftCtl(ea, true))
  else if kind == 0b010 then wVR(VD, VShiftCtl(ea, false))
  else VLoadLR(VD, ea, kind == 0b011)

union clause ast = VLoad : (bits(5), bits(5), bits(5), bits(3))
function clause decode (0b011111 @ VD : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0001100111 @ 0b0) = Some(VLoad(VD, RA, RB, 0b000))
function clause decode (0b011111 @ VD : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0101100111 @ 0b0) = Some(VLoad(VD, RA, RB, 0b000))
function clause decode (0b011111 @ VD : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0000000111 @ 0b0) = Some(VLoad(VD, RA, RB, 0b000))
function clause decode (0b011111 @ VD : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0000100111 @ 0b0) = Some(VLoad(VD, RA, RB, 0b000))
function clause decode (0b011111 @ VD : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0001000111 @ 0b0) = Some(VLoad(VD, RA, RB, 0b000))
function clause decode (0b011111 @ VD : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0000000110 @ 0b0) = Some(VLoad(VD, RA, RB, 0b001))
function clause decode (0b011111 @ VD : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0000100110 @ 0b0) = Some(VLoad(VD, RA, RB, 0b010))
function clause decode (0b011111 @ VD : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1000000111 @ 0b0) = Some(VLoad(VD, RA, RB, 0b011))
function clause decode (0b011111 @ VD : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1100000111 @ 0b0) = Some(VLoad(VD, RA, RB, 0b011))
function clause decode (0b011111 @ VD : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1000100111 @ 0b0) = Some(VLoad(VD, RA, RB, 0b100))
function clause decode (0b011111 @ VD : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1100100111 @ 0b0) = Some(VLoad(VD, RA, RB, 0b100))
function clause execute (VLoad(VD, RA, RB, kind)) = VLoadKind(VR5(VD), VEA(RA, RB), kind)

/* kind: 0 the quadword, 1 byte, 2 halfword, 3 word, 4 stvlx, 5 stvrx. */
val VStoreKind : (bits(7), bits(64), bits(3)) -> unit
function VStoreKind(VS, ea, kind) =
  if kind == 0b000 then VStoreQ(VS, ea)
  else if kind == 0b001 then VStoreEl(VS, ea, 1)
  else if kind == 0b010 then VStoreEl(VS, ea, 2)
  else if kind == 0b011 then VStoreEl(VS, ea, 4)
  else VStoreLR(VS, ea, kind == 0b100)

union clause ast = VStore : (bits(5), bits(5), bits(5), bits(3))
function clause decode (0b011111 @ VS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0011100111 @ 0b0) = Some(VStore(VS, RA, RB, 0b000))
function clause decode (0b011111 @ VS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0111100111 @ 0b0) = Some(VStore(VS, RA, RB, 0b000))
function clause decode (0b011111 @ VS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0010000111 @ 0b0) = Some(VStore(VS, RA, RB, 0b001))
function clause decode (0b011111 @ VS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0010100111 @ 0b0) = Some(VStore(VS, RA, RB, 0b010))
function clause decode (0b011111 @ VS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0011000111 @ 0b0) = Some(VStore(VS, RA, RB, 0b011))
function clause decode (0b011111 @ VS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1010000111 @ 0b0) = Some(VStore(VS, RA, RB, 0b100))
function clause decode (0b011111 @ VS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1110000111 @ 0b0) = Some(VStore(VS, RA, RB, 0b100))
function clause decode (0b011111 @ VS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1010100111 @ 0b0) = Some(VStore(VS, RA, RB, 0b101))
function clause decode (0b011111 @ VS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1110100111 @ 0b0) = Some(VStore(VS, RA, RB, 0b101))
function clause execute (VStore(VS, RA, RB, kind)) = VStoreKind(VR5(VS), VEA(RA, RB), kind)

