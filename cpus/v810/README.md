# relift-cpu-v810

The NEC V810 frontend: the decode table and lifting templates generated
from our own Sail model of the V810 (uPD70732), `sail/v810.sail` (MIT), by
`gen` (see `gen/README.md`). One table serves every `Variant`: the V810 of
the PC-FX, and the Virtual Boy's NVC, whose overlay `sail/nvc.sail` adds
CLI, SEI, XB, XH, REV and MPYHW. The semantics, flag rules and
floating-point exception order are ported from MAME's V810 core
(BSD-3-Clause, `NOTICE-mame`). The clock counts are NEC's (table 5-11 of
U10082EJ1V0UM00 and its interlock notes), the Sacred Tech Scroll's for the
rows NEC leaves out, and, for what no document gives (the instruction
fetch with the cache off), Mednafen 1.32.1's accurate timing as measured,
marked unverified; `timing.tsv` gives each count with its source and
MAME's earlier one. Whether the bus takes a word in one access or two is a
property of the machine (`Options::bus`: the Virtual Boy's 16-bit bus,
the PC-FX's 32-bit one), and an instruction's clocks are charged where the
model spends them, so a device sees each access at its own clock.

Registers (`src/regs.rs`): r0 to r31, the PSW split into Z, S, OV, CY, the
six floating-point flags, ID, AE, EP, NP and the interrupt level, the
system registers EIPC, EIPSW, FEPC, FEPSW, ECR, PIR, TKCW, CHCW and ADTRE,
the entry blocks' saved address (`ret`), the fatal exception an
instruction took (`fatal`) and the kind of the instruction before
(`lastop`, for the load, store and OUT interlocks).

Lifting (`src/lift`): a block is one instruction, 2 or 4 bytes. An illegal
instruction lifts to the illegal instruction exception, a zero divisor and
the floating-point exceptions are taken inline, and a bit-string
instruction moves (or searches) one word each time it runs and branches
back to itself while bits are left, so interrupts are taken between words.
Entry blocks at `entry(kind, arg)` take a maskable interrupt, the NMI, a
fatal exception or the address trap for the runtime. Floating point is IEEE
single in the IR's `FpOp`, with the V810's flags and its overflow and
underflow rules built from integer operations in the model.

Tests: `tests/census.rs` (every first halfword of each variant classified,
`census.tsv`), `tests/lift.rs` (every first halfword lifts and verifies;
every kind of instruction's state, memory, cycles and exit on the IR
interpreter; MUL and DIV edge cases; the bit-string instructions against a
bit-by-bit model; floating point against the host's IEEE single with the
V810's flags; the interlocks and the fetch charge) and `tests/mame.rs`,
the differential against MAME's V810 core (`check/oracle/mame`), which
compares everything but the cycles and prints the cycles as a table of
departures from MAME's counts.

## Zero-length arithmetic bit strings

The one departure from MAME's core (`check/oracle/mame/README.md`): with
r28 = 0, ORBSU to NOTBSU read their words and write the destination word
back unchanged here, while MAME masks r26, r27, r29 and r30 and makes no
access (`opBSU`, its `if (!R28)` branch). Registers and flags agree.

The documents do not settle which side matches the hardware:

- The architecture manual (U10082EJ1V0UM00) describes each instruction only
  as `destination <- destination op source`, lists no exception, and gives
  the zero-length case only as transfer type TYPE6 in Tables 5-13 and 5-14:
  14 clocks on a 32-bit bus, against 32 or more for any non-empty string.
  So few clocks leave room for little bus traffic, which leans towards
  MAME's no-access reading, but the tables do not say what the bus does.
- The hardware manual (U10661EJ5V0UM00, "Notes on bit string") says the
  instructions work a word at a time, that up to 3 bytes past the end of the
  destination may be written again with their original value, and that up
  to 3 extra words may be read and discarded. Extra reads and rewrites of
  unchanged data are documented behaviour; whether they happen for a zero
  length is not stated.
- MAME's zero-length branch is its own reading of the same manuals; its
  change (mamedev/mame pull request 16583) cites no hardware test for this
  case.

So neither side is shown to be the hardware's. Only the bus differs: the
value written is the value already there, so memory ends the same unless
the destination word is a device register with side effects on write. The
template keeps the write because the lifter makes no bus access under a
run-time condition. Deciding it for a guest that aims a zero-length bit
string at a device register would need a test on hardware.
