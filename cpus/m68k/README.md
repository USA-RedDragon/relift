# relift-cpu-m68k

The Motorola 68000: `decode` (an operation word's form), the register file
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
