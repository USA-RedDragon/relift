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

Every template decodes: it reports its instruction's name, operands and
length, and lifts it. The instructions that compute on known tags (stack and
locals, branches, lookupswitch, arithmetic, conversions and comparisons on
int, Number and Boolean, domain memory, the scope stack) follow the
ECMAScript rules in `es.sail` (its header documents the value tags, Ruffle's
`Value` discriminants); operands of other tags leave through a guard for an
`rl_avm2_<op>` runtime primitive. The instructions that touch the object
model call their `rl_avm2_<op>` primitive with the decoded operands and slot
numbers. The primitive ABI, the exception routing and the Ruffle function
behind each primitive are in `cpus/avm2/README.md`.

The functions declared in `avm2.sail` and `es.sail` with `val` and no body
are the cut line (`src/cut.rs`): the instruction's bytes, the stack and scope
heights, the runtime parts of a multiname and the constant pools (known at
lift time), what the decoder reports, the
two registers of each slot of the register window, the domain memory, the
exits, IEEE operations, and the runtime primitives. Their lift-time side is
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
length and operands of `swf::avm2::read::Reader::read_op`. The semantics
oracle is `cpus/avm2/tests/semantics.rs`: a case table from ECMA-262 3rd
edition run on the IR interpreter, and with the corpus every playerglobal
body lifted with its slow blocks and exception dispatch;
`cpus/avm2/tests/objects.rs` runs the object-model primitives and the
exception routing over a fake object model.
