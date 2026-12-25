# V810 decode table and lifting templates from Sail

`src/decode/generated.rs` and `src/lift/generated.rs` in `cpus/v810` are
the decode table and lifting templates of every NEC V810 variant,
generated from our own Sail models in `cpus/v810/sail` (MIT) by this crate
on the shared Sail frontend `core/sail`. Neither the generator nor Sail is
needed to build.

Each variant has a list of model files (`VARIANTS` in `src/main.rs`): the
V810 is `v810.sail`; the Virtual Boy's NVC lists `v810.sail` and its
overlay (`nvc.sail`), loaded with `Model::load_overlay`, so its
`function clause __DecodeV810` clauses go before the base model's. The
table is the union of the variants' decode clauses in order; each row
carries the variants that have it and the instruction's length, and
`relift_cpu_v810::decode(word, variant)` filters. An encoding's name is its
clause's `execute_` function in camel case (`execute_LD_B` is `LdB`). The
cut line (the model's bodiless functions and what each becomes in the
templates) is in `src/cut.rs`.

Regenerate from the repository root, with the Sail library that
`cpus/arm64/gen/fetch-sail.sh` downloads:

    cpus/arm64/gen/fetch-sail.sh "$DIR"
    cpus/v810/gen/regen.sh "$DIR/lib"
