# cpus/s1c88

The Epson S1C88 frontend (`relift-cpu-s1c88`), the core of the Pokemon
Mini: the decoder that picks an instruction's template (the base page, the
0xCE page or the 0xCF page) and the lifter to `relift-ir`. Every template is
generated from our own Sail model `sail/s1c88.sail` (`gen/README.md`); the
generated file is committed. The model is MODEL3 in maximum mode: 24-bit
data addresses through the page registers EP, XP and YP, code banks of
32 KiB through NB and CB, and the return bank on the stack.

State is BA, HL, IX, IY, SP, BR, EP, XP, YP, NB, CB, the flags of SC (Z C V
N D U I0 I1, one slot each) and CC (the customize condition flags F0 to F3,
which the peripheral circuit drives). A block's address is the physical
address of its instruction; while CB is 0 the bank area is marked with
`BANK0`, because its bytes are the common area's but its logical addresses
are not. A taken branch loads CB from NB and goes to the block of the new
bank, a computed address; an untaken one loads NB from CB. Each data access
is a byte `IoLoad`/`IoStore` on the 24-bit bus at the clock its bus cycle
starts (the instruction bytes take one cycle each, then the reads, then the
writes), so a device sees the cycle of every access; the clock counts
oscillator clocks, four to a bus cycle. A conditional call and DIV (whose
zero divide runs the exception) lift as two blocks (the taken half at the
address plus `HALF`); the 128 exception entries (vector word `2n` in bank
0) are blocks at `ENTRY` plus `n` and set the interrupt level the runtime
puts in the `lvl` slot. `HALT` and `SLP` call the per-CPU layer through the
intrinsics `HALT` and `SLEEP`, and an instruction that writes SC tells it
the new interrupt level (`LEVEL`). An opcode the manual leaves undefined
fails to lift.

```sh
cargo test -p relift-cpu-s1c88
```

`census.tsv` counts the defined opcodes of each page (608 of the 766
opcode bytes, every one lifting: base 252, 0xCE 222, 0xCF 134, the manual's
608 instructions); the tests lift every template at addresses in the common
area, its last bytes and two banks, and run instructions of each kind on
the IR interpreter against the manual's own examples.

## The MAME oracle

`check/oracle/minx` builds MAME's minx core (the unmodified files of
revision 6065dea60b64, BSD-3-Clause, see `NOTICE-mame`) over a small shim
into `minx-step`, which runs seeded random states through one instruction
of every opcode of the three pages and prints each case: the registers
before and after, every memory byte touched, the bus accesses and the
clocks. `tests/minx.rs` runs every case on the lifted template through the
IR interpreter and compares registers, flags, banks, the next block,
memory, the data accesses and the clock total:

```sh
check/oracle/minx/build.sh MAME_SRC OUT/minx-step
for p in base ce cf; do OUT/minx-step 500 1 $p > VECTORS/$p.jsonl; done
RELIFT_MINX_VECTORS=VECTORS cargo test -p relift-cpu-s1c88 --test minx -- --nocapture
```

Measured with 100 cases per opcode (seed 1), on opcodes the manual
defines:

| page | cases | equal to MAME | differ only as listed below |
| --- | --- | --- | --- |
| base | 25200 | 23195 | 2005 |
| 0xCE | 22200 | 15715 | 6485 |
| 0xCF | 13400 | 12385 | 1015 |

No case differs in any other way. MAME also runs the opcodes the manual
leaves undefined (as no-ops or guesses); the model does not lift them.

## Where MAME departs from the manual

The model follows the Epson manual in each of these places; the test
accepts a difference from MAME only in the fields its entry names.

- `decimal-unpack`: MAME ignores the D and U flags; ADD, ADC, SUB, SBC and
  NEG are always binary. The model does decimal and unpacked arithmetic
  with the manual's flags.
- `zero-with-carry`: MAME takes Z of an 8- or 16-bit ADD, ADC, SUB or SBC
  from the result before truncation, so 0xFF + 0x01 leaves Z clear; the
  manual sets Z when the result is 0.
- `untaken-branch-nb`: an untaken conditional branch (JRS, JRL, CARS,
  CARL, DJR) loads NB from CB in the manual; MAME leaves NB.
- `index-signed`, `index-d-signed`, `index-l-signed`, `sp-d-signed`: the
  displacement of [IX+dd], [IY+dd], [IX+L], [IY+L] and [SP+dd] is signed
  and stays in the page in the manual; MAME adds it unsigned and lets a
  carry out of 16 bits reach the page bits.
- `dec-sp-8bit`: MAME's DEC SP (0x8F) works on 8 bits and clears SP's high
  byte; the manual decrements the 16-bit SP.
- `upck`: MAME's UPCK (0xDF) fills B from bit 7 of A and keeps only A's
  low digit; the manual unpacks A's two digits into B and A.
- `djr`: MAME's DJR NZ (0xF5) does not set Z and charges 1 clock; the
  manual sets Z from B and takes 4 cycles.
- `int-vector`, `jp-vector`: MAME clears bit 0 of the vector address of INT
  [kk] and JP [kk]; the manual reads the vector at 00kk. MAME charges 20
  and 1 clocks; the manual 8 and 4 cycles.
- `sla-v`: MAME's SLA sets V only when a nonzero byte becomes 0; the manual
  sets V when the sign changes.
- `neg-flags`: MAME's NEG clears V and C (an open item in MAME); the manual
  sets them as 0 - x.
- `mlt-flags`: MAME's MLT sets no flags; the manual sets N and Z of HL and
  clears V and C.
- `div`, `div-zero`: MAME's DIV sets no flags, writes a quotient wider than
  8 bits truncated, and does nothing when A is 0; the manual sets N, V and
  Z, keeps HL when the quotient does not fit, and runs the zero division
  exception (vector 2) when A is 0.
- `ld-a-nb`: MAME's LD A,NB (0xCE 0xC8) reads CB; the manual reads NB.
- `adc-sbc-imm`: the manual's 0xCF 0x60 to 0x63 are ADC BA, ADC HL, SBC
  BA and SBC HL with #mmnn; MAME computes an add with carry of BA, HL, IX
  or IY and stores only its flags.
- Clock counts where MAME's table differs from the manual's cycles (four
  clocks a cycle): `cycles-ld-abs-rp` LD [hhll],BA/HL/IX/IY 5 cycles (MAME
  1 clock); `cycles-ret` RET, RETE, RETS 4, 5, 6 (MAME 8 clocks);
  `cycles-call-abs` CALL [hhll] 8 (MAME 20); `cycles-cp-hl` CP [HL],r 3 or
  4 (MAME 16 or 20); `cycles-halt` HALT and SLP 3 (MAME 8); `cycles-xor-imm`
  XOR B/L/H,#nn 3 (MAME 20); `cycles-cp-br` CP BR,#hh 3 (MAME 1);
  `cycles-cars-ge` CARS GE taken 6 (MAME 12 clocks: it leaves out the
  clocks it adds for every other taken CARS);
  `cycles-pop-all` POP ALL and POP ALE 11 and 14 (MAME 32 and 40).

MAME's interrupt entry charges a guessed 28 clocks; the model takes the 8
bus cycles of the manual's exception sequence.

## The runtime layer

The per-CPU runtime layer is `runtime/cpus/s1c88`: the context of
`relift/s1c88/abi.h` (one field per register slot, the flags in `sc`), the
interrupt acceptance by priority level, `HALT` and `SLP`, and the bus
device. `relift/tests/s1c88_emit.rs` runs every template as emitted C
against the IR interpreter:

    cargo test -p relift --test s1c88_emit -- --nocapture
