# cpus/mcs48

The Intel MCS-48 frontend (`relift-cpu-mcs48`): 8048, 8049, 8035 and 8039.
The decoder takes the opcode byte and the lifter to `relift-ir` runs its
template. Every template is generated from our own Sail model
`sail/mcs48.sail` (`gen/README.md`); the generated file is committed. The
semantics, flags, timer and cycle counts are ported from MAME's
BSD-3-Clause MCS-48 core (`NOTICE-mame`).

State is A, the PSW bits (CY AC F0 BS SP), F1, the A11 latch of SEL MB0
and SEL MB1 (applied by JMP and CALL, not while an interrupt is in
progress), the interrupt-in-progress flag RETR clears, the external and
timer interrupt enables, the timer with its /32 prescaler, the timer flag
and the pending timer interrupt, the event counter state and the P1 and
P2 latches. R0 to R7 (bank 0 at 0x00, bank 1 at 0x18), the stack
(0x08 to 0x17) and @R0/@R1 are internal RAM, an `IoLoad`/`IoStore` at
0x1000 plus the address masked to the RAM size (`Ram::B64` 8048,
`Ram::B128` 8049). MOVX is at 0x1100 plus the address, MOVP, MOVP3 and
JMPP read program memory at their address, and BUS, P1, P2, PROG (the
8243 strobe), T0, T1, INT and the ENT0 CLK enable are at 0x1200 to 0x1207
(`regs`). Each access is placed at its machine cycle (15 oscillator
clocks), so a device such as the Odyssey 2 VDC sees the bus timing. The
external (to 0x003) and timer (to 0x007) interrupt entries are blocks at
`ENTRY` plus `Entry`. An opcode the model leaves undefined fails to lift.

```sh
cargo test -p relift-cpu-mcs48
```

`census.tsv` counts the templates: 230 of the 256 opcode bytes (the other
26 are undefined on the 8048) and both interrupt entries. `tests/mame.rs`
runs vectors from MAME's opcode handlers (`check/oracle/mcs48`) on the IR
interpreter:

    check/oracle/mcs48/build.sh "$DIR"
    "$DIR/bin/mcs48-step" 200 1 > vectors.jsonl
    RELIFT_MCS48_VECTORS=vectors.jsonl cargo test -p relift-cpu-mcs48 --test mame -- --nocapture

The per-CPU runtime layer is `runtime/cpus/mcs48`: the context of `relift/mcs48/abi.h`
(one field per register slot), the interrupt acceptance and the bus device.
`relift/tests/mcs48_f8_emit.rs` runs every template as emitted C against the
IR interpreter:

    cargo test -p relift --test mcs48_f8_emit -- --nocapture
