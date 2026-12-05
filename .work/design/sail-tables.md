# Sail templates as data: one shared tables path (lane x86-tmpl-size, 2026-12-05)

Claims marked [measured] come from this lane's runs on branch
`a64-code-size` (31b737486, 7956db878, 872b9e3ff on 1c39cdd06); [read]
from sources; [plan] are proposals; [estimate] follow from the measured
model below.

## 1. Why: the arm64 release link's memory is machine code [measured]

- The macOS release job builds relift on `macos-latest` (3 M1 cores,
  7 GB). The aarch64-apple-darwin fat-LTO link of 1c39cdd06 peaked at
  10.7 GB (main 664f9d6e5: 8.4 GB, already swapping before x86).
- LLVM's AArch64 machine outliner keeps every function's machine code
  until codegen ends. `llc` on the saved post-LTO module: 10.86 GB with
  it, 3.66 GB without, 760 bytes of code apart. Jacob kept it on, so the
  code must shrink.
- Peak against code, over cuts of that module (outliner on, as CI):
  peak = 0.31 GB + 0.253 GB per MB of `__text`. The real link reads
  about 4% under the model.

| state | `__text` | link peak |
|---|---|---|
| 1c39cdd06 | 41.7 MB | 10.7 GB |
| + z80 as data (31b737486) | 32.2 MB | 8.5 GB |
| + arm64 builder runs as tables (7956db878) | 25.6 MB | 6.5 GB |
| + strict passes, x86 comma fix (872b9e3ff) | about 22.5 MB [estimate, from the model] | 5.76 GB |

- Lift time did not move [measured, perf instruction counts of relift's
  own threads, interleaved rounds]: arm64 corpus go_timers 0.995, x86-64
  go_timers 1.002, FE's sdk module (44,266 functions) templates are about
  1% of lift+emit, `tab::run` 0.1%. Emitted C identical on Cool Spot (SMS)
  and FE sdk.

## 2. What exists now: three copies [read]

| CPU | generator pass | lift-time interpreter | coverage |
|---|---|---|---|
| z80 | `cpus/z80/gen/src/tables.rs` | `cpus/z80/src/lift/tab.rs` | whole templates (57 statement shapes, all of them) |
| arm64 | `cpus/arm64/gen/src/tables.rs` | `cpus/arm64/src/lift/sail/tab.rs` | runs of 2+ builder calls on slots |
| x86 | `cpus/x86/gen/src/tables.rs` | `cpus/x86/rt/src/lift/tab.rs` | runs of 2+ builder/state calls, helper slot maps (`run_at`) |

Each pass works on the formatted text the generator wrote, and each now
fails the generator on a table-shaped call it does not read (file:line),
leaving only operands no table can hold (scalars, local values, computed
registers) as code.

## 3. The shared path [plan]

1. `core/sail/src/tables.rs` (generator side, one copy): reads a formatted
   generated file, flattens `vN` to slots `v[N]`, turns runs into tables,
   dedupes them, and fails on a recognized call it cannot read. A CPU
   gives a small `TablesSpec`: the state calls it allows in tables
   (register get/set, byte marks), the slot form (`v[N]` or the helper
   map `v[usize::from(i_v[N])]`), and the import paths of its runtime.
2. `core/rtables` (new crate, lift time only, depends on `relift-ir`):
   the `Op` enum (builder ops plus state hooks) and `run`/`run_at`,
   generic over a small `State` trait the CPU's `St` implements (`get`,
   `set`, `used`). Never linked into emitted code or the runtime; the
   charter row says so.
3. Every `cpus/*/gen/regen.sh` ends with `relift-sail-tables FILE...`, a
   binary of `core/sail`. One line per CPU.
4. Moves: x86 and arm64 onto the shared pass and crate first (their ops
   are the same set); z80 keeps its whole-template form, which becomes
   the shared pass's second mode (section 4).
5. New generators join by the regen.sh line [read, sizes today]:

| generator | lane | templates | generated lines | builder calls as code |
|---|---|---|---|---|
| ppc | ppc | 484 | 125,423 | 97,471 |
| spu | ps3 | 186 | 16,535 | 10,646 |
| mips | gate | 169 | 8,704 | 1,816 |

   All three name values `vN` and use the same call shapes (extract,
   konst, concat, cmp, zext, bin), so the arm64 mode fits them as is.
   [estimate] ppc is about arm64's size before step 3: tables there keep
   the next arm64 link from growing by about 2-3 GB.

## 4. Next cut: x86 shared helpers as programs [plan]

What is left in x86 after 872b9e3ff [read]: 3,342 shared helpers (5.6 MB
of code before the comma fix) whose builder calls are now mostly in
tables, but which keep their scalar control flow: about 9.5k scalar ifs
and value-ifs, 4k state calls, scalar arithmetic and compares, and the
slot-map indirection. Per-opcode crates: 15k helper calls, 11k decode
conditions, 12k undefined returns, 6k byte marks (2.5 MB).

The second mode of the shared pass writes a whole function as a program:
- typed scalar slots (bool, u128, i128) beside the value slots;
- ops for scalar arithmetic and compares the generator emits (the
  `rt::` helpers by name, the operators by kind);
- builder calls whose operands may be scalar slots (`konst(w, s[k])`);
- value-ifs (`v[d] = if s[c] { v[a] } else { v[b] }`) and forward skips
  for scalar `if` blocks (no loops: the generator emits none);
- the state calls and the helper slot map, as now.
z80 already is this mode with fewer ops.

[estimate] Helpers as programs: -4 to -5 MB of code, -1.0 to -1.3 GB:
the link at about 4.5-4.8 GB. With the per-opcode crates too (-2.5 MB,
-0.6 GB): about 4.0-4.2 GB. Below 5 GB either way, leaving room for ppc.

Exactness, as for every step: the x86 lifted IR byte-identical on every
KAT input and the opcode x ModRM sweep, regen-exact from Sail, tests-x86;
lift time by perf instruction counts on cxx_exceptions/go_timers (x86-64)
and Neverball, interleaved, reported with where the time goes if it moves
by more than about 2%.

## 5. Order [plan]

1. Shared pass and crate; move x86 and arm64 onto them (no output
   change: the generated files are identical text apart from imports).
2. Whole-function mode; z80 onto it (identical tables).
3. x86 helpers as programs; measure link peak and lift time.
4. Per-opcode x86 crates, if the link is not at or under 5 GB.
5. ppc, spu, mips: the regen.sh line, in their lanes.
