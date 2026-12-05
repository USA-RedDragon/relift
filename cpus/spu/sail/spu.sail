/* The SPU's memory, constant-formation, integer, logical, shift and
rotate instructions (SPU ISA 1.2 chapters 3 to 6): relift's own model,
MIT, written from IBM's Synergistic Processor Unit Instruction Set
Architecture, Version 1.2. Each clause cites the ISA's page.

Formats (ISA bit 0 is the word's most significant bit):
  RR   op(11) RB(7) RA(7) RT(7)
  RRR  op(4)  RT(7) RB(7) RA(7) RC(7)
  RI7  op(11) I7(7) RA(7) RT(7)
  RI10 op(8)  I10(10) RA(7) RT(7)
  RI16 op(9)  I16(16) RT(7)
  RI18 op(7)  I18(18) RT(7)

Where the ISA text needs reading:
- `rotqbybi` (page 133) takes its count from bits 24 to 28 of the
  preferred slot and rotates by it modulo 16 (the RTL's `b + s - 16`
  is only an index for counts below 16; a rotation by 16 is none).
- The instructions whose RB field the ISA marks unused (clz, cntb, the
  form-select-mask and gather instructions, sign extensions, orx) decode
  with any value there. */

val mults_vec = "mults_vec" : forall 'n . (bits('n), bits('n)) -> bits(2 * 'n)
val mult_vec = "mult_vec" : forall 'n . (bits('n), bits('n)) -> bits(2 * 'n)

scattered union ast

val execute : ast -> unit
scattered function execute

val decode : bits(32) -> option(ast)
scattered function decode

/* Memory: load and store quadword (pages 32 to 39) */

union clause ast = Lqd : (bits(10), bits(7), bits(7))
function clause decode (0b00110100 @ I10 : bits(10) @ RA : bits(7) @ RT : bits(7)) = Some(Lqd(I10, RA, RT))
function clause execute (Lqd(I10, RA, RT)) = {
  let o : bits(32) = EXTS(I10 @ 0b0000);
  wGPR(RT, LSr(LSAddr(add_bits(o, Pref(rGPR(RA))))))
}

