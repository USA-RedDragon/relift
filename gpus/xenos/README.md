# gpus/xenos

ATI Xenos (Xbox 360 GPU) shader microcode (`relift-gpu-xenos`):

- `isa`: opcode tables and typed instructions: all 16 CF opcodes, the 30
  vector and 50 scalar ALU opcodes, the 9 fetch opcodes, the 15 vertex
  formats, export registers by stage.
- `decode`: a whole program (CF instructions, then the ALU and fetch slots
  every exec reaches) into a `Program`. Every field is decoded; undefined
  opcodes, set reserved bits, out-of-range selects and export registers the
  stage lacks are errors with their CF index or slot.
- `disasm`: a stable one-line-per-instruction listing (`listing`), used by
  the golden tests.
- `interp`: a reference CPU interpreter of one vertex or pixel shader
  invocation on `f32` registers. It runs the whole control-flow program
  (exec, conditional and predicated exec, loops with `aL`, calls, returns,
  jumps), co-issued vector and scalar ALU operations with swizzles,
  abs/neg, clamping, predication, `a0`/`aL`-relative registers and
  constants, kills and exports. Fetches go through the caller's `Fetcher`
  (vertex element conversion and texture sampling are the caller's).
  Every numeric choice (legacy `0 * inf`, `RECIP`/`RECIPSQ`/`LOG` of 0,
  `EXP`, `SIN`/`COS` range, `MAX`/`MIN` with NaN) is documented in the
  module with its source. It is a test oracle, never a run-time path:
  the SPIR-V translator (next, through `gpus/xlate`) is checked against
  it.

Public API: `decode(words, Stage) -> Result<Program, Error>`,
`words_from_be_bytes`, `listing(&Program)`, `Program::exec_instrs`, the
per-instruction `decode_cf`/`decode_alu`/`decode_fetch` and `cf_pair`,
`disasm::{cf_line, alu_line, fetch_line}`, the `isa` types, and
`interp::run(&Program, &Inputs, &mut dyn Fetcher) -> Result<Outcome, Stop>`
with `Fetcher`, `NoFetch`, `VertexAddress` and the numeric helpers
`legacy_mul`, `recip`, `recip_sqrt`, `log2`, `exp2`, `flush`.

```sh
cargo test -p relift-gpu-xenos
XENOS_BLESS=1 cargo test -p relift-gpu-xenos --test decode
```

`tests/xenos/interp.rs` holds the interpreter's known-answer tests (every
opcode, each scalar special case, a matrix-transformed vertex, a textured
pixel, kills, loops, predicated branches, calls).
`tests/xenos/mesa.rs` needs a C compiler (`cc`, or `$CC`); it builds into
Cargo's test scratch directory.

## Reuse

- Mesa freedreno a2xx (MIT). Xenos runs the instruction set of the
  Adreno 2xx it was licensed into. `vendor/mesa-a2xx/` holds Mesa's
  `instr-a2xx.h` and `disasm-a2xx.c` verbatim (commit and hashes in its
  NOTICE). The Rust tables follow its opcode numbers, names and bitfield
  layouts, and `tests/xenos/mesa.rs` uses it as the differential oracle: it builds
  the vendored disassembler with a relift driver, prints every Mesa
  bitfield of about 6,000 hand-encoded and seeded-random instructions, and
  checks relift's decode field by field, plus the instruction sequence of
  `disasm_a2xx` on 200 programs. Test-only; nothing is linked into the
  library.
- XenosRecomp (hedge-dev, MIT): its `shader_code.h` bitfields are the
  source of the Xenos-only CF and fetch fields below. Considered as a
  dependency and not taken: it is a C++ HLSL emitter built on DXC, and
  relift lowers to SPIR-V through `gpus/xlate`. No code is copied.
- Xenia (facts only, by the lane's rule): its
  `src/xenia/gpu/ucode.h` documentation was read to confirm field meanings
  (export registers, `MAXA`, relative-constant selection, vertex formats).
  No code is copied.

## Xenos differs from a2xx

Each is an exemption in `tests/xenos/mesa.rs` (`EXEMPTIONS`), exercised by a
nonzero value there.

| Field | Xenos | a2xx (Mesa) | Source |
|---|---|---|---|
| exec address | 12 bits | 9 bits + reserved0 | XenosRecomp `ControlFlowExecInstruction` |
| exec bit 41 (`EXEC*`, `COND_PRED_EXEC*`) | predicate clean | `bool_addr` bit 7 | XenosRecomp, Xenia `is_predicate_clean` |
| loop, call, jump address | 13 bits | 10 bits + reserved0 | XenosRecomp |
| `LOOP_START` bit 13 | repeat | reserved0 | XenosRecomp `isRepeat` |
| `LOOP_END` bits 21, 42 | predicated break, condition | reserved1 | XenosRecomp `isPredicatedBreak` |
| ALU dword 0 bit 7 | abs of constant operands | `low_precision_16b_fp` | Xenia `abs_constants` |
| vector 29, scalar 23, 24 | `MAXAv`, `MAXAs`, `MAXASFs` (max, then set `a0`) | `MOVAv`, `MOVAs`, `MOVA_FLOORs` | Xenia `kMaxA`, `kMaxAs`, `kMaxAsf` |
| vertex fetch dword 0 bits 27..30 | prefetch count | reserved0 | XenosRecomp, Xenia `prefetch_count` |
| vertex fetch dword 1 bit 15 | round index | reserved1 | Xenia `is_index_rounded` |
| vertex fetch `exp_adjust` | signed | unsigned | XenosRecomp `int32_t expAdjust : 6` |
| vertex fetch dword 1 bit 30 | mini fetch | reserved3 | XenosRecomp `isMiniFetch` |
| vertex fetch offset | signed 23 bits | 22 bits + reserved4 | XenosRecomp |
| texture fetch `lod_bias`, offsets | signed | unsigned | XenosRecomp `int32_t` fields |

Encodings Mesa's structs accept that no source defines are rejected
(`REJECTS` in `tests/xenos/mesa.rs`): vector 30 and 31, scalar 41 and 51..63,
fetch opcodes outside 0, 1, 16..19, 24..26, a vertex fetch with
`must_be_one` clear or constant select 3, vertex formats outside Xenia's
list, destination select 6, BASEMAP outside the mip filter, aniso and
arbitrary filter 6, exec counts past 6 and sequence bits past the count,
set reserved bits, ALLOC sizes past 3 bits, and exports the stage lacks.

Two Mesa listing differences are expected and normalised by the test:
Mesa prints 3-source vector operations `src3, src1, src2` and gives
unnamed fetch opcodes as `?`.
