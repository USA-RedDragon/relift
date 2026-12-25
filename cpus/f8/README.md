# cpus/f8

The Fairchild F8 frontend (`relift-cpu-f8`): the 3850 CPU with the program
and data counters of a 3851 PSU or 3853 SMI. The decoder takes the opcode
byte and the lifter to `relift-ir` runs its template. Every template is
generated from our own Sail model `sail/f8.sail` (`gen/README.md`); the
generated file is committed. The semantics, status flags and ROMC cycle
sequences are ported from MAME's BSD-3-Clause F8 core (`NOTICE-mame`).

State is A, the W bits (sign, carry, zero, overflow, ICB), the 6-bit
scratchpad pointer IS (ISAR, with the octal increment and decrement of
the IS+ and IS- forms), the stack register PC1 and the data counters DC0
and DC1. The 64-byte scratchpad (J is r9, H r10 and r11, K r12 and r13, Q
r14 and r15) is an `IoLoad`/`IoStore` at 0x10000 plus the register.
Memory through DC0 is at its 16-bit address, the I/O ports at 0x10100
plus the port (0 and 1 the CPU's, 4 to 255 those of the PSU, SMI or
other devices) and the interrupt vector at 0x10200 and 0x10201 (`regs`).
Each access is placed at its clock (short ROMC cycle 4 clocks, long 6),
and an instruction's count includes the fetch of the next opcode, as
MAME's core counts it. The vectored interrupt entry is the block at
`ENTRY`; `privileged` names the opcodes after which no interrupt is
taken. An opcode the model leaves undefined fails to lift.

```sh
cargo test -p relift-cpu-f8
```

`census.tsv` counts the templates: 242 of the 256 opcode bytes (the other
14 are undefined) and the interrupt entry. `tests/mame.rs` runs vectors
from MAME's F8 core (`check/oracle/f8`) on the IR interpreter:

    check/oracle/f8/build.sh "$DIR"
    "$DIR/bin/f8-step" 200 1 > vectors.jsonl
    RELIFT_F8_VECTORS=vectors.jsonl cargo test -p relift-cpu-f8 --test mame -- --nocapture

The per-CPU runtime layer is `runtime/cpus/f8`: the context of `relift/f8/abi.h`
(one field per register slot), the interrupt acceptance and the bus device.
`relift/tests/mcs48_f8_emit.rs` runs every template as emitted C against the
IR interpreter:

    cargo test -p relift --test mcs48_f8_emit -- --nocapture