union clause ast = Lqx : (bits(7), bits(7), bits(7))
function clause decode (0b00111000100 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(Lqx(RB, RA, RT))
function clause execute (Lqx(RB, RA, RT)) =
  wGPR(RT, LSr(LSAddr(add_bits(Pref(rGPR(RA)), Pref(rGPR(RB))))))

union clause ast = Lqa : (bits(16), bits(7))
function clause decode (0b001100001 @ I16 : bits(16) @ RT : bits(7)) = Some(Lqa(I16, RT))
function clause execute (Lqa(I16, RT)) = {
  let o : bits(32) = EXTS(I16 @ 0b00);
  wGPR(RT, LSr(LSAddr(o)))
}

union clause ast = Lqr : (bits(16), bits(7))
function clause decode (0b001100111 @ I16 : bits(16) @ RT : bits(7)) = Some(Lqr(I16, RT))
function clause execute (Lqr(I16, RT)) = {
  let o : bits(32) = EXTS(I16 @ 0b00);
  wGPR(RT, LSr(LSAddr(add_bits(o, CIA))))
}

union clause ast = Stqd : (bits(10), bits(7), bits(7))
function clause decode (0b00100100 @ I10 : bits(10) @ RA : bits(7) @ RT : bits(7)) = Some(Stqd(I10, RA, RT))
function clause execute (Stqd(I10, RA, RT)) = {
  let o : bits(32) = EXTS(I10 @ 0b0000);
  LSw(LSAddr(add_bits(o, Pref(rGPR(RA)))), rGPR(RT))
}

union clause ast = Stqx : (bits(7), bits(7), bits(7))
function clause decode (0b00101000100 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(Stqx(RB, RA, RT))
function clause execute (Stqx(RB, RA, RT)) =
  LSw(LSAddr(add_bits(Pref(rGPR(RA)), Pref(rGPR(RB)))), rGPR(RT))

union clause ast = Stqa : (bits(16), bits(7))
function clause decode (0b001000001 @ I16 : bits(16) @ RT : bits(7)) = Some(Stqa(I16, RT))
function clause execute (Stqa(I16, RT)) = {
  let o : bits(32) = EXTS(I16 @ 0b00);
  LSw(LSAddr(o), rGPR(RT))
}

union clause ast = Stqr : (bits(16), bits(7))
function clause decode (0b001000111 @ I16 : bits(16) @ RT : bits(7)) = Some(Stqr(I16, RT))
function clause execute (Stqr(I16, RT)) = {
  let o : bits(32) = EXTS(I16 @ 0b00);
  LSw(LSAddr(add_bits(o, CIA)), rGPR(RT))
}

/* Generate controls for insertion (pages 40 to 47): the shufb control
   that inserts an element of `n` bytes from RB's preferred slot at the
   byte address `t` (masked to the element) of RA. */
/* The element bytes the ISA inserts: 0x03 (byte), 0x0203 (halfword),
   0x00010203 (word), 0x0001020304050607 (doubleword). */
val InsByte : (int, int) -> bits(64)
function InsByte(n, j) = if n == 8 then get_slice_int(64, j, 0) else get_slice_int(64, 4 - n + j, 0)

/* Elements of `n` bytes in a quadword. */
val Slots : int -> int
function Slots(n) = if n == 1 then 16 else if n == 2 then 8 else if n == 4 then 4 else 2

val GenControls : (bits(32), int) -> bits(128)
function GenControls(a, n) = {
  let t : bits(32) = and_vec(a, get_slice_int(32, 16 - n, 0));
  var r : bits(128) = 0x101112131415161718191A1B1C1D1E1F;
  foreach (k from 0 to Slots(n) - 1) {
    if t == get_slice_int(32, n * k, 0) then {
      foreach (j from 0 to n - 1) {
        r = Put(r, 8, n * k + j, InsByte(n, j))
      }
    }
  };
  r
}

union clause ast = GenCtlD : (bits(7), bits(7), bits(7), int)
function clause decode (0b00111110100 @ I7 : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(GenCtlD(I7, RA, RT, 1))
function clause decode (0b00111110101 @ I7 : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(GenCtlD(I7, RA, RT, 2))
function clause decode (0b00111110110 @ I7 : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(GenCtlD(I7, RA, RT, 4))
function clause decode (0b00111110111 @ I7 : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(GenCtlD(I7, RA, RT, 8))
function clause execute (GenCtlD(I7, RA, RT, n)) = {
  let o : bits(32) = EXTS(I7);
  wGPR(RT, GenControls(add_bits(Pref(rGPR(RA)), o), n))
}

union clause ast = GenCtlX : (bits(7), bits(7), bits(7), int)
function clause decode (0b00111010100 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(GenCtlX(RB, RA, RT, 1))
function clause decode (0b00111010101 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(GenCtlX(RB, RA, RT, 2))
function clause decode (0b00111010110 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(GenCtlX(RB, RA, RT, 4))
function clause decode (0b00111010111 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(GenCtlX(RB, RA, RT, 8))
function clause execute (GenCtlX(RB, RA, RT, n)) =
  wGPR(RT, GenControls(add_bits(Pref(rGPR(RA)), Pref(rGPR(RB))), n))

/* Constant formation (pages 50 to 55) */

union clause ast = Ilh : (bits(16), bits(7))
function clause decode (0b010000011 @ I16 : bits(16) @ RT : bits(7)) = Some(Ilh(I16, RT))
function clause execute (Ilh(I16, RT)) = wGPR(RT, Splat(zero_extend(I16, 64), 16))

union clause ast = Ilhu : (bits(16), bits(7))
function clause decode (0b010000010 @ I16 : bits(16) @ RT : bits(7)) = Some(Ilhu(I16, RT))
function clause execute (Ilhu(I16, RT)) = wGPR(RT, Splat(zero_extend(I16 @ 0x0000, 64), 32))

union clause ast = Il : (bits(16), bits(7))
function clause decode (0b010000001 @ I16 : bits(16) @ RT : bits(7)) = Some(Il(I16, RT))
function clause execute (Il(I16, RT)) = wGPR(RT, Splat(sign_extend(I16, 64), 32))

union clause ast = Ila : (bits(18), bits(7))
function clause decode (0b0100001 @ I18 : bits(18) @ RT : bits(7)) = Some(Ila(I18, RT))
function clause execute (Ila(I18, RT)) = wGPR(RT, Splat(zero_extend(I18, 64), 32))

union clause ast = Iohl : (bits(16), bits(7))
function clause decode (0b011000001 @ I16 : bits(16) @ RT : bits(7)) = Some(Iohl(I16, RT))
function clause execute (Iohl(I16, RT)) = wGPR(RT, or_vec(rGPR(RT), Splat(zero_extend(I16, 64), 32)))

/* A mask of `n`-bit elements from the bits of `s`, its most significant
   bit for element 0: all ones where the bit is 1. */
val SelectMask : (bits(16), int) -> bits(128)
function SelectMask(s, n) = {
  var r : bits(128) = zeros(128);
  foreach (i from 0 to Lanes(n) - 1) {
    r = Put(r, n, i, sign_extend(slice(s, Lanes(n) - 1 - i, 1), 64))
  };
  r
}

union clause ast = Fsmbi : (bits(16), bits(7))
function clause decode (0b001100101 @ I16 : bits(16) @ RT : bits(7)) = Some(Fsmbi(I16, RT))
function clause execute (Fsmbi(I16, RT)) = wGPR(RT, SelectMask(I16, 8))

/* Integer and logical, element-wise (pages 58 to 114) */

/* The carry-in of the extended forms: the element's least significant
   bit of RT. */
val Cin : bits(64) -> bits(64)
function Cin(t) = and_vec(t, 0x0000000000000001)

/* The signed halfword `h` (0 the high one) of a word element. */
val Hs : (bits(64), int) -> bits(32)
function Hs(x, h) = sign_extend(slice(x, 16 * (1 - h), 16), 32)

/* The unsigned halfword `h` of a word element. */
val Hu : (bits(64), int) -> bits(32)
function Hu(x, h) = zero_extend(slice(x, 16 * (1 - h), 16), 32)

/* The low 32 bits of a 64-bit product, as an element. */
val Lo : bits(64) -> bits(64)
function Lo(p) = zero_extend(p[31 .. 0], 64)

/* One element of an `n`-bit operation on `x` (RA), `y` (RB or the
   immediate) and `t` (RT's old element). */
val ElemOp : (bits(6), int, bits(64), bits(64), bits(64)) -> bits(64)
function ElemOp(op, n, x, y, t) = {
  let m : bits(64) = get_slice_int(64, 2 * n - 1, 0);
  let nm : bits(64) = get_slice_int(64, n - 1, 0);
  if op == 0b000000 then add_bits(x, y)
  else if op == 0b000001 then sub_bits(y, x)
  else if op == 0b000010 then add_bits(add_bits(x, y), Cin(t))
  else if op == 0b000011 then shift_bits_right(add_bits(x, y), get_slice_int(64, n, 0))
  else if op == 0b000100 then shift_bits_right(add_bits(add_bits(x, y), Cin(t)), get_slice_int(64, n, 0))
  else if op == 0b000101 then add_bits(add_bits(y, and_vec(not_vec(x), Ones(n))), Cin(t))
  else if op == 0b000110 then (if unsigned(x) <= unsigned(y) then 0x0000000000000001 else zeros(64))
  else if op == 0b000111 then
    (if Cin(t) == 0x0000000000000001 then (if unsigned(x) <= unsigned(y) then 0x0000000000000001 else zeros(64))
     else (if unsigned(x) < unsigned(y) then 0x0000000000000001 else zeros(64)))
  else if op == 0b001000 then and_vec(x, y)
  else if op == 0b001001 then and_vec(x, not_vec(y))
  else if op == 0b001010 then or_vec(x, y)
  else if op == 0b001011 then or_vec(x, not_vec(y))
  else if op == 0b001100 then xor_vec(x, y)
  else if op == 0b001101 then not_vec(and_vec(x, y))
  else if op == 0b001110 then not_vec(or_vec(x, y))
  else if op == 0b001111 then xor_vec(x, not_vec(y))
  /* shl, shlh: by y mod 2n, zero from n on */
  else if op == 0b010000 then shift_bits_left(x, and_vec(y, m))
  /* rot, roth: by y mod n */
  else if op == 0b010001 then {
    let s : bits(64) = and_vec(y, nm);
    if s == zeros(64) then x
    else or_vec(shift_bits_left(x, s), shift_bits_right(x, sub_bits(get_slice_int(64, n, 0), s)))
  }
  /* rotm, rothm: logical right by (0 - y) mod 2n */
  else if op == 0b010010 then shift_bits_right(x, and_vec(sub_bits(zeros(64), y), m))
  /* rotma, rotmah: algebraic right by (0 - y) mod 2n */
  else if op == 0b010011 then shift_bits_right_arith(Sx(x, n), and_vec(sub_bits(zeros(64), y), m))
  /* avgb */
  else if op == 0b010100 then shift_bits_right(add_bits(add_bits(x, y), 0x0000000000000001), 0x0000000000000001)
  /* absdb */
  else if op == 0b010101 then (if unsigned(x) < unsigned(y) then sub_bits(y, x) else sub_bits(x, y))
  /* mpy, mpyi: signed low halfwords */
  else if op == 0b011000 then zero_extend(mults_vec(Hs(x, 1)[15 .. 0], Hs(y, 1)[15 .. 0]), 64)
  /* mpyu, mpyui: unsigned low halfwords */
  else if op == 0b011001 then zero_extend(mult_vec(Hu(x, 1)[15 .. 0], Hu(y, 1)[15 .. 0]), 64)
  /* mpyh: high halfword of RA by the low of RB, shifted left 16 */
  else if op == 0b011010 then shift_bits_left(zero_extend(mult_vec(Hu(x, 0)[15 .. 0], Hu(y, 1)[15 .. 0]), 64), 0x0000000000000010)
  /* mpys: the signed product's high halfword, sign-extended */
  else if op == 0b011011 then zero_extend(sign_extend(mults_vec(Hs(x, 1)[15 .. 0], Hs(y, 1)[15 .. 0])[31 .. 16], 32), 64)
  /* mpyhh, mpyhha */
  else if op == 0b011100 then zero_extend(mults_vec(Hs(x, 0)[15 .. 0], Hs(y, 0)[15 .. 0]), 64)
  else if op == 0b011101 then add_bits(zero_extend(mults_vec(Hs(x, 0)[15 .. 0], Hs(y, 0)[15 .. 0]), 64), t)
  /* mpyhhu, mpyhhau */
  else if op == 0b011110 then zero_extend(mult_vec(Hu(x, 0)[15 .. 0], Hu(y, 0)[15 .. 0]), 64)
  else add_bits(zero_extend(mult_vec(Hu(x, 0)[15 .. 0], Hu(y, 0)[15 .. 0]), 64), t)
}

/* `op` on every `n`-bit element of RA with `y(i)` given by `b`: RB's
   element, or `imm` when `b` is false. */
val ElemAll : (bits(6), int, bits(128), bits(128), bits(128)) -> bits(128)
function ElemAll(op, n, a, b, t) = {
  var r : bits(128) = zeros(128);
  foreach (i from 0 to Lanes(n) - 1) {
    r = Put(r, n, i, ElemOp(op, n, El(a, n, i), El(b, n, i), El(t, n, i)))
  };
  r
}

union clause ast = IntRR : (bits(7), bits(7), bits(7), int, bits(6))
function clause decode (0b00011001000 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 16, 0b000000))
function clause decode (0b00011000000 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 32, 0b000000))
function clause decode (0b00001001000 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 16, 0b000001))
function clause decode (0b00001000000 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 32, 0b000001))
function clause decode (0b01101000000 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 32, 0b000010))
function clause decode (0b00011000010 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 32, 0b000011))
function clause decode (0b01101000010 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 32, 0b000100))
function clause decode (0b01101000001 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 32, 0b000101))
function clause decode (0b00001000010 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 32, 0b000110))
function clause decode (0b01101000011 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 32, 0b000111))
function clause decode (0b01111000100 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 32, 0b011000))
function clause decode (0b01111001100 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 32, 0b011001))
function clause decode (0b01111000101 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 32, 0b011010))
function clause decode (0b01111000111 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 32, 0b011011))
function clause decode (0b01111000110 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 32, 0b011100))
function clause decode (0b01101000110 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 32, 0b011101))
function clause decode (0b01111001110 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 32, 0b011110))
function clause decode (0b01101001110 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 32, 0b011111))
function clause decode (0b00011010011 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 8, 0b010100))
function clause decode (0b00001010011 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 8, 0b010101))
function clause decode (0b00011000001 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 32, 0b001000))
function clause decode (0b01011000001 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 32, 0b001001))
function clause decode (0b00001000001 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 32, 0b001010))
function clause decode (0b01011001001 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 32, 0b001011))
function clause decode (0b01001000001 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 32, 0b001100))
function clause decode (0b00011001001 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 32, 0b001101))
function clause decode (0b00001001001 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 32, 0b001110))
function clause decode (0b01001001001 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 32, 0b001111))
function clause decode (0b00001011111 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 16, 0b010000))
function clause decode (0b00001011011 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 32, 0b010000))
function clause decode (0b00001011100 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 16, 0b010001))
function clause decode (0b00001011000 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 32, 0b010001))
function clause decode (0b00001011101 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 16, 0b010010))
function clause decode (0b00001011001 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 32, 0b010010))
function clause decode (0b00001011110 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 16, 0b010011))
function clause decode (0b00001011010 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRR(RB, RA, RT, 32, 0b010011))
function clause execute (IntRR(RB, RA, RT, n, op)) =
  wGPR(RT, ElemAll(op, n, rGPR(RA), rGPR(RB), rGPR(RT)))

