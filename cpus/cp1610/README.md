# cpus/cp1610

The General Instrument CP1610 frontend (`relift-cpu-cp1610`): the decoder
that picks an instruction's template and the lifter to `relift-ir`. Every
template is generated from our own Sail model `sail/cp1610.sail`
(`gen/README.md`); the generated file is committed.

Addresses are word addresses and every access is one 16-bit word.
Every 10-bit decle has a template; the jump decle 0x004 has one per form of
its second word (J, JE, JD, JSR, JSRE, JSRD to R4, R5 or R6), and the
external reference reads 0x280 to 0x3FF have a second template each for the
instruction after SDBD, whose block is the instruction's address plus
`DBD`. The interrupt sequence (push R7 at R6, R6 plus one, jump to 0x1004)
and reset (0x1000) are blocks at `ENTRY` plus the entry.

Each bus access is an `IoLoad`/`IoStore` placed after the cycles before it,
one bus cycle (three CPU cycles) each in order from the opcode fetch.
Whether an interrupt may follow an instruction is a fact of its template
(`interruptible`): not after SDBD, EIS, DIS, TCI, CLRC, SETC, the shifts,
rotates and SWAP, or MVO in any mode (the manual's list; the instruction
after SDBD is not interruptible either), and those blocks end in no sync
point. HLT, TCI, SIN and BEXT call intrinsics of the per-CPU layer.

```sh
cargo test -p relift-cpu-cp1610
scripts/ci/cp1610-sst.sh
```

The per-CPU runtime layer is `runtime/cpus/cp1610`: the context of
`relift/cp1610/abi.h` (one field per register slot, memory one word per
address), the INTRM acceptance, HLT, the pins, reset and the word bus device.
`relift/tests/cp1610_emit.rs` runs every template as emitted C against the IR
interpreter:

    cargo test -p relift --test cp1610_emit -- --nocapture

## Reuse

No Sail model of the CP1610 exists (searched 2026-12-25). The model is our
own, written from the GI "CP-1600 Microprocessor Users Manual" (May 1975).
MAME's CP1610 core (BSD-3-Clause) is used only as a test oracle
(`check/oracle/cp1610`), never vendored; GPL emulators are not read.

## Where the model and MAME differ

`tests/sst.rs` counts these cases apart and requires every one of them to
differ, so a change on either side shows. In each the model follows the
manual:

- SETC: the manual gives 4 cycles, MAME charges 6.
- SARC Rr,2: the manual gives 8 cycles (two-bit shifts add 2), MAME 6.
- NEGR of 0: the model sets C, the carry of 0 + not 0 + 1; MAME never sets
  C in NEGR.
- SDBD before an instruction that makes no external reference read (and
  before MVO, which the manual does not support after SDBD): the model runs
  it as it is; MAME skips it.
- SDBD with a direct address (mode 000): the manual supports only modes 1
  to 7 and reads the direct word twice in the model; MAME reads through R0.
- SDBD MVI@ into its own pointer: the model reads both bytes from the
  pointer it started with; MAME writes the low byte into the register
  before the high byte's read. The manual does not define it.
- SDBD SUB@, SUBI, CMP@, CMPI of an operand 0: the model sets C (no
  borrow), as SUB without SDBD does in both; MAME computes the negation in
  a 16-bit temporary and loses the carry.
- RSWD: the model keeps only S Z O C; MAME also keeps bits 0 to 3, which
  its GSWD then returns (the vectors start with those bits clear).
- Interrupt timing within an instruction is not compared: MAME places no
  access at a cycle.
