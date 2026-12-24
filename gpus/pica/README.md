# gpus/pica

The shader units of the Nintendo 3DS GPU (DMP PICA200) as relift
translates them ahead of time (`relift-gpu-pica`):

- `isa`: the opcode table (formats 1, 1i, 1u, 1c, 2, 3, 4, 5, 5i and the
  operand-free ones), register spaces, operand descriptors, comparison
  operators and conditions.
- `decode`: instruction words into operations with their sources in the
  operation's order, whatever bits the encoding put them in.
- `disasm`: a listing in picasso's spelling, and `source`, which rebuilds a
  whole SHBIN as picasso source (procedures, labels, `.else`/`.end` blocks
  and the DVLE's `.in`/`.out`/`.setf`/`.seti`/`.setb`/`.gsh` settings).
- `shbin`: SHBIN files: the DVLB header, the DVLP (program words and
  operand descriptors) and each DVLE (entry point, constants, labels,
  output map, uniforms, geometry shader mode), plus the GPUREG_SH_OUTMAP
  words libctru derives from the output table.
- `f24`: the 24-bit float format and relift's reference arithmetic.
- `translate`: SPIR-V 1.5 for Vulkan (a vertex shader), plus a known-answer
  form (a compute entry point whose inputs and outputs are one storage
  buffer) that `relift-gpu-spvi` runs in the tests.

```sh
cargo run -p relift-gpu-pica --example picadis -- file.shbin [--source]
cargo test -p relift-gpu-pica
```

The picasso tests need devkitPro's `picasso` (`$RELIFT_PICASSO`,
`$DEVKITPRO/tools/bin/picasso` or `/opt/devkitpro/tools/bin/picasso`);
without it they pass without checking. They assemble the `.v.pica` sources
in `tests/fixtures` (no binaries are committed), parse and list the result,
rebuild the source with `source`, assemble that with `picasso -n` and
require the same program words (descriptor field aside), listing, entry
point, input mask, outputs, output map and constants. Every operation of
the opcode table occurs in some fixture.

## Why tables and not a generated model

relift generates CPU front ends from Sail. A GPU shader ISA is not a CPU,
and no Sail or other formal model of the PICA200 exists: its definition is
3dbrew's reverse-engineered page, about forty operations in ten fixed
formats. As with `gpus/r700`, the tables are written by hand in Rust from
that page and checked against picasso's encoder and the tests.

## Sources

- 3dbrew, "GPU/Shader Instruction Set" (formats, opcodes, operand
  descriptors, relative addressing, comparison operators, conditions,
  registers, "Floating-Point Behavior", "Control Flow") and "SHBIN".
- devkitPro picasso (MIT): its manual and the encoders in
  `picasso_assembler.cpp` for field positions, operand order of the
  inverted forms, condition bits and the DVLB layout its frontend writes;
  studied, not copied.
- libctru `shbin.h` and `DVLE_GenerateOutmap` (zlib): the SHBIN structure
  names and the output-map component ids; layouts only.
- No emulator source is used.

## Registers in the translation

Every register component is a `u32` function variable holding the f32 bit
pattern of an f24 value: every f24 value, subnormals included, is an f32
normal or zero, so a register is the f32 of its value. All arithmetic is
done on those bits with integer code (or with an f32 operation whose
result is then rounded to f24), so it does not depend on the host's float
controls. `f24.rs` holds the same rules for the tests.

Inputs (`v0..v15`) are rounded to the nearest f24 as they are loaded. The
vertex form reads attribute `n` from location `n`, the uniforms from set 0
binding 0 (`c0..c95`, then `i0..i3` as bytes, then the `b` bits), and
writes each DVLE output entry's components, in mask order, to a `vec4` at
location = the output type (position to `Position`; dummy outputs at
16 + register). The KAT buffer layout is in `translate::KAT_BINDING`.

## Arithmetic rules

"Documented" means 3dbrew's page states it (most from its hardware test
table); "assumed" means relift chose it where the page is silent.