/* The RI10 forms: the immediate sign-extended to the element (for the
   byte forms, its low 8 bits). */
union clause ast = IntRI10 : (bits(10), bits(7), bits(7), int, bits(6))
function clause decode (0b00011101 @ I10 : bits(10) @ RA : bits(7) @ RT : bits(7)) = Some(IntRI10(I10, RA, RT, 16, 0b000000))
function clause decode (0b00011100 @ I10 : bits(10) @ RA : bits(7) @ RT : bits(7)) = Some(IntRI10(I10, RA, RT, 32, 0b000000))
function clause decode (0b00001101 @ I10 : bits(10) @ RA : bits(7) @ RT : bits(7)) = Some(IntRI10(I10, RA, RT, 16, 0b000001))
function clause decode (0b00001100 @ I10 : bits(10) @ RA : bits(7) @ RT : bits(7)) = Some(IntRI10(I10, RA, RT, 32, 0b000001))
function clause decode (0b01110100 @ I10 : bits(10) @ RA : bits(7) @ RT : bits(7)) = Some(IntRI10(I10, RA, RT, 32, 0b011000))
function clause decode (0b01110101 @ I10 : bits(10) @ RA : bits(7) @ RT : bits(7)) = Some(IntRI10(I10, RA, RT, 32, 0b011001))
function clause decode (0b00010110 @ I10 : bits(10) @ RA : bits(7) @ RT : bits(7)) = Some(IntRI10(I10, RA, RT, 8, 0b001000))
function clause decode (0b00010101 @ I10 : bits(10) @ RA : bits(7) @ RT : bits(7)) = Some(IntRI10(I10, RA, RT, 16, 0b001000))
function clause decode (0b00010100 @ I10 : bits(10) @ RA : bits(7) @ RT : bits(7)) = Some(IntRI10(I10, RA, RT, 32, 0b001000))
function clause decode (0b00000110 @ I10 : bits(10) @ RA : bits(7) @ RT : bits(7)) = Some(IntRI10(I10, RA, RT, 8, 0b001010))
function clause decode (0b00000101 @ I10 : bits(10) @ RA : bits(7) @ RT : bits(7)) = Some(IntRI10(I10, RA, RT, 16, 0b001010))
function clause decode (0b00000100 @ I10 : bits(10) @ RA : bits(7) @ RT : bits(7)) = Some(IntRI10(I10, RA, RT, 32, 0b001010))
function clause decode (0b01000110 @ I10 : bits(10) @ RA : bits(7) @ RT : bits(7)) = Some(IntRI10(I10, RA, RT, 8, 0b001100))
function clause decode (0b01000101 @ I10 : bits(10) @ RA : bits(7) @ RT : bits(7)) = Some(IntRI10(I10, RA, RT, 16, 0b001100))
function clause decode (0b01000100 @ I10 : bits(10) @ RA : bits(7) @ RT : bits(7)) = Some(IntRI10(I10, RA, RT, 32, 0b001100))
function clause execute (IntRI10(I10, RA, RT, n, op)) = {
  wGPR(RT, ElemAll(op, n, rGPR(RA), Splat(and_vec(sign_extend(I10, 64), Ones(n)), n), rGPR(RT)))
}

