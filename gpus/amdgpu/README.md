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

`lower` takes a decoded gfx1030 program to SPIR-V through
`relift_gpu_nv::spirv` (the builder `gpus/r700`, `gpus/pica` and
`gpus/nv40` use). Only the known-answer form lowers so far: one GLCompute
invocation runs the whole wave32, and one storage buffer (set 0, binding
`KAT_BINDING`) holds the scalar file by operand code (SCC in the `NULL`
slot), a fault word, the vector file (`v * 32 + lane`) and a 16 KiB memory
window that GLOBAL and raw MUBUF addresses index. A vector instruction is a
loop over the lanes `EXEC_LO` enables; its scalar results (VCC, carry-out,
compare masks, EXEC) are written after the loop, with zero bits for lanes
EXEC leaves out. The program is a loop over basic blocks with a switch on
the program counter, as r700's dispatch form.

Semantics follow the instruction pages of AMD's "RDNA 2" Instruction Set
Architecture reference (document 70648, 2020-11-30). Floats are IEEE
binary32 with round to nearest even and denormals kept (`FLOAT_MODE`
0xf0; other modes answer `Unsupported`); the module asks for
`DenormPreserve`, `SignedZeroInfNanPreserve` and `RoundingModeRTE`. The
min, max and median family follow the pages to the bit, including
signalling NaNs in IEEE mode; the payload of a NaN that arithmetic makes is
not modelled. OMOD is ignored because output denormals are on (ISA §6.2.2).

What lowers: the scalar ALU (SOP1, SOP2, SOPK, SOPC; SOPP branches,
S_ENDPGM and the waits and hints), 32-bit integer and float VOP1, VOP2,
VOPC and VOP3 (with VOP3B carries, ABS and NEG), V_READFIRSTLANE,
V_READLANE and V_WRITELANE, and GLOBAL and raw MUBUF dword, byte and short
loads and stores. Everything else answers `LowerError::Unsupported` naming
the instruction: transcendentals, 16- and 64-bit vector ALU, packed math,
DPP, SDWA, CLAMP, OP_SEL, LDS, images, scalar memory, atomics, format
loads, swizzled or ADD_TID buffers, subroutines, indirect jumps and
S_SETREG. `tests/lower/coverage.rs` tries every known-answer row and counts
the instructions that lower.
