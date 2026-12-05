# cpus/spu

The Cell Broadband Engine SPU frontend (`relift-cpu-spu`): a decoder and a
lifter to `relift-ir` for the PlayStation 3's Synergistic Processor Units.
The decode table and the lifting templates are generated from Sail by
`cpus/spu/gen`: `sail/spu.sail` and `sail/prelude.sail` are relift's own
model (MIT), written from IBM's Synergistic Processor Unit Instruction Set
Architecture, Version 1.2 (2007), since no Sail model of the SPU exists.
The generated files are committed and never edited by hand.

State: every instruction of SPU ISA 1.2 chapters 3 to 8, 10 and 11 (166
encodings); floating point (chapter 9) comes next
(`.work/design/ps3-guest.md`). No guest uses the crate yet.

| Class | Instructions |
|---|---|
| `ldst` | `lqd`, `lqx`, `lqa`, `lqr`, `stqd`, `stqx`, `stqa`, `stqr`, `cbd` to `cdx` |
| `const` | `il`, `ilh`, `ilhu`, `ila`, `iohl`, `fsmbi` |
| `int` | add, subtract, carry and borrow (with the extended forms), the multiplies, `clz`, `cntb`, `fsm*`, `gb*`, `avgb`, `absdb`, `sumb`, sign extensions, the logical instructions and their immediate forms, `orx` |
| `shift` | word and halfword shifts, rotates and rotate-and-mask (logical and algebraic), the quadword shifts and rotates by bits and bytes, `selb`, `shufb` |
| `cmp` | `ceq*`, `cgt*`, `clgt*` on bytes, halfwords and words, with their immediate forms |
| `branch` | `br`, `bra`, `brsl`, `brasl`, `bi`, `bisl`, `bisled`, `iret`, `brz`, `brnz`, `brhz`, `brhnz`, `biz`, `binz`, `bihz`, `bihnz` |
| `halt` | `heq`, `hgt`, `hlgt` and their immediate forms |
| `hint` | `hbr`, `hbra`, `hbrr` (no architected state) |
| `control` | `stop`, `stopd`, `nop`, `lnop`, `sync`, `dsync`, `mfspr`, `mtspr` |
| `channel` | `rdch`, `wrch`, `rchcnt` |

Local store addresses are IR addresses from 0 to 256 KiB (`LS_SIZE`): the
model masks every address by LSLR and aligns it to 16 bytes, so a lifted
access never leaves the store, and the runtime runs SPU code with the
thread's local store as its memory.

What the runtime gives the lifted code (`lift/mod.rs`):

- exits: a branch's target (constant, computed, or under a condition);
  `brsl`, `brasl` and `bisl` are calls, `bi` through r0 (the ABI's link
  register) is a return;
- `stop` and `stopd` end the block with the trap `STOP | signal` after
  the instruction (`stopd`'s signal is `STOPD`); a halt whose condition
  holds is the guard `HALT` at the instruction;
- channels through the intrinsics `spu.rdch`, `spu.wrch` and
  `spu.rchcnt`, which may wait; `bisled`'s external condition through
  `spu.ext_cond`; an indirect branch's E or D bit through
  `spu.set_interrupts`; `iret` returns to the slot `srr0`.

Where the ISA leaves a choice, the model says so in `control.sail`: an
indirect branch with E and D both set is reserved, so its encoding is
undefined; `mfspr` gives zero and `mtspr` does nothing, since the Cell
BE's SPU defines no special-purpose registers.

```sh
cargo test -p relift-cpu-spu
```

Tests, run on the IR interpreter:

- `tests/kat.rs`: the cases the ISA states outright (the generate-controls
  masks of Appendix B, `shufb`'s constant selectors, the constant-formation
  and form-select-mask results, the address masking of every load and
  store form; branch targets, links, LSLR wrap and exit kinds; halts,
  stops and their signals; the channel calls); and every register
  instruction (116 encodings) against a reference written in the test
  from the ISA's register transfer language, independently of the model,
  over 400 random and edge-case operand sets each.
- `tests/program.rs`: the end-to-end check. `tests/prog/kat.c`, integer
  work (byte, halfword and word loads and stores, multiplies, shifts and
  rotates, 64-bit carries, compares and branches, recursion, a switch),
  is compiled for the SPU by `tests/prog/build.sh` with the PS3
  toolchain's `spu-gcc` (`PS3DEV`, GCC 16.1.0, `-O2`) into
  `tests/prog/kat.elf` (committed, 7 KiB), and lifted one instruction at a
  time from `_start` to its `stop`: about 78,000 instructions over 70
  distinct mnemonics. Its 21 result words must equal
  `tests/prog/expected.txt`, which `build.sh` writes from the same C
  compiled for the host. That is a valid oracle only because the program
  is integer, bit and shuffle work with no floating point (the SPU's
  single precision is not IEEE); floating-point known answers come from
  the ISA's rules instead.

No SPU hardware is available, so no result here is checked on a console.