/* The RI7 shift and rotate forms: the immediate sign-extended. */
union clause ast = IntRI7 : (bits(7), bits(7), bits(7), int, bits(6))
function clause decode (0b00001111111 @ I7 : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRI7(I7, RA, RT, 16, 0b010000))
function clause decode (0b00001111011 @ I7 : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRI7(I7, RA, RT, 32, 0b010000))
function clause decode (0b00001111100 @ I7 : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRI7(I7, RA, RT, 16, 0b010001))
function clause decode (0b00001111000 @ I7 : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRI7(I7, RA, RT, 32, 0b010001))
function clause decode (0b00001111101 @ I7 : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRI7(I7, RA, RT, 16, 0b010010))
function clause decode (0b00001111001 @ I7 : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRI7(I7, RA, RT, 32, 0b010010))
function clause decode (0b00001111110 @ I7 : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRI7(I7, RA, RT, 16, 0b010011))
function clause decode (0b00001111010 @ I7 : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntRI7(I7, RA, RT, 32, 0b010011))
function clause execute (IntRI7(I7, RA, RT, n, op)) =
  wGPR(RT, ElemAll(op, n, rGPR(RA), Splat(and_vec(sign_extend(I7, 64), Ones(n)), n), rGPR(RT)))

/* mpya (RRR, page 76): RT = RA * RB (signed low halfwords) + RC. */
union clause ast = Mpya : (bits(7), bits(7), bits(7), bits(7))
function clause decode (0b1100 @ RT : bits(7) @ RB : bits(7) @ RA : bits(7) @ RC : bits(7)) = Some(Mpya(RT, RB, RA, RC))
function clause execute (Mpya(RT, RB, RA, RC)) = {
  let p : bits(128) = ElemAll(0b011000, 32, rGPR(RA), rGPR(RB), zeros(128));
  wGPR(RT, ElemAll(0b000000, 32, p, rGPR(RC), zeros(128)))
}

