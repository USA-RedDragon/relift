# gpus/amdgpu

AMD GCN and RDNA shader microcode in one crate (`relift-gpu-amdgpu`), the
generation in the type (`Isa`):

- `table`: the shape of a generated ISA table (encodings, fields, opcodes,
  operands, operand value names), shared by every generation.
- `decode`: the table-driven decoder (`Decode` for `Isa`, `Inst`).
- `disasm`: text in the spelling of LLVM's AMDGPU disassembler.
- `lower`: the lowering (`Lower`) of RDNA 2 wave32 compute programs to
  SPIR-V with `relift-gpu-nv`'s module builder, in the known-answer form
  (below), tested on `relift-gpu-spvi` as `gpus/r700` and `gpus/pica` are.
- `gfx10_3`: RDNA 2 (gfx1030, the PlayStation 5 and Xbox Series GPUs): its
  generated `table.rs` plus its buffer format and image dimension names.

No guest runtime calls the crate yet.

## Source and license

The RDNA 2 table comes from AMD's Machine-Readable GPU ISA
(<https://gpuopen.com/machine-readable-isa/>), archive
`AMD_GPU_MR_ISA_XML_2026_08_06.zip` (SHA-256 `82404f11…c082e2`), file
`amdgpu_isa_rdna2.xml` (SHA-256 `d671ecbc…b9f4f7`, schema 1.1.1). Its header
says `Copyright (c) 2026 Advanced Micro Devices, Inc., or its affiliates.`
and `<License>MIT</License>`; NOTICE has the full pins and the license text.
The XML itself is not committed; `gen/fetch-xml.sh` downloads and checks it.

## Generator

```sh
zip=$(gpus/amdgpu/gen/fetch-xml.sh /some/dir)
gpus/amdgpu/gen/regen.sh "$zip"           # table and Rust
gpus/amdgpu/gen/regen.sh "$zip" kat       # also the llvm-mc known answers
gpus/amdgpu/gen/regen.sh "$zip" check-kat # recheck the committed answers
```

Two front ends feed one back end through a neutral table:

1. `gen/xml2table.py` turns AMD's XML into `gen/gfx10_3.tsv`.
2. A second front end (for GCN gfx7, written from Mesa's MIT tables) writes
   `gen/gfx7.tsv` in the same format.

`gen/table2rs.py` turns any table into `src/<isa>/table.rs`;
`gen/kat.py <table> <mcpu> <out>` builds the known answers with
`llvm-mc -triple=amdgcn -mcpu=<mcpu> --disassemble -show-encoding`.
`gen/table.py` reads tables for both. `scripts/ci/generated.sh` regenerates
the table and the Rust, and rechecks the answers when llvm-mc of the same
major version is installed.

### Table format

Tab-separated, one record per line, first column the record kind. The first
line is `relift-amdgpu-table 1`.

| record | columns |
|---|---|
| `isa` | name (`gfx10_3`), architecture, source file, its SHA-256, schema, license |
| `enc` | encoding, bits (a multiple of 32), mask, value: the fixed bits of the first 64 besides the opcode |
| `field` | encoding, field, spans `lo:width[+lo:width…]`, least significant span first |
| `opr` | operand kind, `values` or `partitioned` |
| `val` | operand kind, lo, hi, name; `s{0}` names lo..hi s0..; `{-1,-1}` counts down |
| `sub` | partitioned kind, subfield, spans |
| `subval` | partitioned kind, subfield, lo, hi, name |
| `op` | encoding, opcode, name, condition, flags, operands |

An `op`'s condition is `-` (always) or alternatives joined by `|`, each a
list of `FIELD=v[,v…]` tests joined by `&` (`SRC0=255|SRC1=255` for a
literal dword). Flags are `b` branch, `c` conditional, `i` indirect,
`t` terminator, `x` immediately executed, or `-`. Operands are
`field:kind:bits:io:format` joined by `,` in assembly order: `field` is `-`
for an operand without a field (the `vcc` of `v_cndmask_b32_e32`), `kind`
is AMD's operand type (`OPR_SRC`, …; a new front end maps its operand
classes onto these, extending `table::Kind` if it must), `io` is `i`, `o`
or `io`, and `format` is AMD's data format without `FMT_` (`NUM_F32`,
`NUM_B1` for a lane mask).

