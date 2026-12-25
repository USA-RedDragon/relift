# AVM2 templates from Sail

`src/lift/generated.rs` in `cpus/avm2` holds one Rust function per opcode
the AVM2 defines (167) and one for an entry of a lookupswitch's case table,
generated from the Sail model in `cpus/avm2/sail/avm2.sail` (our own work,
MIT; no Sail model of AVM2 existed) by this crate on the shared Sail
frontend `core/sail`, after the shared ECMAScript file
`cpus/avm2/sail/es.sail`. Neither the generator nor Sail is needed to build.

The model was written from the ActionScript Virtual Machine 2 Overview
(Adobe, May 2007) and checked against the opcode table and reader of
Ruffle's `swf` crate 0.5.0 (MIT or Apache-2.0).

For now the templates only decode: each reports its instruction's name,
operands and length. The semantics follow in later stages
(`.work/design/570b-avm2-sail.md`).

The functions declared in `avm2.sail` with `val` and no body are the cut
line (`src/cut.rs`): the instruction's bytes (known at lift time), where a
lookupswitch's case table starts, and what the decoder reports (name,
operands, branch offsets, length, the case count). Their lift-time side is
`cpus/avm2/src/lift/rt.rs`.

Regenerate from the repository root, with the Sail library that
`cpus/arm64/gen/fetch-sail.sh` downloads:

    cpus/arm64/gen/fetch-sail.sh "$DIR"
    cpus/avm2/gen/regen.sh "$DIR/lib"

`try` prints the templates of named opcodes (`1b`, `ef`, `case`) or why one
fails:

    relift-cpu-avm2-gen try "$DIR/lib" cpus/avm2/sail/avm2.sail 1b case

The decode oracle is `cpus/avm2/tests/decode.rs`: every instruction the
verifier reaches in the fixtures and, with `RELIFT_AVM2_CORPUS` naming
Ruffle's playerglobal ABC, in every body of it, must decode to the opcode,
length and operands of `swf::avm2::read::Reader::read_op`.
