# cpus/m6809

The Motorola MC6809 frontend (`relift-cpu-m6809`): the decoder that picks
an instruction's template and the lifter to `relift-ir`. Every template is
generated from our own Sail model `sail/m6809.sail` (`gen/README.md`); the
generated file is committed.

This covers page 0 (every opcode but the prefixes 0x10 and 0x11), page 2
and page 3, the interrupt entries and the halts, with the indexed postbytes (indirect,
PC-relative and extended-indirect included), EXG and TFR, the stack
instructions, MUL, DAA, SEX, ABX, LEA, the branches, JSR, BSR, RTS, RTI
(the E flag chooses what is pulled) and SWI. The undocumented opcodes of
page 0 follow MAME's m6809 core as the oracle records it (NEG and LSR
aliases, the COM-or-NEG and DEC-with-carry forms, store-immediate, the
free-run opcodes, the RESET opcode).

Each bus cycle is an `IoLoad` or `IoStore` placed after the cycles before
it, the dummy reads (the 6809's VMA cycles at `$FFFF`, and the reads of the
next instruction byte) included; a cycle without a bus access only charges
the clock. RTI, whose bus cycles depend on the E flag it has just pulled,
lifts as three blocks: the head, and the block after a true and after a
false E at the instruction's address plus `HALF` and `OTHER`.

```sh
cargo test -p relift-cpu-m6809
scripts/ci/m6809-sst.sh
```

## Pages, entries and halts

A prefix byte picks the page of the template; further prefix bytes cost a
fetch cycle each, and an opcode the page lacks runs as page 0 with the
prefixes dropped, as MAME does. The interrupt entries (IRQ, FIRQ, NMI,
RESET, and the wake-up after CWAI) are the blocks at `ENTRY` plus the
`Entry` code; the runtime stores the return address in the `pc` register
first. CWAI pushes the state, then calls the intrinsic `m6809_wait_cwai`,
which returns the vector address of the line that ended the wait; it goes
to the `vec` register and the block exits to the wake-up entry. SYNC
calls `m6809_wait_sync` and exits to its own block at the address plus
`HALF`, which has the last idle cycle and a sync point. The long branches
of page 2 decide on their condition like RTI.

## Reuse

No Sail model of the 6809 under a licence relift can use exists
(searched 2026-12-25): the public 6809 cores are GPL, or are not Sail. The
model is our own, written from the Motorola MC6809 datasheet and
programming manual; the undefined flags and the bus cycles of the
undocumented forms follow the test vectors of the oracle under
`check/oracle/m6809` (MAME's BSD-3-Clause m6809 core, run as a separate
process), which record the facts the manuals leave open. No MAME code is
used.