### Adding a generation

Add a variant to `Isa` (`Gfx7`), a module `src/gfx7/` with `table.rs` and its
spellings, a front end writing `gen/gfx7.tsv`, a `regen.sh` line and the
`generated.sh` paths, then `gen/kat.py gen/gfx7.tsv bonaire tests/kat/bonaire.tsv`
and the same three tests in `tests/kat.rs` for the new `Isa`.

## Known answers

`tests/kat/gfx1030.tsv` has one row per opcode of every encoding (the base
encodings and the literal, SDWA, DPP8, DPP16, VOP3B and NSA forms), a second
row with modifiers and flags set where the encoding has them, and sweeps of
one field over many values (scalar and vector sources, `s_waitcnt`,
`hwreg`, `sendmsg`, buffer formats, DPP controls, swizzles, export
targets). `kat.py` tries operand values until LLVM accepts the words and
records `<invalid>` when it never does. `tests/kat.rs` checks that every
table opcode has an answer, that every row decodes to its table row, and
that the crate's text equals LLVM's.

Mismatch classes, counted by the test:

- *llvm rejects the words*: opcodes AMD lists that LLVM 23 does not decode
  for gfx1030 (`ds_nop`, `image_load_by2`…), and NSA image forms with more
  address dwords than the instruction's dimension uses.
- *llvm decodes a shorter instruction*: NSA forms where LLVM takes fewer
  address dwords than the NSA field says.

LLVM prints two spaces after some image sampling mnemonics; the test
compares with runs of spaces folded, a pure spelling difference.

## Lowering

`lower` takes a decoded gfx1030 wave32 program to SPIR-V through
`relift_gpu_nv::spirv` (the builder `gpus/r700`, `gpus/pica` and
`gpus/nv40` use), in one of two forms.

The known-answer form (`Options::known_answer_compute`, any of compute,
vertex and pixel) is for `relift-gpu-spvi`: one GLCompute invocation runs
the whole wave, and one storage buffer (set 0, binding `KAT_BINDING`)
holds the scalar file by operand code (SCC in the `NULL` slot), the fault
word, the pixel valid mask (`KAT_VALID`) and DONE bits (`KAT_DONE`), the
vector file (`v * 32 + lane`), a 16 KiB memory window that GLOBAL, MUBUF,
SMEM and image addresses index, the exports (`KAT_EXPORT`: target `t`,
component `c`, lane `l` at `(4t + c) * 32 + l`, and per target the lanes
that exported) and the interpolation parameters (`KAT_PARAM`: P0, P10, P20
per primitive, attribute and channel). A vector instruction is a loop over
the lanes `EXEC_LO` enables; its scalar results (VCC, carry-out, compare
masks, EXEC) are written after the loop, with zero bits for lanes EXEC
leaves out. The program is a loop over basic blocks with a switch on the
program counter, as r700's dispatch form.

The graphics form (`Options::graphics(stage, user_sgprs, ps_input_addr)`)
is a Vulkan vertex or fragment entry point in which one invocation is lane
0 of a one-lane wave: registers are function variables, EXEC starts as 1,
and instructions that read another lane (V_READLANE, V_WRITELANE) answer
`Unsupported`. Scalar work runs in every invocation, so a program whose
scalar state depends on other lanes' vector data, or on scalar
instructions in a block only other lanes enter, gives a different result
than the wave would; the known-answer form runs the whole wave exactly.
The PS5 coverage table counts the lowered instructions with a lane mask
result or a lane read or write as partial for this reason
(`docs/coverage/ps5/notes.tsv`, kept current by `tests/lower/coverage.rs`).

