# cpus/spc700

The Sony SPC700 frontend (`relift-cpu-spc700`), the core of the SNES sound
CPU (the S-SMP): the decoder that picks an instruction's template and the
lifter to `relift-ir`. Every template is generated from our own Sail model
`sail/spc700.sail` (`gen/README.md`); the generated file is committed.

All 256 opcodes have a template: the ALU and memory operations in each
addressing mode (direct page selected by P, `d+X`, `!a+X`, `[d+X]`,
`[d]+Y`, `(X)`, `(X)+`), MUL, DIV with the hardware's result when the
quotient does not fit in 9 bits, DAA and DAS, TCALL and PCALL, CBNE and
DBNZ, the bit instructions (SET1, CLR1, TSET1, TCLR1, AND1, OR1, EOR1,
NOT1, MOV1, BBS, BBC), the word instructions (MOVW, INCW, DECW, ADDW,
SUBW, CMPW), BRK (vector 0xFFDE; the SNES has no interrupt lines into the
SPC700, so there are no interrupt entries), and SLEEP and STOP as the
intrinsics `SLEEP` and `STOP`. The IPL ROM and the I/O registers belong to
the guest's memory map (`IoMap`), not to this crate.

Each bus cycle is in order: data cycles are `IoLoad`/`IoStore` placed
after the cycles before them; the instruction's own bytes, and the dummy
read of the byte after a one-byte opcode, are lift-time constants with
their cycle recorded; an internal cycle is its clock. A conditional
branch is one block: its taken path adds two internal cycles, which put
nothing on the bus, so the block charges them with a `TickIf` and exits
through a `Next::Select`. Under `Options::trace` the block also calls
`IDLE` for each internal cycle, which the SingleStepTests check compares.

```sh
cargo test -p relift-cpu-spc700
scripts/ci/spc700-sst.sh
```

SingleStepTests records three rounds of the SLEEP and STOP halt loop (a
read of the byte after the opcode, an internal cycle), as its emulator
ran a fixed number of cycles: the template runs the first round and the
per-CPU layer repeats it while the CPU is halted; the check's intrinsics
run the other two.

## Reuse

No Sail model of the SPC700 under a licence relift can use was found
(2026-12-25, GitHub and web search for "SPC700 Sail" and "spc700.sail").
The model is our own, written from the fullsnes and SNESdev wiki SPC700
pages and the SingleStepTests spc700 data (MIT); ares (ISC) was read for
facts only.