| Rule | Status |
|---|---|
| f24 is 1.7.16, bias 63; registers have ±inf and NaN, no -0 | documented |
| Arithmetic flushes input and output subnormals to +0 (`mul(s, 2) = 0`, `mul(n, 0.5) = 0`) | documented |
| 0 × anything but NaN is +0 in MUL, MAD, DP3, DP4, DPH, DST (`inf * 0 = 0`, `NaN * 0 = NaN`) | documented |
| `+inf - +inf = NaN` | documented |
| A negated zero is +0 (so `rcp(-0) = rsq(-0) = +inf`) | documented |
| RCP: `rcp(0) = +inf`, `rcp(+inf) = 0`, `rcp(NaN) = NaN` | documented |
| RCP: `rcp(-inf) = +0` | assumed (follows from `rsq(rcp(-inf)) = +inf`) |
| RSQ: `rsq(-2) = NaN`, `rsq(+inf) = 0`, `rsq(-inf) = NaN`, `rsq(NaN) = NaN` | documented |
| MAX `a > b ? a : b`, MIN `a < b ? a : b` (NaN picks by position: `max(0, NaN) = NaN`, `max(NaN, 0) = 0`), no flush | documented |
| CMP does not flush (`cmp(s, 0)` is false for EQ) | documented |
| CMP LG = ordered and unequal, OR = ordered; NE unordered | documented (LG, OR); assumed (NE true for NaN) |
| MAD is not fused: the product is rounded, then the sum | documented |
| `1.0` halved 63 times compares equal to zero | documented (tested) |
| Results round to the nearest f24, ties to even | assumed |
| Results past the largest f24 become ±inf | assumed |
| A NaN result is `0x7fc00000` (no payload is kept) | assumed |
| DP3/DP4/DPH add `x + y + z (+ w)` left to right, each step rounded | assumed |
| RCP, RSQ, EX2, LG2: the host's f32 operation, then rounded to f24 | assumed (the hardware's error bound is unknown) |
| EX2 of -inf is 0, of large values inf; LG2(0) = -inf, LG2(<0) = NaN, LG2(+inf) = +inf | assumed (IEEE-style) |
| SGE/SLT with a NaN operand give 0.0 (ordered compares) | assumed |
| FLR of NaN is NaN; FLR flushes its input | assumed |
| MOV copies bits (no flush) | assumed |
| MOVA truncates toward zero; NaN gives 0 | documented (truncation); assumed (NaN) |
| LITP: `(max(x, 0), clamp(y, ±127.9961), 0, max(w, 0))`, cmp.x = x ≥ 0, cmp.y = w ≥ 0 | documented (127.9961 read as `128 - 2^-8`, the f24 value) |
| Relative constant reads: offsets outside -128..127 are not applied, the index is masked by 0x7f, past c95 reads (1, 1, 1, 1) | documented |
| Relative addressing of v and r registers is ignored | documented |
| aL wraps at 8 bits | assumed (the integer uniforms are bytes) |
| CMP ignores the destination mask | assumed (the page says it is unknown) |

## Flow control

The program is a dispatch loop over its blocks (`switch` on the program
counter). The CALL (4), IF (8) and LOOP (4) stacks are ring buffers whose
overflow drops the oldest entry. After each instruction the incremented
counter is checked against each stack's top; LOOP wins over IF over CALL
over a jump, and a jump only takes effect when no stack popped. LOOP and
IF pop at most once per instruction; the CALL stack pops on while its
returned address matches, and a fourth pop in a row does not update the
address (all documented). A CALL as the last word of a called block is
therefore dropped (its block pops at the same step), which is why picasso
pads such blocks with a NOP. LOOP runs `INT.x + 1` times with
`aL = INT.y`, adding `INT.z` after each iteration. BREAK pops the loop and
continues after it; BREAK with an empty loop stack hangs the hardware and
ends the invocation here. JMPU with NUM bit 0 inverts its test. A program
counter outside the program ends the invocation (relift's choice), as
does a step limit (`Options::max_steps`).

## Gaps

- Geometry shaders: EMIT and SETEMIT decode and list; translation stops
  with `Error::Unsupported` (census: 37 of 39 operations).
- The arithmetic marked assumed above needs hardware or Azahar runs (used
  as an unmodified binary oracle only); none were available to this crate.
- RCP/RSQ/EX2/LG2 are not bit-exact to the hardware: their precision is
  not documented.
- Writing the same output component twice (reported to hang the GPU) is
  not detected.
- DVOJ (unlinked object) files are not parsed.
- Uniform and attribute layout in the vertex form is a plain convention;
  linking to the fragment stage, attribute formats and the fixed-function
  output map registers are the runtime's job.
