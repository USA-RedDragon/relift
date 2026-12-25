# relift-cpu-m68k

The Motorola 68000 and the Philips SCC68070 (`Variant::M68070`, the
overlay `sail/m68070.sail` after `sail/m68000.sail`, templates in
`src/lift/generated070/`): `decode` (an operation word's form), the register file
(`regs`) and the lifting templates generated from the m68k-sail model
(MIT) with our overlay `sail/m68000.sail` by `gen` (see
`gen/README.md`). No guest uses it yet; the `Frontend` comes next.

`tests/sst.rs` checks every template on the IR interpreter against
SingleStepTests 680x0 (68000 v1), which is not in the repository:

    RELIFT_M68K_SST=/path/to/680x0/68000/v1 cargo test -p relift-cpu-m68k --test sst -- --nocapture

At the committed templates: state 996,320 and clocks 1,000,060 of
1,000,060 cases. The remaining state failures are ASR (3,736, where
SingleStepTests disagrees with the PRM and ares agrees with the model),
ASL.b (2 corrupt cases), DIVU (1, the stacked PC of a zero divide) and
NOT.l (1, self-modifying prefetch, a checker limit).

The SCC68070 differs where the Philips PCB68070 datasheet (development
data, November 1985) says it does, and `tests/m68070.rs` checks each
difference: the address is never cut to 24 bits (its instructions are named
by their 32-bit address, and site, exception and entry blocks by
`Variant::site_addr`, `xsite_addr` and `entry`, the 68000's fields 8 bits
higher); every exception stacks the 68010-style short frame with a
format/vector word (format $0), bus and address error the 17-word 68070
long format $F; RTE pops by the format word and raises a format error
(vector 14) for any other; the vector table is fixed at 0 (no VBR); MOVE
from SR stays unprivileged as the datasheet lists it; and the clocks are
those of its Tables 7-19 (3 internal clocks on every instruction, one
instruction-stream read at its end, constant MULU/MULS 76, DIVU 130, DIVS
at most 169). What the datasheet does not settle is marked [unverified] in
the overlay: the long frame's internal words, DIVS's operand dependence,
the clocks of TRAP, TRAPV, CHK, zero divide and the SR immediates, reset
and the order of the frame writes. No SCC68070 test suite has been run.
Its on-chip peripherals (UART, timers, I2C, DMA, MMU) are a machine's.
