/* The SPU's compare, branch, halt, hint-for-branch, control and channel
instructions (SPU ISA 1.2 chapters 7, 8, 10 and 11): relift's own model,
MIT, written from IBM's Synergistic Processor Unit Instruction Set
Architecture, Version 1.2. Formats as in `spu.sail`.

The cut these use (see `prelude.sail` and `cpus/spu/gen/src/cut.rs`):
- `BranchTo`: a write of the next PC (local store address);
- `Halt`: a halt instruction whose condition holds, which stops the SPU
  at the halt;
- `Stop`: `stop` and `stopd`, which stop the SPU after the instruction
  and signal the PPE with the stop and signal type;
- `RdCh`, `WrCh`, `RchCnt`: the channel interface, which the runtime
  gives (and which may wait);
- `ExtCond`: `bisled`'s external condition (SPU event status pending);
- `SetInterrupts`: an indirect branch's E or D bit, at the target;
- `Sync`: `sync` and `dsync`, ordering of the SPU's own accesses;
- `SRR0`: the interrupt return address.

Where the ISA needs reading:
- The indirect branches with E and D both set are reserved (ISA 12):
  the model leaves such an encoding undefined.
- `mfspr` and `mtspr`: the Cell BE's SPU defines no special-purpose
  registers, so `mfspr` gives zero and `mtspr` does nothing, as the ISA
  says for an SPR that is not defined.
- The hints (`hbr`, `hbra`, `hbrr`) and `nop`, `lnop` change no state. */

/* Compares (pages 156 to 173): every element of RA against RB or the
   immediate, all ones when true. */
val CmpOp : (bits(2), int, bits(64), bits(64)) -> bool
function CmpOp(op, n, x, y) =
  if op == 0b00 then x == y
  else if op == 0b01 then signed(slice(x, 0, n)) > signed(slice(y, 0, n))
  else unsigned(slice(x, 0, n)) > unsigned(slice(y, 0, n))

val CmpAll : (bits(2), int, bits(128), bits(128)) -> bits(128)
function CmpAll(op, n, a, b) = {
  var r : bits(128) = zeros(128);
  foreach (i from 0 to Lanes(n) - 1) {
    r = Put(r, n, i, if CmpOp(op, n, El(a, n, i), El(b, n, i)) then ones(64) else zeros(64))
  };
  r
}

