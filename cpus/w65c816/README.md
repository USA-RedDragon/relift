# cpus/w65c816

The WDC 65C816 frontend (`relift-cpu-w65c816`): the decoder that picks an
instruction's template and the lifter to `relift-ir`. Every template is
generated from our own Sail model `sail/w65c816.sail` (`gen/README.md`);
the generated file is committed.

All 256 opcodes have a template in each of five template sets: emulation
mode (E set, M and X 1, the stack in page 1, the 6502 wraps) and native
mode with each of the four widths of M and X. E, M and X are lift-time
values of the model, as `Page` is in the Z80 model, so a template knows
its register widths and its stack and direct page rules. A block address
carries the set (`block_addr`, the mode field above the 24-bit address):
the decoder and frontend take it from there, or from `Options::mode` for
an address without one.

The instructions that change E, M or X (REP, SEP, XCE, PLP, RTI and the
RESET entry) write the `fe`, `fm` and `fx` slots and end their block; the
exit names the block of the new set, at lift time when the new flags are
known (REP and SEP) and computed from the slots otherwise (XCE, PLP,
RTI), so discovery goes on in the right set. Every other block keeps its
set in its exits.

The model covers the data bank, the direct page (one more cycle when the
low byte of D is not 0, the emulation-mode page wrap when it is 0),
24-bit addressing with the bank carries of indexing and the bank wraps of
PC and the stack, decimal mode at 8 and 16 bits, MVN and MVP (one byte
per execution: PC stays on the instruction until A wraps to 0xFFFF), WAI
and STP as the intrinsics `WAI` and `STP`, BRK and COP, and the IRQ, NMI,
ABORT and RESET entries with the native and emulation vectors.

Each bus cycle is in order: memory cycles are `IoLoad`/`IoStore` placed
after the cycles before them, the instruction's bytes are lift-time
constants, and an internal cycle is its clock (a `TickIf` when it depends
on the low byte of D, a page crossing or a taken branch). Under
`Options::trace` the block also calls `IDLE` for each internal cycle with
the address on the bus and `CYCLE` with the kind of each memory cycle (a
vector pull, a locked read-modify-write cycle, the emulation-mode dummy
write), which the SingleStepTests check compares.

```sh
cargo test -p relift-cpu-w65c816
scripts/ci/w65c816-sst.sh
```

The SingleStepTests initial states with E set give S any high byte; the
CPU keeps it at 1 in emulation mode, so the check sets it to 1, as every
final state of those cases has it.

## Reuse

No Sail model of the 65C816 or the 65xx family under a licence relift can
use was found (2026-12-25, GitHub and web search for "65816 Sail" and
"6502 Sail"; see `cpus/mos6502`). The model is our own, written from the
WDC W65C816S datasheet, the fullsnes and SNESdev wiki CPU pages, and the
SingleStepTests 65816 data (MIT); ares (ISC) was read for facts only.