The plan for a wave-exact graphics form:

1. At lowering time, a program with no cross-lane instruction, no scalar
   use of a lane mask and only uniform branches keeps the one-lane form.
2. Any other program needs 32-wide subgroups (`VK_EXT_subgroup_size_control`,
   required size 32, full subgroups): V_READFIRSTLANE and V_READLANE become
   subgroup broadcasts, V_WRITELANE a per-lane select, lane masks from
   compares and carries subgroup ballots, DPP8, DPP16, DS_SWIZZLE and
   V_PERMLANE subgroup shuffles by the pattern's lane map.
3. A host without 32-wide subgroups runs the stage as a compute pass over
   whole waves (the known-answer form's model) and writes the attachments
   from it.
4. Oracle: every program the graphics form lowers gives, per lane, the
   results the known-answer form gives on `relift-gpu-spvi`.

### The ABI the PS5 runtime binds (graphics form)

- Set 0 binding `ABI_BINDING` (0): a storage buffer of `ABI_WORDS` words.
  Words `ABI_USER_SGPR + k` (k below `user_sgprs`, at most 32) are user
  SGPRs `s[k]` the wave starts with (descriptor table pointers and other
  user data, `SPI_SHADER_USER_DATA_*`). `ABI_BASE_INSTANCE` is the draw's
  first instance. `ABI_MEMORY_BASE` and the word after it are the guest GPU
  address (low, high; a multiple of 4) of the memory window's first byte.
  The program ORs `fault` bits into `ABI_FAULT` atomically.
- Set 0 binding `MEMORY_BINDING` (1): a storage buffer of words, the
  guest memory window. Every scalar load, buffer, global and image access
  addresses it by guest address; an access outside it reads zero or is
  dropped and sets `fault::OUTSIDE`. Byte and short stores use atomics, so
  other invocations' bytes of the word stay.
- Vertex stage VGPRs (gfx10 legacy VS order): `v0` is `VertexIndex` and
  `v3` is `InstanceIndex - ABI_BASE_INSTANCE`. The hardware's VertexID
  does not add a base vertex the guest passes in user SGPRs, so the runtime
  draws with a vertex offset that makes `VertexIndex` the guest's VertexID.
- Pixel stage VGPRs: the inputs `ps_input_addr` (SPI_PS_INPUT_ADDR) enables,
  packed in bit order with the hardware's widths (PERSP_SAMPLE 2,
  PERSP_CENTER 2, PERSP_CENTROID 2, PERSP_PULL_MODEL 3, LINEAR_SAMPLE 2,
  LINEAR_CENTER 2, LINEAR_CENTROID 2, then one each for LINE_STIPPLE_TEX,
  POS_X..W_FLOAT, FRONT_FACE, ANCILLARY, SAMPLE_COVERAGE, POS_FIXED_PT).
  The barycentric pairs lower: (I, J) are the second and third weights of
  `BaryCoordKHR` (perspective) or `BaryCoordNoPerspKHR` (linear),
  decorated `Sample` or `Centroid` per field (SPV_KHR_fragment_shader_barycentric).
  Any other enabled input answers `Unsupported` naming the field.
- Interpolation: attribute `a` of V_INTERP_* is the `PerVertexKHR` input
  `vec4[3]` at location `a`; P0 is vertex 0's value and P10, P20 are
  vertex 1 and 2 minus vertex 0 rounded to single (the hardware's LDS holds
  them; relift computes them). M0's LDS offset and primitive mask are not
  read in this form.
- Exports: a vertex program's POS0 is `Position` and PARAMn output location
  `n` (`vec4`); a pixel program's MRTn is output location `n` (`vec4`
  float bits), Z is `FragDepth` (component 0) and NULL only carries VM.
  A pixel whose last VM export left it out of EXEC is discarded. POS1-3,
  primitive data, compressed exports and the other targets answer
  `Unsupported`.

### Memory, formats and images

