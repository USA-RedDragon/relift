# gpus/r700

AMD R600/R700 shader microcode as the Wii U GPU (Latte, an R7xx part) runs
it (`relift-gpu-r700`):

- `isa`: the opcode tables (CF, CF ALU, ALU OP2/OP3 with each
  instruction's unit and source count, VTX, TEX, vertex data formats, ALU
  source selects).
- `decode`: CF programs, ALU clauses split into instruction groups with
  their literal constants and unit assignment, and fetch clauses.
- `disasm`: a listing in the spelling of the GX2 shader assembler's
  sources (wut's `.vsh`/`.psh` samples).
- `gfd`: GFD (`.gsh`, Gfx2) files and their `GX2VertexShader` and
  `GX2PixelShader` headers.
- `translate`: SPIR-V 1.5 for Vulkan, plus a known-answer form (a compute
  entry point whose inputs and outputs are one storage buffer) that
  `relift-gpu-spvi` runs in the tests.

```sh
cargo run -p relift-gpu-r700 --example r700dis -- file.gsh [out-dir]
RELIFT_WUT_SAMPLES=<wiiu-examples>/graphics/gx2 cargo test -p relift-gpu-r700
```

## Sources

- AMD, "R700-Family Instruction Set Architecture", March 2009
  (<https://www.x.org/docs/AMD/old/R700-Family_Instruction_Set_Architecture.pdf>).
  Field layouts are §10 (CF_WORD0/1, CF_ALU_WORD0/1,
  CF_ALLOC_EXPORT_WORD0/1_{BUF,SWIZ}, ALU_WORD0, ALU_WORD1_OP2/OP3,
  VTX_WORD0..2, TEX_WORD0..2); group and unit rules are §4.3, §4.4, §4.6
  and §4.7; outputs §4.9; arithmetic the instruction pages of §9.2.
  Section numbers in the sources are this document's.
- The GFD container and GX2 shader structures: wut's `libgfd` and
  `include/gx2/shaders.h` (zlib licence; layouts only, no code).
- SPI_PS_INPUT_CNTL fields: AMD's R6xx/R7xx 3D register guide (as
  `gpus/latte` tabulates it).
- Behaviour where the document is silent is checked against Cemu runs only
  (no emulator source is used), except the one flow-control fact below
  taken from decaf-emu's source (behaviour only, no code).

Two places where the document disagrees with itself, and the choice made:

- §4.7.1 gives `ALU_SRC_KCACHE1_BASE = 144`; the §10.2 microcode table
  gives kcache bank 1 as selects 160..191 and §4.6.4 locks 32-constant
  windows. The table is followed.
- §4.4's assignment pseudo-code sends an ambiguous LAST instruction to
  ALU.Trans; its footnote says the default
  (`CONFIG.ALU_INST_PREFER_VECTOR` = 0) gives it to the vector unit. The
  footnote is followed (the samples' listings agree: a group's last
  instruction writing `.w` runs on ALU.W).

## Listing

Matches the wut samples' sources line for line, except that `PV` carries
the number of the group it comes from (`PV1` read in group 2), as AMD's own
listings write it; the samples' hand-written sources write `PV0`
throughout. Exports always print their swizzle (`R1.xyzw`).

## Translation rules

Registers are untyped 32-bit words; each operation bit-casts. An ALU group
reads every source before it writes (§4.3) and its results become PV/PS
(§4.6.2). Source modifiers work on the bits: abs clears the sign, then
negate flips it (§4.7.2), so they are exact for every value.

| Instruction | Rule | Source |
|---|---|---|
| MUL, MULADD*, DOT4 | a zero factor gives +0 whatever the other factor (inf, NaN) | §9.2 MUL "zero times anything equals zero" |
| MUL_IEEE, MULADD_IEEE*, DOT4_IEEE | IEEE products | §9.2 |
| MULADD* | multiply and add each rounded (no fusion: `NoContraction`) | §9.2 `dst = src0 * src1 + src2` |
| DOT4 | `w*w + z*z + y*y + x*x`, added in that order; all four slots get the value | §9.2 DOT4 |
| MAX, MIN | `src0 >= src1 ? src0 : src1`, `src0 < src1 ? src0 : src1` (NaN picks by position) | §9.2 |
| MAX_DX10, MIN_DX10 | the non-NaN operand | §9.2 "DirectX 10 method" |
| SETcc | 1.0/0.0; `_DX10`, `_INT`, `_UINT` give 0xFFFFFFFF/0; SETNE is unordered | §9.2 |
| CNDcc, CNDcc_INT | compare src0 with zero, select src1 or src2 | §9.2 |
| FRACT | `src0 - FLOOR(src0)` | §9.2 |
| RECIP_*, RECIPSQRT_*, SQRT_IEEE, LOG_* | `src0 == 1.0` gives 1.0 (LOG 0.0); `_CLAMPED` maps ±inf to ±MAX_FLOAT, `_FF` to ±0 | §9.2 |
| EXP_IEEE | `src0 == 0.0` gives 1.0 | §9.2 |
| FLT_TO_INT, FLT_TO_UINT | truncate; NaN gives 0 and out-of-range values saturate (relift's choice: the page only says "the low-order bits are used") | §9.2, relift FP IR |
| shifts | count's low five bits | relift's choice |
| OMOD, CLAMP | float results only: scale, then clamp to [0, 1] with NaN to 0 | §4.9.1 |
| GPR writes | dropped outside the declared GPRs and the clause temporaries; ALU.Trans wins an element a vector unit also writes | §4.9.2 |
| KILL* | ends the pixel when the test passes (non-pixel programs ignore it) | §9.2 KILLE |
| PRED_SET* | dst 0.0 where the predicate says execute, else 1.0; INV, POP, CLR, RESTORE as their pages (see below) | §9.2 PRED_SETE..PRED_SET_RESTORE |
| UPDATE_PRED | the predicate bit (1 at the clause start) changes from the next group | §4.9.3, §4.10 |
| UPDATE_EXEC_MASK | the pixel becomes Active where the predicate executes, else InactiveBranch | §4.9.3, Table 3.7 ALU |
| PRED_SEL | an instruction that is off writes no GPR, leaves PV/PS as they were and has no KILL or PRED_SET effect | §4.10 |
| aL-relative GPR | `sel + aL` among the declared GPRs; past them reads 0 and writes nothing (relift's choice) | §4.6.1 |
| aL-relative constant | `c[sel + aL]`; past 255 reads 0 (relift's choice) | §4.6.1 |
| PRED_SET\*_PUSH\* | a predicate counter, no stack effect: execute (dst 0.0) where src1 compares with zero (float; `_INT` signed) and src0 == 0.0, else dst = src0 + 1.0; SETNE_PUSH unordered; PRED_SETGT_PUSH's "src0.W" read as src0 | §9.2 pages |
| MOVA, MOVA_FLOOR, MOVA_INT | AR element of the issuing unit = FLOOR(src0 + 0.5), FLOOR(src0), the integer; anything outside [-256, 255] (NaN too) is -256 (decaf-emu clamps instead; Cemu follows the page); from the next group of the clause; a GPR write is refused and PV holds nothing (both undefined) | §9.2, §4.9.5 |
| AR-relative operands | GPRs add AR.X for every AR mode, constants AR.X..W by INDEX_MODE; kcache cannot; an AR index with no MOVA\* earlier in the clause, or in a group with a MOVA\*, is refused; out of range as for aL | §4.6.1 Table 4.2 |

### The PRED_SET* written value

decaf-emu writes 1.0 where a PRED_SET* compare holds and 0.0 where it
fails (`src/libgpu/src/spirv/spirv_helpers.cpp:57-71`, fact only); relift
writes 0.0 and 1.0, as the pages do. The pages are right:

- Every PRED_SETE..PRED_SETNE page, in the R700 document (§9.2, e.g.
  PRED_SETE p. 9-126) and in the R600 one alike, says `dst = 0.0f;
  predicate_result = execute` when the compare holds, else `dst = 1.0f;
  skip`; the _INT and _64 pages say the same (0 / 0xFFFFFFFF for _64).
- The value is a predicate counter, 0 meaning execute, and the other
  PRED_SET* pages only make sense that way: PRED_SET_INV turns 1.0 into
  0.0 (execute) and 0.0 into 1.0 (skip), PRED_SET_POP takes `src0 -
  src1` down to 0, PRED_SET_RESTORE executes at 0.0, and the *_PUSH forms
  count up by 1.0 from 0.0. A compiler's else is PRED_SETxx then
  PRED_SET_INV on its dst: with the page's values the pixels that failed
  the if run the else; with decaf-emu's they would not (INV of 0.0 is
  1.0, skip, so both sides skip). `tests/flow.rs` `pred_set_counter_else`
  runs that chain.
- Cemu gives no counter-evidence: its decompiler writes no GPR for
  PRED_SET* at all and asserts the write mask is clear
  (`LatteDecompilerEmitGLSL.cpp:1555-1597`, fact only), so the games it
  runs never write the value it would have to choose.

### Flow control

A program with any CF instruction besides NOP, CALL_FS, ALU and exports
(or an ALU instruction updating the exec mask or indexing by aL) runs per
invocation: each invocation is a thread group of one pixel with its own
active state (Active, InactiveBranch, InactiveContinue, InactiveBreak,
§3.6.1), stack, loop state and call depth, and the CF program becomes a
loop over the CF index with a switch on it. Every CF instruction does
what its §9.1 page says for that one pixel, so "jump if all pixels fail"
jumps when it fails. Hardware groups jump only when every pixel fails;
the per-pixel results agree for programs whose jumps skip only code that
does nothing for the failing pixels (§3.7.2's stated use).

| Instruction | Rule | Source |
|---|---|---|
| COND | ACTIVE: the pixel is active; BOOL / NOT_BOOL also SQ_BOOL_CONST bit CF_CONST set / clear (Table 3.4's NOT_BOOL row repeats "is one"; §3.6.3's text is followed); FALSE never | §3.6.3, Table 3.4 |
| ALU clauses, exports | run only for an active pixel | §3.6.3 |
| PUSH | test fails: pop POP_COUNT and jump; else push the state | §9.1 PUSH |
| JUMP | pop POP_COUNT, then jump if the test fails | §9.1 JUMP |
| ELSE | pop POP_COUNT; where the last surviving push was Active and COND's boolean holds, Active and InactiveBranch swap (the pixel-active part of the test is not applied: it would keep every inactive pixel off); jump if not Active | §3.7.2, §9.1 ELSE |
| POP | pop POP_COUNT (the state becomes the last entry); with a COND other than ACTIVE, active pixels failing it go InactiveBranch | §9.1 POP, §3.6.4 |
| ALU_PUSH_BEFORE | pushes once before the clause (Table 3.7 "Push: before ALU clause"; the page says at the first PRED_SET\*; decaf-emu pushes before the clause, `src/libgpu/src/spirv/spirv_cf.cpp:18-22`) | Table 3.7 |
| ALU_POP_AFTER, ALU_POP2_AFTER | pop once or twice after the clause | §9.1 |
| ALU_BREAK, ALU_CONTINUE | a pixel the clause turned InactiveBranch becomes InactiveBreak / InactiveContinue ("PUSH, ALU, ELSE, BREAK, POP") | §9.1 |
| LOOP_START | test fails or COUNT is 0: pop POP_COUNT and jump; else push the state and loop state, count = COUNT, aL = INIT | §3.7.3, §9.1 |
| LOOP_START_NO_AL, LOOP_START_DX10 | as LOOP_START without aL; DX10 has no count and ends by break | §3.7.4, §3.7.5 |
| LOOP_END | InactiveContinue becomes Active; count - 1, aL + INC (DX9); jump back while the test passes and the count is not 0 (DX10: while it passes); else pop the loop state and the state | §3.7.3, §9.1 LOOP_END |
| LOOP_BREAK, LOOP_CONTINUE | passing pixels go InactiveBreak / InactiveContinue; when the pixel is out of the iteration, jump to ADDR with the stack back at the loop's level (Table 3.7; the pages' "pops POP_COUNT" is not applied) | §3.7.3, Table 3.7 |
| CALL | test passes and call depth + CALL_COUNT <= 32: push the return index and depth, jump; also inside a subroutine | §3.7.6 |
| POP_JUMP | pop POP_COUNT, then JUMP with pop count 0 | §10.1 CF_INST 15 |
| POP_PUSH | pop POP_COUNT, then PUSH with pop count 0 | §10.1 CF_INST 16 |
| PUSH_ELSE | the ELSE operation against the stack as it was (no pop), then push the state from before it; jump when the pixel is not active afterwards. The page only says "push ... and compute new active mask" for the ELSE part of an IF; taking the just-pushed entry as "the last surviving push" would turn every pixel off, so the entry below it is used, and Table 3.7's "jump if all pixels fail" is read as ELSE's "jump if all are inactive" | §9.1 PUSH_ELSE, Table 3.7, §3.7.2 |
| POP_PUSH_ELSE | pop POP_COUNT, then PUSH_ELSE | §10.1 CF_INST 17 |
| ALU_ELSE_AFTER | push once before the clause when it has a PRED_SET\*, then the clause, then ELSE (no pop). Its page and §10.1 give push-per-PRED_SET\* plus ELSE; Table 3.7 ("ALU; POP") and §3.7.7 ("pops the stack, then ... ELSE") disagree; Cemu and decaf-emu run it as ALU then ELSE with no stack change, which is the page's form for a clause without PRED_SET\* | §9.1 ALU_ELSE_AFTER, §10.1 |
| RETURN | pop the return index and depth; outside a subroutine (illegal) it ends the program | §3.7.6 |
| KILL (CF) | pixels passing the test are killed (pixel programs only) | §9.1 KILL |
| INC | SQ_LOOP_CONST [31:24] as a signed byte (relift's choice: the document gives no sign; Direct3D 9 loop steps are signed) | §3.7.3 |
| Stack | one entry per pushing instruction plus one; with calls inside subroutines 33 times that (calls nest at most 33 deep while CALL_COUNT > 0; deeper recursion clamps to the top entry); the host's STACK_SIZE limit (§3.6.5) is not modeled | §3.6.5 |

#### Structured lowering

The per-CF code above is the same in both forms; what differs is how
control reaches it. When the CF graph is structured, `translate` drops the
dispatch loop and emits (`translate::flow_path` says which form a program
takes; `translate_with(.., FlowMode::Dispatch)` forces the loop):

- straight runs of CF instructions in order, with `if (pc == k)` only
  where two paths join at `k` (after a forward jump);
- one SPIR-V loop per LOOP_START / LOOP_END pair, `do { body; LOOP_END }
  while (pc == LOOP_START + 1)`;
- each subroutine inlined at its CALL, under `if (pc == target)`.

Every instruction still sets the program counter as the dispatch loop
would, so both forms run the same instructions in the same order for each
invocation. A program keeps the dispatch loop when it has a backward jump
other than a LOOP_END to its LOOP_START, a jump into a loop or out of one
other than to its LOOP_END, a RETURN outside a subroutine, a subroutine
inside the main program, a recursive CALL, or a subroutine that pushes or
pops the stack itself (its RETURN pops whatever is on top, §3.7.6).
`tests/common` runs every structured KAT program both ways and requires
equal results and no OpSwitch in the structured module;
`RELIFT_R700_PATHS=1` (with `--nocapture`) prints each tested
program's path as an `r700-path` line.

Subroutines may follow the END_OF_PROGRAM instruction: `decode` reads CF
instructions on through the RETURN of the last CALL target.

Interface (see `translate.rs`): vertex `R0 = (VertexIndex, 0, 0,
InstanceIndex)`, `CALL_FS` loads GPR `k + 1` from the input at location
`SQ_VTX_SEMANTIC[k]`, `POS0` is Position, parameter `p` goes to location
`SPI_VS_OUT_ID` semantic; pixel input `i` comes from location
`SPI_PS_INPUT_CNTL_i.SEMANTIC` into GPR `i` (flat, linear and centroid from
its bits), `PIXn` is colour output `n`, `PIX61` FragDepth. The constant
file is set 0 binding 0; kcache bank `b` is set 0 binding `1 + b`. Flow
constants are binding 31 of the stage's set, 9 `uvec4`: SQ_LOOP_CONST_n
of the stage in element `n / 4` component `n % 4`, SQ_BOOL_CONST in
element 8.x.

## Colour export

`Options::color_exports` makes a pixel program write a colour target's
integer components itself (a `uvec4` output, for a UINT view of the
target) by the colour block's rule in AMD's R6xx/R7xx register reference
(CB_COLORn_INFO, pp. 158-161), so the host's float-to-UNORM conversion
never runs. `export::ColorExport::of(CB_COLORn_INFO, CB_COLOR_CONTROL, n)`
reads the rule from the registers:

| Field | Rule |
|---|---|
| SOURCE_FORMAT EXPORT_NORM | \|x\| < 2^-15 (exponent below 0x70) becomes 0 |
| BLEND_FLOAT32 0 | the mantissa is cut to 12 explicit bits (`MANTISSA_BITS`) |
| BLEND_CLAMP / post-blend clamp | [0, 1], SNORM [-1, 1] |
| NUMBER_TYPE UNORM / SNORM | scale 2^n - 1 / 2^(n-1) - 1, exact |
| ROUND_MODE | ROUND_BY_HALF: add 1/2 LSB, truncate; ROUND_TRUNCATE: toward negative |

NaN gives 0 (relift's choice; the text is silent). Unconfirmed on hardware:
12 vs 11 mantissa bits, and whether the hardware's scaling is exact (the
only exact tie, ±1/2, goes up). Errors, naming the field: blending (the
blender's precision is not given), DITHER_ENABLE with ROUND_BY_HALF, fog,
DEGAMMA_ENABLE, sRGB, integer and float types, and states breaking the
text's "must" rules (BLEND_FLOAT32 versus component width, EXPORT_NORM's
conditions, BLEND_CLAMP with BLEND_BYPASS). `tests/export.rs` checks the
translation against the rule worked out in exact rational arithmetic.

## Fetch shaders

`Options::fetch` holds the fetch shader GX2 built
(`decode::decode_fetch_shader`, which ends at its RETURN); `CALL_FS` then
runs its vertex fetches (§10.3) instead of reading plain inputs. Each
fetch reads attribute buffer `BUFFER_ID - 160` as a storage buffer of
little-endian words (the guest memory's bytes as they are, binding 32 +
slot), at `(index + base) * stride + OFFSET`, where the index is the
source GPR element, `base` is SQ_VTX_BASE_VTX_LOC (vertex data) or
SQ_VTX_START_INST_LOC (instance data), and the stride and size come from
the resource's SQ_VTX_CONSTANT words (binding 30). Then:

- ENDIAN_SWAP 8IN16 / 8IN32 / 8IN64 per word;
- 32-bit floats as bits; halves converted exactly (denormals included);
- INT keeps the field (sign-extended when FORMAT_COMP is signed), SCALED
  converts it, NORM uses a table of the single nearest `v / (2^n - 1)` or
  `max(v / (2^(n-1) - 1), -1)` for fields up to 10 bits;
- missing components read (0, 0, 0, 1), with an integer 1 for INT;
- DST_SEL picks components, 0, 1, or leaves the element (MASK).

A semantic fetch writes GPR `k + 1` for every `SQ_VTX_SEMANTIC_k` naming
its semantic. A fetch any byte of which lies past the buffer's size reads
zero words (relift's choice: the document does not say; the R6xx register
guide's CLAMP_X field is for the index, and GX2 never sets it).

`Options::locations` links a vertex and a pixel program by semantic: an
output whose semantic is not listed is not written and a pixel input whose
semantic is not listed reads its DEFAULT_VAL ((0,0,0,0), (0,0,0,1),
(1,1,1,0), (1,1,1,1)).

## Gaps

- PRED_SETLT_INT and PRED_SETLE_INT have pages giving opcodes 70 and 71,
  which the §10.2 table (and decaf-emu) give to KILLE_INT and KILLGT_INT;
  the table is followed, so the two have no encoding. WHOLE_QUAD_MODE and
  VALID_PIXEL_MODE are ignored: each invocation is its own group, so
  gradients of values computed under divergent flow are the host's.
- TEX clauses decode and list but do not translate. VTX clauses
  translate only inside a fetch shader (below).
- MOVA_GPR_INT, INDEX_GLOBAL / INDEX_GLOBAL_AR_X, aL-relative kcache
  operands and exports, CUBE, MUL_LIT, 64-bit
  instructions, RECIP_INT/UINT, memory exports, POS1..3 and the indexed
  export forms stop with an error.
- 32-bit denormals: the document gives no rule; the module requests no
  float-controls mode, so the host decides. Needs a Cemu or hardware
  answer.
- RECIP_IEEE, RECIPSQRT_IEEE, SQRT_IEEE, EXP_IEEE, LOG_IEEE, SIN and COS
  are "Approximate…" in the document; they use the host's operations
  (Vulkan's precision bounds), not bit-exact hardware results.
- The RECIP_* forms are checked by spirv-val only: the interpreter has no
  OpFDiv.
- Parameter locations are the semantic bytes (0..254); a linker that packs
  them under the device's location limit is the runtime's job, as are
  DEFAULT_VAL for unexported semantics, clip-space conventions and
  integer render targets.
