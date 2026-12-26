# relift-palm-analyze

Ahead-of-time code discovery for Palm OS databases (`guests/palm/README.md`
and the crate docs list what it resolves): 68k code segments from `code 1`
and the `code 0` jump table, calls through the jump table, PC-relative
switch tables, code pointers passed to callback-registering system traps,
library dispatch tables, every `TRAP #15` call site by trap word, and
`ARMC`/`armc` PNOlets through `relift-cpu-arm32-analyze` (ARMv5TE by
default, ARMv4T with `--v4t`). Every transfer it cannot prove is listed
with its shape; nothing is guessed.

`relift-palmdb functions <db> [--json] [--v4t]` prints the functions by
bank and offset, the trap sites and the unresolved transfers, with a
summary line.

## Measured on the synthetic fixtures

`synth::patterns`, `synth::library` and `synth::arm_app`, built from 68000
and ARM instruction words (`tests/discover.rs` asserts the exact sets):

| fixture | functions found | expected | unresolved (expected) |
|---|---:|---:|---|
| patterns (jump table, LoadSeg and loaded entries, FrmSetEventHandler callback, switch table) | 6 | 6 | 1: `jsr (a0)` through a global (data 0 relocation) |
| library (dispatch table of 4; the stubs `jmp` to two shared tails, walked as part of each stub) | 5 | 5 | 0 |
| arm_app (BL, BLX to Thumb, `blx` through call68KFuncP) | 3 ARM + 1 68k | 3 + 1 | 1: the call back to 68k |

## Limits

- `data 0` relocation sections are not read (their layout is not
  public): a call through a code pointer kept only in initialised
  globals is a stop report until the runtime or a later stage resolves it.
- Library traps (`0xA800` up) are recorded by trap word; their meaning is
  each library's own.

## Oracle

The plan's oracle, traces of executed PCs from an emulator running a
user-supplied ROM over homebrew apps, is local only and out of scope for
this crate's tests; no ROM or app data is in the repository.
