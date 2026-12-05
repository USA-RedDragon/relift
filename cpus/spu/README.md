# cpus/spu

The Cell Broadband Engine SPU frontend (`relift-cpu-spu`): a decoder and a
lifter to `relift-ir` for the PlayStation 3's Synergistic Processor Units.
The decode table and the lifting templates are generated from Sail by
`cpus/spu/gen`: `sail/spu.sail` and `sail/prelude.sail` are relift's own
model (MIT), written from IBM's Synergistic Processor Unit Instruction Set
Architecture, Version 1.2 (2007), since no Sail model of the SPU exists.
The generated files are committed and never edited by hand.

State: the memory, constant-formation, integer and logical, and shift and
rotate instructions (112 encodings, ISA chapters 3 to 6):

| Class | Instructions |
|---|---|
| `ldst` | `lqd`, `lqx`, `lqa`, `lqr`, `stqd`, `stqx`, `stqa`, `stqr`, `cbd` to `cdx` |
| `const` | `il`, `ilh`, `ilhu`, `ila`, `iohl`, `fsmbi` |
| `int` | add, subtract, carry and borrow (with the extended forms), the multiplies, `clz`, `cntb`, `fsm*`, `gb*`, `avgb`, `absdb`, `sumb`, sign extensions, the logical instructions and their immediate forms, `orx` |
| `shift` | word and halfword shifts, rotates and rotate-and-mask (logical and algebraic), the quadword shifts and rotates by bits and bytes, `selb`, `shufb` |

Compares, branches, halts, hints, floating point, control and channel
instructions come next (`.work/design/ps3-guest.md`). No guest uses the
crate yet.

Local store addresses are IR addresses from 0 to 256 KiB (`LS_SIZE`): the
model masks every address by LSLR and aligns it to 16 bytes, so a lifted
access never leaves the store, and the runtime runs SPU code with the
thread's local store as its memory.

```sh
cargo test -p relift-cpu-spu
```

Tests (`tests/kat.rs`), run on the IR interpreter:

- the cases the ISA states outright: the generate-controls masks
  (Appendix B), `shufb`'s constant selectors, the constant-formation and
  form-select-mask results, and the address masking of every load and
  store form;
- every register instruction against a reference written in the test
  from the ISA's register transfer language, independently of the model,
  over 400 random and edge-case operand sets each (98 encodings).

No SPU toolchain or hardware is available, so no compiled SPU program
checks the model yet.
