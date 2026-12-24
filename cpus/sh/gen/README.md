# SuperH decode table and lifting templates from Sail

`src/decode/generated.rs` in `cpus/sh` is the decode table of every
SuperH variant, generated from our own Sail models in `cpus/sh/sail` (MIT)
by this crate on the shared Sail frontend `core/sail`. Neither the
generator nor Sail is needed to build.

Each variant has a list of model files (`VARIANTS` in `src/main.rs`): the
SH-2 is `sh2.sail`; a later variant lists `sh2.sail` and its overlay
(`sh4.sail`), loaded with `Model::load_overlay`, so its
`function clause __DecodeSH` clauses go before the base model's and its
functions replace the base model's of the same name. The table is the
union of the variants' decode clauses in order; each row carries the
variants that have it, and `relift_cpu_sh::decode(op, variant)` filters.
An encoding's name is its clause's `execute_` function in camel case
(`execute_MOV_imm` is `MovImm`).

Regenerate from the repository root, with the Sail library that
`cpus/arm64/gen/fetch-sail.sh` downloads:

    cpus/arm64/gen/fetch-sail.sh "$DIR"
    cpus/sh/gen/regen.sh "$DIR/lib"
