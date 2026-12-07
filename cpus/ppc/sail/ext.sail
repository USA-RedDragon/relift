/*!
Instructions the Sail POWER model lacks, written by relift from the Power
ISA books (2.02 Book I and II) for the CPUs relift targets. Part of relift,
MIT licensed.

- Traps (`tw`, `twi`, `td`, `tdi`): a trap leaves through `Trap`, the
  program interrupt the runtime takes.
- `eieio` and `isync`.
- `dcbz` zeroes the 32-byte block holding its address; Xenon's
  `dcbz128` (the `dcbz` encoding with bit 21 set) zeroes 128 bytes. On
  the Cell PPE (`DcbzAll`) every `dcbz` zeroes the 128-byte line (Cell
  Broadband Engine Programming Handbook 1.1, the DCache line size for
  `dcbz`).
- On a 32-bit implementation (the 750 family) bit 11 of `mtcrf` and `mfcr`
  is reserved and ignored, so the `mtocrf` and `mfocrf` encodings are
  `mtcrf` and `mfcr` there (Dolphin's interpreter, checked by its hardware
  tests); `power.sail`'s `Mtocrf` and `Mfocrf` defer to `MtcrfAll` and
  `MfcrAll` when `Impl64` is 0.
- `mftb`: the time base the runtime keeps; TBL gives all 64 bits on a
  64-bit implementation and the low word on a 32-bit one.
*/

val TrapIf : (bits(5), bits(64), bits(64)) -> unit
function TrapIf(TO, a, b) = {
  let t : bool =
    (TO[4] == bitone & a <_s b) | (TO[3] == bitone & a >_s b) | (TO[2] == bitone & a == b) |
    (TO[1] == bitone & a <_u b) | (TO[0] == bitone & a >_u b);
  if t then Trap()
}

union clause ast = Tw : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ TO : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0000000100 @ _ : bits(1)) = Some(Tw(TO, RA, RB))
function clause execute (Tw(TO, RA, RB)) = TrapIf(TO, EXTS(rGPR(RA)[31 .. 0]), EXTS(rGPR(RB)[31 .. 0]))

union clause ast = Twi : (bits(5), bits(5), bits(16))
function clause decode (0b000011 @ TO : bits(5) @ RA : bits(5) @ SI : bits(16)) = Some(Twi(TO, RA, SI))
function clause execute (Twi(TO, RA, SI)) = TrapIf(TO, EXTS(rGPR(RA)[31 .. 0]), EXTS(SI))

union clause ast = Td : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ TO : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0001000100 @ _ : bits(1)) = Some(Td(TO, RA, RB))
function clause execute (Td(TO, RA, RB)) = TrapIf(TO, rGPR(RA), rGPR(RB))

union clause ast = Tdi : (bits(5), bits(5), bits(16))
function clause decode (0b000010 @ TO : bits(5) @ RA : bits(5) @ SI : bits(16)) = Some(Tdi(TO, RA, SI))
function clause execute (Tdi(TO, RA, SI)) = TrapIf(TO, rGPR(RA), EXTS(SI))

union clause ast = Eieio : unit
function clause decode (0b011111 @ _ : bits(5) @ _ : bits(5) @ _ : bits(5) @ 0b1101010110 @ _ : bits(1)) = Some(Eieio())
function clause execute (Eieio()) = EIEIO_Sync()

union clause ast = Isync : unit
function clause decode (0b010011 @ _ : bits(5) @ _ : bits(5) @ _ : bits(5) @ 0b0010010110 @ _ : bits(1)) = Some(Isync())
function clause execute (Isync()) = I_Sync()

union clause ast = Dcbz : (bits(1), bits(5), bits(5))
function clause decode (0b011111 @ _ : bits(4) @ L : bits(1) @ RA : bits(5) @ RB : bits(5) @ 0b1111110110 @ _ : bits(1)) = Some(Dcbz(L, RA, RB))
function clause execute (Dcbz(L, RA, RB)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, rGPR(RB)));
  if DcbzAll == 0b1 | (L == 0b1 & Impl64 == 0b1) then {
    let base : bits(64) = ea[63 .. 7] @ 0b0000000;
    foreach (k from 0 to 15) {
      MEMw(add_bits(base, get_slice_int(64, 8 * k, 0)), 8, zeros(64))
    }
  } else {
    let base : bits(64) = ea[63 .. 5] @ 0b00000;
    foreach (k from 0 to 3) {
      MEMw(add_bits(base, get_slice_int(64, 8 * k, 0)), 8, zeros(64))
    }
  }
}

union clause ast = Mftb : (bits(5), bits(10))
function clause decode (0b011111 @ RT : bits(5) @ tbr : bits(10) @ 0b0101110011 @ _ : bits(1)) = Some(Mftb(RT, tbr))
function clause execute (Mftb(RT, tbr)) = {
  let n : bits(10) = tbr[4 .. 0] @ tbr[9 .. 5];
  let tb : bits(64) = TimeBase();
  if n == 0b0100001100 then wGPR(RT, if Impl64 == 0b1 then tb else EXTZ(tb[31 .. 0]))
  else if n == 0b0100001101 then wGPR(RT, EXTZ(tb[63 .. 32]))
  else throw(Error_Undefined())
}

/* String instructions with a run-time byte count (Book I 3.3.5): `lswx` and `stswx` move
   XER[25:31] bytes starting at (RA|0)+RB, through registers RT (RS), RT+1, ... wrapping
   from r31 to r0. `lswx` fills each register from its high byte and zeroes the low bytes
   of the last one; registers past the count keep their value. A zero count touches
   nothing. The ISA leaves the result undefined when RA or RB is in the loaded range or
   RT = RA/RB: the bytes move in order, one access each, as for `lswi`. */

union clause ast = Lswx : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1000010101 @ _ : bits(1)) = Some(Lswx(RT, RA, RB))
function clause execute (Lswx(RT, RA, RB)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea : bits(64) = add_bits(b, rGPR(RB));
  let n : int = unsigned(XERBC);
  foreach (j from 0 to 31) {
    let k : int = 4 * j;
    if k < n then {
      let b0 : bits(8) = MEMr(EA(add_bits(ea, get_slice_int(64, k, 0))), 1);
      let b1 : bits(8) = if k + 1 < n then MEMr(EA(add_bits(ea, get_slice_int(64, k + 1, 0))), 1) else 0x00;
      let b2 : bits(8) = if k + 2 < n then MEMr(EA(add_bits(ea, get_slice_int(64, k + 2, 0))), 1) else 0x00;
      let b3 : bits(8) = if k + 3 < n then MEMr(EA(add_bits(ea, get_slice_int(64, k + 3, 0))), 1) else 0x00;
      wGPR(get_slice_int(5, unsigned(RT) + j, 0), EXTZ(b0 @ b1 @ b2 @ b3))
    }
  }
}

union clause ast = Stswx : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1010010101 @ _ : bits(1)) = Some(Stswx(RS, RA, RB))
function clause execute (Stswx(RS, RA, RB)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea : bits(64) = add_bits(b, rGPR(RB));
  let n : int = unsigned(XERBC);
  foreach (k from 0 to 127) {
    if k < n then {
      let w : bits(64) = rGPR(get_slice_int(5, unsigned(RS) + tdiv_int(k, 4), 0));
      let sh : int = 24 - 8 * tmod_int(k, 4);
      MEMw(EA(add_bits(ea, get_slice_int(64, k, 0))), 1, slice(w, sh, 8))
    }
  }
}
