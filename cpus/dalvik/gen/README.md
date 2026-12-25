# Dalvik lifting templates from Sail

`src/lift/generated.rs` in `cpus/dalvik` holds one Rust function per
defined Dalvik opcode, per payload pseudo-instruction (packed-switch,
sparse-switch and fill-array-data data) and per kind of switch case,
generated from the Sail model in `cpus/dalvik/sail/dalvik.sail` (our own
work, MIT; no Sail model of Dalvik existed) by this crate on the shared
Sail frontend `core/sail`, after the shared Java arithmetic
`cpus/dalvik/sail/java.sail` (see `cpus/dalvik/README.md`). Neither the generator nor Sail is needed to
build.

The model was written from the Android Open Source Project's pages:

- https://source.android.com/docs/core/runtime/dalvik-bytecode
- https://source.android.com/docs/core/runtime/instruction-formats

both retrieved 2026-12-24.

The functions declared in `dalvik.sail` with `val` and no body are the cut
line (`src/cut.rs`): the method's code units (known at lift time), the
frame registers by number and the result register, what the decoder
reports (name and operands), the exits (branch, switch, return, throw,
division by zero), the IEEE operations of the IR, and the runtime
primitives of the object model (`rl_j_*` and `rl_dvk_*`). Their lift-time side is
`cpus/dalvik/src/lift/rt.rs`.

Regenerate from the repository root, with the Sail library that
`cpus/arm64/gen/fetch-sail.sh` downloads:

    cpus/arm64/gen/fetch-sail.sh "$DIR"
    cpus/dalvik/gen/regen.sh "$DIR/lib"

`try` prints the templates of named opcodes (`90`, `2b`, `0100`, `packed`)
or why one fails:

    relift-cpu-dalvik-gen try "$DIR/lib" cpus/dalvik/sail/dalvik.sail 90 packed

The crate's test `tests/dexdump.rs` is the decode oracle: with
`RELIFT_DEXDUMP` naming dexdump from the Android build-tools, every
instruction of the Android formats fixtures and of
`cpus/dalvik/tests/fixtures/ops.dex` must decode to what dexdump prints.