/* The one-operand element instructions (RB unused). */
val UnOp : (bits(3), bits(64)) -> bits(64)
function UnOp(op, x) =
  /* clz (page 83) */
  if op == 0b000 then get_slice_int(64, count_leading_zeros(x[31 .. 0]), 0)
  /* cntb (page 84) */
  else if op == 0b001 then {
    var c : bits(64) = zeros(64);
    foreach (b from 0 to 7) {
      c = add_bits(c, zero_extend(slice(x, b, 1), 64))
    };
    c
  }
  /* xsbh, xshw, xswd (pages 94 to 96) */
  else if op == 0b010 then Sx(x, 8)
  else if op == 0b011 then Sx(x, 16)
  else Sx(x, 32)

union clause ast = IntUn : (bits(7), bits(7), int, bits(3))
function clause decode (0b01010100101 @ _ : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntUn(RA, RT, 32, 0b000))
function clause decode (0b01010110100 @ _ : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntUn(RA, RT, 8, 0b001))
function clause decode (0b01010110110 @ _ : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntUn(RA, RT, 16, 0b010))
function clause decode (0b01010101110 @ _ : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntUn(RA, RT, 32, 0b011))
function clause decode (0b01010100110 @ _ : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(IntUn(RA, RT, 64, 0b100))
function clause execute (IntUn(RA, RT, n, op)) = {
  let a : bits(128) = rGPR(RA);
  var r : bits(128) = zeros(128);
  foreach (i from 0 to Lanes(n) - 1) {
    r = Put(r, n, i, UnOp(op, El(a, n, i)))
  };
  wGPR(RT, r)
}

/* Form select mask (pages 85 to 87): from bits 16 to 31, 24 to 31 and
   28 to 31 of RA's preferred slot. */
union clause ast = Fsm : (bits(7), bits(7), int)
function clause decode (0b00110110110 @ _ : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(Fsm(RA, RT, 8))
function clause decode (0b00110110101 @ _ : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(Fsm(RA, RT, 16))
function clause decode (0b00110110100 @ _ : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(Fsm(RA, RT, 32))
function clause execute (Fsm(RA, RT, n)) =
  wGPR(RT, SelectMask(Pref(rGPR(RA))[15 .. 0], n))

/* Gather bits (pages 88 to 90): the least significant bit of each
   element, element 0's the most significant, right-justified in the
   preferred slot; the rest zero. */
union clause ast = Gb : (bits(7), bits(7), int)
function clause decode (0b00110110010 @ _ : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(Gb(RA, RT, 8))
function clause decode (0b00110110001 @ _ : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(Gb(RA, RT, 16))
function clause decode (0b00110110000 @ _ : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(Gb(RA, RT, 32))
function clause execute (Gb(RA, RT, n)) = {
  let a : bits(128) = rGPR(RA);
  var s : bits(64) = zeros(64);
  foreach (i from 0 to Lanes(n) - 1) {
    s = or_vec(shift_bits_left(s, 0x0000000000000001), and_vec(El(a, n, i), 0x0000000000000001))
  };
  wGPR(RT, Put(zeros(128), 32, 0, s))
}

/* sumb (page 93): per word, the sum of RB's bytes in the high halfword
   and of RA's in the low. */
union clause ast = Sumb : (bits(7), bits(7), bits(7))
function clause decode (0b01001010011 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(Sumb(RB, RA, RT))
function clause execute (Sumb(RB, RA, RT)) = {
  let a : bits(128) = rGPR(RA);
  let b : bits(128) = rGPR(RB);
  var r : bits(128) = zeros(128);
  foreach (k from 0 to 3) {
    var sa : bits(64) = zeros(64);
    var sb : bits(64) = zeros(64);
    foreach (j from 0 to 3) {
      sa = add_bits(sa, El(a, 8, 4 * k + j));
      sb = add_bits(sb, El(b, 8, 4 * k + j))
    };
    r = Put(r, 16, 2 * k, sb);
    r = Put(r, 16, 2 * k + 1, sa)
  };
  wGPR(RT, r)
}

/* orx (page 107): the OR of RA's four words in the preferred slot. */
union clause ast = Orx : (bits(7), bits(7))
function clause decode (0b00111110000 @ _ : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(Orx(RA, RT))
function clause execute (Orx(RA, RT)) = {
  let a : bits(128) = rGPR(RA);
  let w : bits(64) = or_vec(or_vec(El(a, 32, 0), El(a, 32, 1)), or_vec(El(a, 32, 2), El(a, 32, 3)));
  wGPR(RT, Put(zeros(128), 32, 0, w))
}

/* selb (page 115) */
union clause ast = Selb : (bits(7), bits(7), bits(7), bits(7))
function clause decode (0b1000 @ RT : bits(7) @ RB : bits(7) @ RA : bits(7) @ RC : bits(7)) = Some(Selb(RT, RB, RA, RC))
function clause execute (Selb(RT, RB, RA, RC)) = {
  let c : bits(128) = rGPR(RC);
  wGPR(RT, or_vec(and_vec(c, rGPR(RB)), and_vec(not_vec(c), rGPR(RA))))
}

/* shufb (page 116): each byte of RC selects a byte of RA || RB, or a
   constant: 0b10xxxxxx gives 0x00, 0b110xxxxx 0xFF, 0b111xxxxx 0x80. */
val ByteOf : (bits(128), bits(128), bits(5)) -> bits(8)
function ByteOf(a, b, k) = {
  let s : bits(128) = zero_extend(k[3 .. 0] @ 0b000, 128);
  let x : bits(128) = if k[4] == bitzero then a else b;
  shift_bits_left(x, s)[127 .. 120]
}

union clause ast = Shufb : (bits(7), bits(7), bits(7), bits(7))
function clause decode (0b1011 @ RT : bits(7) @ RB : bits(7) @ RA : bits(7) @ RC : bits(7)) = Some(Shufb(RT, RB, RA, RC))
function clause execute (Shufb(RT, RB, RA, RC)) = {
  let a : bits(128) = rGPR(RA);
  let b : bits(128) = rGPR(RB);
  let c : bits(128) = rGPR(RC);
  var r : bits(128) = zeros(128);
  foreach (j from 0 to 15) {
    let s : bits(8) = slice(c, 120 - 8 * j, 8);
    let v : bits(8) =
      if s[7 .. 6] == 0b10 then 0x00
      else if s[7 .. 5] == 0b110 then 0xFF
      else if s[7 .. 5] == 0b111 then 0x80
      else ByteOf(a, b, s[4 .. 0]);
    r = Put(r, 8, j, zero_extend(v, 64))
  };
  wGPR(RT, r)
}

/* Quadword shifts and rotates (pages 122 to 144) */

/* By `s` bits left, `s` below 8. */
val QBitsL : (bits(128), bits(3)) -> bits(128)
function QBitsL(x, s) = shift_bits_left(x, zero_extend(s, 128))

/* By `s` bits right, `s` below 8. */
val QBitsR : (bits(128), bits(3)) -> bits(128)
function QBitsR(x, s) = shift_bits_right(x, zero_extend(s, 128))

/* By `s` bytes left, zero from 16 on. */
val QBytesL : (bits(128), bits(5)) -> bits(128)
function QBytesL(x, s) = if s[4] == bitone then zeros(128) else shift_bits_left(x, zero_extend(s[3 .. 0] @ 0b000, 128))

/* By `s` bytes right, zero from 16 on. */
val QBytesR : (bits(128), bits(5)) -> bits(128)
function QBytesR(x, s) = if s[4] == bitone then zeros(128) else shift_bits_right(x, zero_extend(s[3 .. 0] @ 0b000, 128))

/* Rotated left by `s` bits, `s` below 8. */
val QRotBits : (bits(128), bits(3)) -> bits(128)
function QRotBits(x, s) =
  if s == 0b000 then x
  else or_vec(shift_bits_left(x, zero_extend(s, 128)), shift_bits_right(x, sub_bits(zero_extend(0x80, 128), zero_extend(s, 128))))

/* Rotated left by `s` bytes, `s` below 16. */
val QRotBytes : (bits(128), bits(4)) -> bits(128)
function QRotBytes(x, s) =
  if s == 0x0 then x
  else or_vec(shift_bits_left(x, zero_extend(s @ 0b000, 128)), shift_bits_right(x, sub_bits(zero_extend(0x80, 128), zero_extend(s @ 0b000, 128))))

/* The quadword operation `op` of `x` by the count source `c` (RB's
   preferred slot, or the sign-extended I7). */
val QOp : (bits(4), bits(128), bits(32)) -> bits(128)
function QOp(op, x, c) = {
  let byc : bits(32) = shift_bits_right(c, 0x00000003);
  let nc : bits(32) = sub_bits(zeros(32), c);
  let nbyc : bits(32) = sub_bits(zeros(32), byc);
  /* shlqbi, shlqbii */
  if op == 0x0 then QBitsL(x, c[2 .. 0])
  /* shlqby, shlqbyi */
  else if op == 0x1 then QBytesL(x, c[4 .. 0])
  /* shlqbybi */
  else if op == 0x2 then QBytesL(x, byc[4 .. 0])
  /* rotqbi, rotqbii */
  else if op == 0x3 then QRotBits(x, c[2 .. 0])
  /* rotqby, rotqbyi */
  else if op == 0x4 then QRotBytes(x, c[3 .. 0])
  /* rotqbybi */
  else if op == 0x5 then QRotBytes(x, byc[3 .. 0])
  /* rotqmbi, rotqmbii */
  else if op == 0x6 then QBitsR(x, nc[2 .. 0])
  /* rotqmby, rotqmbyi */
  else if op == 0x7 then QBytesR(x, nc[4 .. 0])
  /* rotqmbybi */
  else QBytesR(x, nbyc[4 .. 0])
}

union clause ast = QShiftR : (bits(7), bits(7), bits(7), bits(4))
function clause decode (0b00111011011 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(QShiftR(RB, RA, RT, 0x0))
function clause decode (0b00111011111 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(QShiftR(RB, RA, RT, 0x1))
function clause decode (0b00111001111 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(QShiftR(RB, RA, RT, 0x2))
function clause decode (0b00111011000 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(QShiftR(RB, RA, RT, 0x3))
function clause decode (0b00111011100 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(QShiftR(RB, RA, RT, 0x4))
function clause decode (0b00111001100 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(QShiftR(RB, RA, RT, 0x5))
function clause decode (0b00111011001 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(QShiftR(RB, RA, RT, 0x6))
function clause decode (0b00111011101 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(QShiftR(RB, RA, RT, 0x7))
function clause decode (0b00111001101 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(QShiftR(RB, RA, RT, 0x8))
function clause execute (QShiftR(RB, RA, RT, op)) =
  wGPR(RT, QOp(op, rGPR(RA), Pref(rGPR(RB))))

union clause ast = QShiftI : (bits(7), bits(7), bits(7), bits(4))
function clause decode (0b00111111011 @ I7 : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(QShiftI(I7, RA, RT, 0x0))
function clause decode (0b00111111111 @ I7 : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(QShiftI(I7, RA, RT, 0x1))
function clause decode (0b00111111000 @ I7 : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(QShiftI(I7, RA, RT, 0x3))
function clause decode (0b00111111100 @ I7 : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(QShiftI(I7, RA, RT, 0x4))
function clause decode (0b00111111001 @ I7 : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(QShiftI(I7, RA, RT, 0x6))
function clause decode (0b00111111101 @ I7 : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(QShiftI(I7, RA, RT, 0x7))
function clause execute (QShiftI(I7, RA, RT, op)) = {
  let c : bits(32) = EXTS(I7);
  wGPR(RT, QOp(op, rGPR(RA), c))
}

/* Decode and execute one word (relift's driver, not part of the ISA). */

val spu_run : option(ast) -> unit
function spu_run(x) = match x {
  Some(a) => execute(a),
  None() => throw(Error_Undefined())
}
