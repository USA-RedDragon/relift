# JVM lifting templates from Sail

`src/lift/generated.rs` in `cpus/jvm` holds one Rust function per JVM
opcode, per wide form and per kind of switch case, generated from the
Sail model in `cpus/jvm/sail/jvm.sail` (our own work, MIT; no Sail model
of the JVM existed) by this crate on the shared Sail frontend `core/sail`,
after the shared Java arithmetic `cpus/dalvik/sail/java.sail` (see
`cpus/jvm/README.md`). Neither the generator nor Sail is needed to build.

The model was written from The Java Virtual Machine Specification, Java SE
25 Edition, https://docs.oracle.com/javase/specs/jvms/se25/html/,
retrieved 2026-12-25.

The functions declared in `jvm.sail` with `val` and no body are the cut
line (`src/cut.rs`): the method's code bytes and the instruction's offset
(known at lift time), the locals by number, the operand stack at its
lift-time depth and the result register, what the decoder reports, the
exits (branch, switch, return, throw, refusal, division by zero), the IEEE
operations of the IR, and the object operations, which carry raw operands
to `cpus/jvm/src/lift/rt.rs`, where the guest's resolver resolves them.

Regenerate from the repository root, with the Sail library that
`cpus/arm64/gen/fetch-sail.sh` downloads:

    cpus/arm64/gen/fetch-sail.sh "$DIR"
    cpus/jvm/gen/regen.sh "$DIR/lib"

`try` prints the templates of named opcodes (`60`, wide `w84`, `table`,
`lookup`) or why one fails:

    relift-cpu-jvm-gen try "$DIR/lib" cpus/jvm/sail/jvm.sail 60 w84 table

The crate's test `tests/javap.rs` is the decode oracle against `javap -c`
(run when `RELIFT_JAVAP` names javap), over the fixture tables of
`relift-cpu-jvm-testkit`.