SMEM loads 1 to 16 dwords at `base + inst_offset + {M0, SGPR or 0}` with
the two LSBs dropped (§7.2); S_BUFFER_LOAD takes a V# with stride 0 and
reads zero past NUM_RECORDS bytes per dword (a stride other than 0 is a
`fault::RESOURCE`). BUFFER_LOAD_FORMAT_X..XYZW read the V#'s format and
DST_SEL with OOB_SELECT 0 to 3 (Table 35), all or nothing per element.
The formats that lower are the 8-bit UNORM, SNORM, UINT and SINT formats
with 1, 2 and 4 channels, 16-bit UINT and SINT with 1, 2 and 4, and
32-bit UINT, SINT and FLOAT with 1 to 4; a normalized channel reads as the
single nearest its exact value (`relift_gpu_nv::spirv::norm_f32`, shared
with r700). Other formats read zero and set `fault::IMAGE`.

IMAGE_LOAD, IMAGE_STORE, IMAGE_SAMPLE, IMAGE_SAMPLE_LZ and IMAGE_SAMPLE_L
lower for 1D and 2D linear surfaces (SW_MODE 0, BASE_LEVEL 0) that a
256-bit T# describes: texel (x, y) at `base * 256 + (y * pitch + x) *
bytes`, with the row pitch less one in DEPTH (bits 140:128) and bit 141
as gfx10.3 keeps it for a linear surface. Sampling takes a point S#
(filters 0, no anisotropy, TRUNC_COORD 1) with Wrap, Mirror,
ClampLastTexel or MirrorOnceLastTexel; the texel is `floor(u * size)` in
single precision, exact at texel centres. A tiled surface, another filter
or clamp mode, or a format outside the subset reads zero or drops the
store and sets `fault::IMAGE`; stores of a value a channel cannot hold do
the same. Images are read from the memory window, not Vulkan image
descriptors, so `relift-gpu-spvi` runs them; the runtime must keep the
surfaces linear (or detile them) in guest memory.

Semantics follow the instruction pages of AMD's "RDNA 2" Instruction Set
Architecture reference (document 70648, 2020-11-30); register layouts for
the pixel inputs and the linear pitch come from Mesa's MIT-licensed
`src/amd` (facts only). Floats are IEEE binary32 with round to nearest
even and denormals kept (`FLOAT_MODE` 0xf0; other modes answer
`Unsupported`); the module asks for `DenormPreserve`,
`SignedZeroInfNanPreserve` and `RoundingModeRTE`. The min, max and median
family follow the pages to the bit, including signalling NaNs in IEEE
mode; the payload of a NaN that arithmetic makes is not modelled. OMOD is
ignored because output denormals are on (ISA §6.2.2). V_INTERP_P1_F32 and
V_INTERP_P2_F32 are each one fused multiply-add, P1 then P2.

What lowers: the scalar ALU (SOP1, SOP2, SOPK, SOPC; SOPP branches,
S_ENDPGM and the waits and hints), SMEM loads and cache invalidations,
32-bit integer and float VOP1, VOP2, VOPC and VOP3 (with VOP3B carries,
ABS and NEG), V_READFIRSTLANE, V_READLANE and V_WRITELANE (known-answer
form), GLOBAL and raw MUBUF dword, byte and short loads and stores,
BUFFER_LOAD_FORMAT_*, EXP, V_INTERP_P1/P2/MOV_F32 and the five image
instructions above. Everything else answers `LowerError::Unsupported`
naming the instruction: transcendentals, 16- and 64-bit vector ALU,
packed math, DPP, SDWA, CLAMP, OP_SEL, LDS, other image operations (MIP,
gather, compare, derivative, bias, offset, atomics, resinfo), D16, A16,
TFE, LWE, cube and array images, atomics, format stores, swizzled or
ADD_TID buffers, S_MEMTIME, subroutines, indirect jumps and S_SETREG.
`tests/lower/coverage.rs` tries every known-answer row and counts the
instructions that lower.
