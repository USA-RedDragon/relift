# MC6809 oracle (MAME m6809)

Bus-cycle-exact MC6809 test vectors for the 6809 Sail model and its lifting
templates, in the style of SingleStepTests. No public 6809 suite exists, so
`gen.py` writes random cases and `m6809-step` runs each one instruction through
MAME's `m6809` core and records the final state and every bus cycle.

MAME's m6809 core is BSD-3-Clause (Nathan Woods, Olivier Galibert). It is
fetched at a pinned commit and checked by sha256, never vendored, and the
stepper is a separate process nothing in relift links. `build.sh`, `gen.py`,
`hand-check.py`, `m6809-step.cpp` and `shim/` are MIT.

## Pinned source

`https://github.com/mamedev/mame` commit `6065dea60b64442a9a64076c61c2093893e6d400`
(master of 2026-12-24), `src/devices/cpu/m6809/`: `m6809.cpp`, `m6809.h`,
`m6809inl.h`, `m6809.lst`, `base6x09.lst`, `m6809make.py`. The sha256 of each
file is in `build.sh`.

## Build

    check/oracle/m6809/build.sh [cache dir] [build dir]

Needs curl, sha256sum, python3 and clang++ (`CXX` overrides). It fetches the six
files into `<cache>/src` (default `~/.cache/relift/m6809-oracle`), runs
`m6809make.py` to produce `m6809-gen.hxx`, and compiles one translation unit,
`m6809-step.cpp`, which includes MAME's `m6809.cpp` over the shim in `shim/`
(stand-ins for `emu.h`, `logmacro.h` and `6x09dasm.h`: device base class,
address-space reads and writes, icount, state registration, no-op debugger
hooks). Output: `<build>/bin/m6809-step`.

`shim/cpu/m6809/m6809.hxx` wraps the generated state machine with macros that
tag MAME's `dummy_vma`, `dummy_read_opcode_arg` and `eat` calls, so the stepper
can tell dummy and idle cycles from real reads. The stepper makes the core's
`private` and `protected` public to load and read its registers.

## m6809-step

One JSON case per line on stdin; the same case plus results on stdout:

    {"name","initial":{"pc","s","u","x","y","a","b","dp","cc","ram":[[addr,val],..]},
     "fill":N, "irq":"nmi|firq|irq|reset", "wake":"nmi|firq|irq"}

Output adds `final` (same fields), `cycles`, `ticks`, `halted`, `halt_at`.

- `cycles`: bus log of the one step in cycle order, `[addr, value, kind]`, kind
  `read`, `write` or `dummy` (MAME's VMA cycles at `$FFFF` and its dummy reads).
  A cycle MAME spends with no bus access is `[null, null, "idle"]`. `ticks` is
  MAME's cycle count and equals `len(cycles)`.
- Memory is 64 KiB. Bytes in `initial.ram` are used as given; any other byte the
  step reads is filled from a hash of its address and `fill` and added to the
  output's `initial.ram`, so every output case is self-contained. `final.ram`
  lists every byte of `initial.ram` and every byte read or written, after the
  step.
- `irq`: the line is asserted before the step. NMI is armed as if S had been
  loaded (MAME ignores NMI before that). IRQ and FIRQ are taken only if CC's I
  or F bit is clear, otherwise the instruction at `pc` runs. `reset` runs MAME's
  reset (DP=0, I and F set) and the vector fetch from `$FFFE`.
- `CWAI` and `SYNC` halt inside MAME's core. With no `wake` the step ends at the
  halt (`halted:true`). With `wake` the stepper asserts that line and resumes
  once: CWAI goes on to the vector fetch, SYNC to its exit cycle.
- Undefined opcodes run as MAME maps them (listed by `gen.py --list`, with
  `(default)` for unmapped ones). Unlisted page 2/3 opcodes run as page 1 with
  the prefix dropped. The oracle is MAME: an undocumented form is only as good
  as MAME's table.

## gen.py

    python3 -I gen.py [--lst m6809.lst] [--step m6809-step] [--out DIR] [-n N] [--seed S] [--list] [--only FORM,..]

Deterministic per seed. One file per opcode of page 0 (`00.json` ... `ff.json`,
all 256), page 2 (`10_8e.json`) and page 3 (`11_3f.json`), the prefix chains,
five fall-through prefixed opcodes, `irq_{nmi,firq,irq,reset}`,
`cwai_{nmi,firq,irq,halt}` and `sync_{nmi,firq,irq,halt}`: 343 forms. Cases have
random registers (mostly uniform, some edge values, some near PC), random
operand bytes (random postbytes for indexed forms) and random bytes around S, U,
X, Y and a direct-page address. Without `--step` it writes the stepper input;
with it, the finished files (a JSON array, one case per line).

## hand-check.py

`hand-check.py DIR` compares cycle counts of common instructions with the
Motorola MC6809/MC6809E programming manual figures, including indexed-postbyte
extras and PSH/PUL register counts.
