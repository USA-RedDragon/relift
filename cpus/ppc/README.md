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
| `CellPpe` | PlayStation 3: Xenon's core design with VMX only (32 vector registers, no VMX128), a 128-byte `dcbz` line | 64-bit, SF = 1 |
| `Gekko` | GameCube: 32-bit 750CXe derivative | 32-bit |
| `Broadway` | Wii: 32-bit 750CL | 32-bit |

Games run with MSR[SF] = 0 (`lift::Options::mode64` sets SF = 1 for
64-bit Linux programs on Xenon): carries, overflows, CR0, the CTR
test of a branch and effective addresses use the low word. Xenon keeps
64-bit registers and the 64-bit-only instructions (Xbox 360 titles run
this way, as Xenia's corpus shows); a 32-bit profile refuses those
instructions at decode and keeps the high words of the registers zero.

State: every general-register instruction the 750 family and Xenon run
in user mode (157 encodings): integer and extended arithmetic, rotates and
shifts, compares, condition register logic and moves, branches, every load
and store form (update, indexed, byte-reversed, multiple, string
immediate and indexed), load and reserve with store conditional, traps, `sc`, `mftb`,
the fences and the cache instructions (`dcbz` and Xenon's `dcbz128` zero
their block). Most come from the Sail POWER model; what it lacks is
relift's own Sail in `sail/ext.sail`.

The FPU (`sail/fp.sail`, relift's own Sail in the model's style, 49
encodings): loads and stores, arithmetic, fused multiply-add, `fsel`,
`frsp`, the conversions, compares, sign moves and the FPSCR instructions,
with FPSCR exact (every exception bit, FR, FI, FPRF, the four rounding
modes, the ISA's NaN rules, what an enabled exception leaves unwritten).
IEEE arithmetic on finite operands is the cut `FpCore`, the pure intrinsic
`ppc.pure_fcore` (`src/fpcore.rs`, rounded once from the exact result).
Enabled overflow and underflow (OE, UE) give the ISA's exponent-adjusted
results, and non-IEEE mode (NI) flushes tiny results to zero and keeps
operands on the 750 (Dolphin's hardware test `cputest/ni.cpp`).
`fres` and `frsqrte` use the retained, profile-specific scalar calibration
values described in the [estimate specification](SPEC.md). The earlier
model referenced Dolphin's 750 tables (`Common/FloatUtils.h`, tested
on console by `cputest/reciprocal.cpp`) and RPCS3's Cell PPE tables for
Xenon. The latter agree with Xenia's recorded reciprocal square-root
values, but were not checked on a Xenon. Xenon cases outside the modeled
range (subnormal `frsqrte` input and `fres` outside the normal single
result range) retain the `FP_UNKNOWN` guard.

Where Xenon's floating point differs from the 750's (checked by
`xenon_floating_point_differences` and the tests named here):

- Non-IEEE mode: the Cell PPE, Xenon's core design, gives divide and
  square root results under NI only to within 1 or 2 ULP of IEEE (IBM's
  Cell Broadband Engine Programming Handbook 1.1, table A-1), and no
  source gives the values, so on Xenon every arithmetic instruction under
  NI leaves through `FP_UNKNOWN`. IEEE mode is the default (the same
  handbook's ABI table) and exact.
- `fres` and `frsqrte`: each CPU's own tables (above).
- `fsqrt`, `fsqrts`, `fctid`, `fctidz` and `fcfid` are Xenon's only.
- `mcrxr` is the 750's only: the Cell PPE does not implement it
  (handbook A.2.4.1).
- The 750 rounds a single multiply's C operand first and fills ps1 on
  single results; Xenon does neither.
- `mffs` high word: 0 on Xenon, 0xFFF80000 on the 750.

Paired singles (Gekko and Broadway only; `sail/paired.sail`): every FPR
is a pair (ps0 is `f<n>`, ps1 the slot `p<n>`), with GQR0 to GQR7 and
HID2 through mtspr and mfspr. The moves follow what Dolphin's hardware
test `cputest/pairedmove.cpp` records on the consoles (ps0 rounded to
single in the FPSCR mode with the double exponent kept, ps1 passed
through, the estimates truncated). The current `tests/paired` suite uses
examples based on Appendix B of IBM's 750CL manual and includes selected
750 estimate results from black-box checks of the prior relift core. It
is not the earlier 53-operand Dolphin test sweep. Single
results and `lfs` fill both halves, and a single-precision multiply
rounds its C operand to 24 fraction bits first; both are from Dolphin's
interpreter, not checked on hardware. Quantized loads and stores convert
through the GQR type and scale (`ppc.load_if` and `ppc.store_if`, since
the access size is known only at run time); a quantized store of a NaN
to an integer type leaves through `FP_UNKNOWN`. Xenon decodes these
opcodes as nothing (VMX takes them). Not yet: dcbz_l and supervisor
instructions.

VMX (Xenon only; `sail/vmx.sail`): the integer, logical, compare, shift,
rotate, merge, splat, permute, select, pack, unpack, multiply and
multiply-sum instructions, VSCR moves, and the vector loads and stores,
including the Cell PPE's `lvlx`, `lvrx`, `stvlx` and `stvrx` (and their
`l` forms), with vector registers `v0` to `v127` (VMX128's 96 more) and
VSCR. Element loads (`lvebx`, `lvehx`, `lvewx`) load the whole aligned
quadword, as Xenia does; `vsl` and `vsr` shift by element 15 of vB, as
QEMU does. Checked by Xenia's vector corpus (`tests/xenia_vec_kat.rs`:
every test whose instructions the model has gives its answers; the rest
is the `VEC_OUTSIDE` ratchet) and by `tests/prog/vmx.c`, which runs each
instruction over edge vectors and matches `qemu-ppc64 -cpu 970` and
QEMU's default POWER CPU.

VMX floating point (`sail/vmxfp.sail`, from the Power ISA 3.1 Vector
Facility): add, subtract, multiply-add, negative multiply-subtract,
maximum, minimum, the four roundings to integer, conversions both ways
with SAT, the four compares with CR6, and the estimates, under VSCR NJ.
`vmaddfp` and `vnmsubfp` round the product to single before adding,
because Xenia's corpus expects that and Xenia keeps its fused path off so
its tests pass, while the ISA and the Cell PPE fuse. The current estimate
tables sample a pinned relift gate whose Cell PPE model used RPCS3 as a
reference; see the [estimate specification](SPEC.md#vmx-sampled-functions-not-coefficients).
Neither choice has been checked on a Xenon.
`tests/prog/vmxfp.c` covers the rest, with NJ off and on, against
`qemu-ppc64 -cpu 970` and the default CPU.

VMX128 (`sail/vmx128.sail`): Xenon's encodings in opcodes 4, 5 and 6
with 7-bit register fields, from Xenia's opcode table and field layouts,
since no public manual describes them: the VMX counterparts on all 128
registers, plus vmaddfp128, vmaddcfp128, vnmsubfp128, the dot products
vmsum3fp128 and vmsum4fp128, vpermwi128, vrlimi128, and vpkd3d128 and
vupkd3d128 (Direct3D vertex formats). Every vector instruction of
Xenia's opcode table (239) decodes to its namesake, and all 314 Xenia
vector tests pass (the extractor encodes VMX128 itself, since llvm-mc
does not know it). The dot product's summation order and the half
conversions follow Xenia, not a Xenon. The plan is in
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
- `tests/kat.rs` also runs Xenia's 44 floating-point tests
  (`tests/xenia_fp_kat.rs`) and checks the FPSCR rules QEMU does not model
  (FR, single-precision classes, unordered `fcmpo`, `mtfsb1`, the
  undefined high word of `fctiw` on each CPU).
- `tests/program.rs`: `tests/prog/kat.c` (compiled C),
  `tests/prog/gpr.c` (inline assembly for the instructions compilers
  rarely emit) and `tests/prog/fp.c` (every floating-point instruction
  over 28 edge-case operands in the four rounding modes, results and
  FPSCR), built for 32-bit and 64-bit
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