union clause ast = CmpRR : (bits(7), bits(7), bits(7), int, bits(2))
function clause decode (0b01111010000 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(CmpRR(RB, RA, RT, 8, 0b00))
function clause decode (0b01111001000 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(CmpRR(RB, RA, RT, 16, 0b00))
function clause decode (0b01111000000 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(CmpRR(RB, RA, RT, 32, 0b00))
function clause decode (0b01001010000 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(CmpRR(RB, RA, RT, 8, 0b01))
function clause decode (0b01001001000 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(CmpRR(RB, RA, RT, 16, 0b01))
function clause decode (0b01001000000 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(CmpRR(RB, RA, RT, 32, 0b01))
function clause decode (0b01011010000 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(CmpRR(RB, RA, RT, 8, 0b10))
function clause decode (0b01011001000 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(CmpRR(RB, RA, RT, 16, 0b10))
function clause decode (0b01011000000 @ RB : bits(7) @ RA : bits(7) @ RT : bits(7)) = Some(CmpRR(RB, RA, RT, 32, 0b10))
function clause execute (CmpRR(RB, RA, RT, n, op)) = wGPR(RT, CmpAll(op, n, rGPR(RA), rGPR(RB)))

/* The immediate forms: the byte forms take I10's low 8 bits, the others
   I10 sign-extended. */
union clause ast = CmpRI : (bits(10), bits(7), bits(7), int, bits(2))
function clause decode (0b01111110 @ I10 : bits(10) @ RA : bits(7) @ RT : bits(7)) = Some(CmpRI(I10, RA, RT, 8, 0b00))
function clause decode (0b01111101 @ I10 : bits(10) @ RA : bits(7) @ RT : bits(7)) = Some(CmpRI(I10, RA, RT, 16, 0b00))
function clause decode (0b01111100 @ I10 : bits(10) @ RA : bits(7) @ RT : bits(7)) = Some(CmpRI(I10, RA, RT, 32, 0b00))
function clause decode (0b01001110 @ I10 : bits(10) @ RA : bits(7) @ RT : bits(7)) = Some(CmpRI(I10, RA, RT, 8, 0b01))
function clause decode (0b01001101 @ I10 : bits(10) @ RA : bits(7) @ RT : bits(7)) = Some(CmpRI(I10, RA, RT, 16, 0b01))
function clause decode (0b01001100 @ I10 : bits(10) @ RA : bits(7) @ RT : bits(7)) = Some(CmpRI(I10, RA, RT, 32, 0b01))
function clause decode (0b01011110 @ I10 : bits(10) @ RA : bits(7) @ RT : bits(7)) = Some(CmpRI(I10, RA, RT, 8, 0b10))
function clause decode (0b01011101 @ I10 : bits(10) @ RA : bits(7) @ RT : bits(7)) = Some(CmpRI(I10, RA, RT, 16, 0b10))
function clause decode (0b01011100 @ I10 : bits(10) @ RA : bits(7) @ RT : bits(7)) = Some(CmpRI(I10, RA, RT, 32, 0b10))
function clause execute (CmpRI(I10, RA, RT, n, op)) =
  wGPR(RT, CmpAll(op, n, rGPR(RA), Splat(and_vec(sign_extend(I10, 64), Ones(n)), n)))

/* Halts (pages 150 to 155): on the preferred slots; RT is a false
   target and is not written. */
val HaltIf : (bits(2), bits(32), bits(32)) -> unit
function HaltIf(op, x, y) =
  if CmpOp(op, 32, zero_extend(x, 64), zero_extend(y, 64)) then Halt()

union clause ast = HaltRR : (bits(7), bits(7), bits(2))
function clause decode (0b01111011000 @ RB : bits(7) @ RA : bits(7) @ _ : bits(7)) = Some(HaltRR(RB, RA, 0b00))
function clause decode (0b01001011000 @ RB : bits(7) @ RA : bits(7) @ _ : bits(7)) = Some(HaltRR(RB, RA, 0b01))
function clause decode (0b01011011000 @ RB : bits(7) @ RA : bits(7) @ _ : bits(7)) = Some(HaltRR(RB, RA, 0b10))
function clause execute (HaltRR(RB, RA, op)) = HaltIf(op, Pref(rGPR(RA)), Pref(rGPR(RB)))

union clause ast = HaltRI : (bits(10), bits(7), bits(2))
function clause decode (0b01111111 @ I10 : bits(10) @ RA : bits(7) @ _ : bits(7)) = Some(HaltRI(I10, RA, 0b00))
function clause decode (0b01001111 @ I10 : bits(10) @ RA : bits(7) @ _ : bits(7)) = Some(HaltRI(I10, RA, 0b01))
function clause decode (0b01011111 @ I10 : bits(10) @ RA : bits(7) @ _ : bits(7)) = Some(HaltRI(I10, RA, 0b10))
function clause execute (HaltRI(I10, RA, op)) = {
  let y : bits(32) = EXTS(I10);
  HaltIf(op, Pref(rGPR(RA)), y)
}

/* Branches (pages 174 to 189) */

/* The address after this instruction. */
val NextPC : unit -> bits(32)
function NextPC() = and_vec(add_bits(CIA, 0x00000004), 0x0003FFFF)

/* A relative target: CIA plus I16 || 0b00, in local store. */
val RelTarget : bits(16) -> bits(32)
function RelTarget(I16) = {
  let o : bits(32) = EXTS(I16 @ 0b00);
  and_vec(add_bits(CIA, o), 0x0003FFFF)
}

/* An absolute target: I16 || 0b00 sign-extended, in local store. */
val AbsTarget : bits(16) -> bits(32)
function AbsTarget(I16) = {
  let o : bits(32) = EXTS(I16 @ 0b00);
  and_vec(o, 0x0003FFFF)
}

/* An indirect target: RA's preferred slot, word aligned, in local store. */
val IndTarget : bits(7) -> bits(32)
function IndTarget(RA) = and_vec(Pref(rGPR(RA)), 0x0003FFFC)

/* E and D both set is reserved: checked before any condition. */
val CheckED : (bits(1), bits(1)) -> unit
function CheckED(D, E) = if D == 0b1 & E == 0b1 then throw(Error_Undefined())

/* The E and D bits of an indirect branch, at the target. */
val Interrupts : (bits(1), bits(1)) -> unit
function Interrupts(D, E) =
  if E == 0b1 then SetInterrupts(0b1)
  else if D == 0b1 then SetInterrupts(0b0)

/* RT := the link address in the preferred slot, the rest zero. */
val Link : bits(7) -> unit
function Link(RT) = wGPR(RT, NextPC() @ zeros(96))

union clause ast = Br : bits(16)
function clause decode (0b001100100 @ I16 : bits(16) @ _ : bits(7)) = Some(Br(I16))
function clause execute (Br(I16)) = BranchTo(RelTarget(I16))

union clause ast = Bra : bits(16)
function clause decode (0b001100000 @ I16 : bits(16) @ _ : bits(7)) = Some(Bra(I16))
function clause execute (Bra(I16)) = BranchTo(AbsTarget(I16))

union clause ast = Brsl : (bits(16), bits(7))
function clause decode (0b001100110 @ I16 : bits(16) @ RT : bits(7)) = Some(Brsl(I16, RT))
function clause execute (Brsl(I16, RT)) = {
  Link(RT);
  BranchTo(RelTarget(I16))
}

union clause ast = Brasl : (bits(16), bits(7))
function clause decode (0b001100010 @ I16 : bits(16) @ RT : bits(7)) = Some(Brasl(I16, RT))
function clause execute (Brasl(I16, RT)) = {
  Link(RT);
  BranchTo(AbsTarget(I16))
}

union clause ast = Bi : (bits(1), bits(1), bits(7))
function clause decode (0b00110101000 @ _ : bits(1) @ D : bits(1) @ E : bits(1) @ _ : bits(4) @ RA : bits(7) @ _ : bits(7)) = Some(Bi(D, E, RA))
function clause execute (Bi(D, E, RA)) = {
  CheckED(D, E);
  let t = IndTarget(RA);
  Interrupts(D, E);
  BranchTo(t)
}

union clause ast = Iret : (bits(1), bits(1))
function clause decode (0b00110101010 @ _ : bits(1) @ D : bits(1) @ E : bits(1) @ _ : bits(4) @ _ : bits(7) @ _ : bits(7)) = Some(Iret(D, E))
function clause execute (Iret(D, E)) = {
  CheckED(D, E);
  Interrupts(D, E);
  BranchTo(SRR0)
}

union clause ast = Bisled : (bits(1), bits(1), bits(7), bits(7))
function clause decode (0b00110101011 @ _ : bits(1) @ D : bits(1) @ E : bits(1) @ _ : bits(4) @ RA : bits(7) @ RT : bits(7)) = Some(Bisled(D, E, RA, RT))
function clause execute (Bisled(D, E, RA, RT)) = {
  CheckED(D, E);
  let t = IndTarget(RA);
  Link(RT);
  if ExtCond() == 0b1 then {
    Interrupts(D, E);
    BranchTo(t)
  }
}

union clause ast = Bisl : (bits(1), bits(1), bits(7), bits(7))
function clause decode (0b00110101001 @ _ : bits(1) @ D : bits(1) @ E : bits(1) @ _ : bits(4) @ RA : bits(7) @ RT : bits(7)) = Some(Bisl(D, E, RA, RT))
function clause execute (Bisl(D, E, RA, RT)) = {
  CheckED(D, E);
  let t = IndTarget(RA);
  Link(RT);
  Interrupts(D, E);
  BranchTo(t)
}

/* The conditional branches test RT's preferred slot (the word forms) or
   its rightmost halfword (the halfword forms). */
val BrCond : (bits(7), bits(2)) -> bool
function BrCond(RT, op) = {
  let p : bits(32) = Pref(rGPR(RT));
  if op == 0b00 then p == zeros(32)
  else if op == 0b01 then p != zeros(32)
  else if op == 0b10 then p[15 .. 0] == zeros(16)
  else p[15 .. 0] != zeros(16)
}

union clause ast = BrIf : (bits(16), bits(7), bits(2))
function clause decode (0b001000000 @ I16 : bits(16) @ RT : bits(7)) = Some(BrIf(I16, RT, 0b00))
function clause decode (0b001000010 @ I16 : bits(16) @ RT : bits(7)) = Some(BrIf(I16, RT, 0b01))
function clause decode (0b001000100 @ I16 : bits(16) @ RT : bits(7)) = Some(BrIf(I16, RT, 0b10))
function clause decode (0b001000110 @ I16 : bits(16) @ RT : bits(7)) = Some(BrIf(I16, RT, 0b11))
function clause execute (BrIf(I16, RT, op)) =
  if BrCond(RT, op) then BranchTo(RelTarget(I16))

union clause ast = BiIf : (bits(1), bits(1), bits(7), bits(7), bits(2))
function clause decode (0b00100101000 @ _ : bits(1) @ D : bits(1) @ E : bits(1) @ _ : bits(4) @ RA : bits(7) @ RT : bits(7)) = Some(BiIf(D, E, RA, RT, 0b00))
function clause decode (0b00100101001 @ _ : bits(1) @ D : bits(1) @ E : bits(1) @ _ : bits(4) @ RA : bits(7) @ RT : bits(7)) = Some(BiIf(D, E, RA, RT, 0b01))
function clause decode (0b00100101010 @ _ : bits(1) @ D : bits(1) @ E : bits(1) @ _ : bits(4) @ RA : bits(7) @ RT : bits(7)) = Some(BiIf(D, E, RA, RT, 0b10))
function clause decode (0b00100101011 @ _ : bits(1) @ D : bits(1) @ E : bits(1) @ _ : bits(4) @ RA : bits(7) @ RT : bits(7)) = Some(BiIf(D, E, RA, RT, 0b11))
function clause execute (BiIf(D, E, RA, RT, op)) = {
  CheckED(D, E);
  let t = IndTarget(RA);
  if BrCond(RT, op) then {
    Interrupts(D, E);
    BranchTo(t)
  }
}

/* Hint for branch (pages 192 to 194): no architected state. */
union clause ast = Hint : unit
function clause decode (0b00110101100 @ _ : bits(21)) = Some(Hint())
function clause decode (0b0001000 @ _ : bits(25)) = Some(Hint())
function clause decode (0b0001001 @ _ : bits(25)) = Some(Hint())
function clause execute (Hint()) = ()

/* Control (pages 238 to 245) */

union clause ast = StopSig : bits(14)
function clause decode (0b00000000000 @ _ : bits(7) @ SIG : bits(14)) = Some(StopSig(SIG))
function clause execute (StopSig(SIG)) = Stop(0b0 @ SIG)

/* stopd: a stop for breakpoints; its signal is marked apart from every
   stop and signal type. */
union clause ast = Stopd : unit
function clause decode (0b00101000000 @ _ : bits(21)) = Some(Stopd())
function clause execute (Stopd()) = Stop(0b100000000000000)

union clause ast = Nop : unit
function clause decode (0b00000000001 @ _ : bits(21)) = Some(Nop())
function clause decode (0b01000000001 @ _ : bits(21)) = Some(Nop())
function clause execute (Nop()) = ()

union clause ast = SyncI : unit
function clause decode (0b00000000010 @ _ : bits(21)) = Some(SyncI())
function clause decode (0b00000000011 @ _ : bits(21)) = Some(SyncI())
function clause execute (SyncI()) = Sync()

union clause ast = Mfspr : bits(7)
function clause decode (0b00000001100 @ _ : bits(7) @ _ : bits(7) @ RT : bits(7)) = Some(Mfspr(RT))
function clause execute (Mfspr(RT)) = wGPR(RT, zeros(128))

union clause ast = Mtspr : unit
function clause decode (0b00100001100 @ _ : bits(21)) = Some(Mtspr())
function clause execute (Mtspr()) = ()

/* Channels (pages 248 to 250) */

union clause ast = Rdch : (bits(7), bits(7))
function clause decode (0b00000001101 @ _ : bits(7) @ CA : bits(7) @ RT : bits(7)) = Some(Rdch(CA, RT))
function clause execute (Rdch(CA, RT)) = wGPR(RT, RdCh(CA))

union clause ast = Rchcnt : (bits(7), bits(7))
function clause decode (0b00000001111 @ _ : bits(7) @ CA : bits(7) @ RT : bits(7)) = Some(Rchcnt(CA, RT))
function clause execute (Rchcnt(CA, RT)) = wGPR(RT, RchCnt(CA) @ zeros(96))

union clause ast = Wrch : (bits(7), bits(7))
function clause decode (0b00100001101 @ _ : bits(7) @ CA : bits(7) @ RT : bits(7)) = Some(Wrch(CA, RT))
function clause execute (Wrch(CA, RT)) = WrCh(CA, rGPR(RT))