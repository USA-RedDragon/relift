# RISC-V decode table and lifting templates from Sail

`src/decode/generated.rs` (the decode table of every profile) and
`src/lift/generated/<profile>/<class>.rs` (one Rust function per encoding)
in `cpus/riscv` are generated from the official Sail RISC-V model
(riscv/sail-riscv, tag 0.17.1, BSD-2-Clause, see `NOTICE-sail-riscv`) by
the `relift-cpu-riscv-gen` crate in this folder. Neither the generator nor
the Sail sources are needed to build; `generated/mod.rs` and
`decode/mod.rs` are hand-written.

The model decodes through the scattered mapping `encdec` (`mapping clause
encdec = <instruction> <-> <bits>`). `relift_sail::mapping` reads it in the
decode direction: each nested mapping of a clause's bit side (register
fields, operation fields) expands to one row per alternative, so every row
has literal fixed bits and typed fields. A row's `when` guard is evaluated
for the profile; a row whose guard fails is not the profile's, and a guard
that reads word bits fixes them (RV32 SLLI with bit 25 clear). The rows
are one decode group whose bodies run the model's `execute`.

Each profile (`src/profile.rs`) is the model plus its overlay, `rv64.sail`
or `rv32.sail`, which fixes the configuration values sail-riscv reads from
its configuration file (XLEN, the register count, ASID width) and gives a
few signatures the evaluator needs. `src/profile.rs` also lists the
constructors each template class takes; the others' rows are not written.

The cut line (`src/cut.rs`) is what the generator replaces with calls into
the template state `St` (`cpus/riscv/src/lift/rt.rs`) or with the
profile's configuration: the extension and privilege checks, the general
registers, the effective-address memory accesses, traps, fences and the
CSR file.

## Regenerate

From the repository root:

    cpus/riscv/gen/fetch-sail.sh "$DIR"
    cpus/riscv/gen/regen.sh "$DIR/lib" "$DIR/model"

`fetch-sail.sh` downloads the files the generator reads, listed with their
SHA-256 in `sources.txt` (the model files in load order, from
`model/riscv.sail_project`), from riscv/sail-riscv at
`23337e32c831e3cb569f5c3ffd7e3bfea1c62524` and rems-project/sail at
`c44944f11b71e5c9bd4b30cdbf79ea32f6dcf456`. CI runs both and fails when
the committed files differ. `relift-cpu-riscv-gen rows SAIL_LIB MODEL_SRC
PROFILE` lists a profile's rows, and `try SAIL_LIB MODEL_SRC PROFILE
NAME|0xWORD...` prints templates or why they fail.
