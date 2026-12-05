# cpus/ppc

The PowerPC frontend (`relift-cpu-ppc`): a decoder and a lifter to
`relift-ir` for the PowerPC CPUs relift targets, one profile per CPU. The
decode table and the lifting templates are generated from Sail by
`cpus/ppc/gen`: `sail/power.sail` is the Sail IBM POWER model of
rems-project/sail (BSD-2-Clause, `NOTICE-sail-power`), ported to current
Sail; `sail/prelude.sail` is relift's own (MIT): the state, the cut line
and the helpers. The generated files are committed and never edited by
hand.

| Profile | CPU | Mode |
|---|---|---|
| `Xenon` | Xbox 360: 64-bit PowerPC, three cores of two threads | 64-bit |
| `Gekko` | GameCube: 32-bit 750CXe derivative | 32-bit |
| `Broadway` | Wii: 32-bit 750CL | 32-bit |

Games run with MSR[SF] = 0 (`lift::Options::mode64` sets SF = 1 for
64-bit Linux programs on Xenon): carries, overflows, CR0, the CTR
test of a branch and effective addresses use the low word. Xenon keeps
64-bit registers and the 64-bit-only instructions (Xbox 360 titles run
this way, as Xenia's corpus shows); a 32-bit profile refuses those
instructions at decode and keeps the high words of the registers zero.

State: every general-register instruction the 750 family and Xenon run
in user mode (155 encodings): integer and extended arithmetic, rotates and
shifts, compares, condition register logic and moves, branches, every load
and store form (update, indexed, byte-reversed, multiple, string
immediate), load and reserve with store conditional, traps, `sc`, `mftb`,
the fences and the cache instructions (`dcbz` and Xenon's `dcbz128` zero
their block). Most come from the Sail POWER model; what it lacks is
relift's own Sail in `sail/ext.sail`. Not yet: the FPU, VMX and VMX128,
paired singles and supervisor instructions. The plan is in
`.work/design/ppc-guests.md`. No guest uses the crate yet, and there is no
runtime CPU layer.

```sh
cargo test -p relift-cpu-ppc
```

Tests:

- `tests/kat.rs`: Xenia's PowerPC test corpus (`tests/xenia_kat.rs`, the
  1,078 tests on general registers only, BSD-3-Clause) on the Xenon
  profile, all of them; the
  32-bit profile's mode rules; branch kinds; the 750's results for a
  division by zero.
- `tests/program.rs`: `tests/prog/kat.c` (compiled C) and
  `tests/prog/gpr.c` (inline assembly for the instructions compilers
  rarely emit), built for 32-bit and 64-bit
  big-endian PowerPC Linux by `tests/prog/build.sh` (clang and ld.lld, no
  libc), lifted one instruction at a time and run on the IR interpreter;
  its output must equal QEMU's (`tests/prog/expected.txt`, from
  `qemu-ppc`, `qemu-ppc -cpu 750cl` and `qemu-ppc64`).

On the 750 family the `mtocrf` and `mfocrf` encodings are `mtcrf` and
`mfcr` (bit 11 is reserved there; Dolphin's interpreter, checked by its
hardware tests).

Undefined results. Where the ISA leaves a result undefined, the profile
gives the CPU's: a division by zero or a signed overflow gives all ones
for a negative signed dividend and zero otherwise on the 750 family
(Dolphin's interpreter, checked by its hardware tests); the high word of
`mulhw` in 64-bit mode is its result's sign on Xenon, as Xenia gives. The
Xenon values are not yet checked against hardware.
