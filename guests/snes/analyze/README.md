# relift-snes-analyze

The static 65C816 code discovery for SNES cartridges, on the shared engine of `relift-discover` (`core/discover`) and the power-on address map of `relift-snes-formats`.

A unit is a block address of `relift-cpu-w65c816`: the 24-bit address with the mode field (E, M, X) above it, the convention of `runtime/cpus/w65c816/include/relift/w65c816/abi.h`. `REP`, `SEP`, `XCE`, `PLP` and `RTI` lead to the units of the mode they leave, so code reached in two modes is lifted twice; `Report::multi_mode` counts the addresses lifted in more than one mode. `D`, `DB` and the mode are the frame context: a function called with constant values resolves its direct-page and absolute addresses.

The walk starts at RESET in emulation mode (D, DB and K 0). Interrupts can come in any mode the main code runs in, which static discovery cannot narrow down, so the native NMI and IRQ handlers are walked in every native mode the main code reaches (`Report::handler_modes`), and the emulation vectors only when the main code never leaves emulation mode. `BRK` and `COP` are calls through their vectors; ABORT is never raised on the console.

Resolved: direct branches, `JSR`/`JSL` and their returns, `JMP (abs,X)` and `JSR (abs,X)` through ROM tables bounded by the data the walk reads, returns to pushed addresses (`PEA` or a table entry pushed with `PHA`, then `RTS`), and `PHP`...`PLP` restoring the mode. Reported as misses, never interpreted: indirect transfers with unknown targets (with how they were tried), transfers into work RAM (code copied there at run time, keyed by its unit), bytes that are no instruction, and targets whose mode is unknown.

`RTI` is a return of its frame: the three bytes it pulls (P, PCL, PCH) are the frame's entry bytes, which the engine reads as the return address of an interrupt entry or of a `BRK`/`COP` call. An `RTI` used as a jump to pushed constants is not resolved to them.

```sh
cargo test -p relift-snes-analyze
```

Tests build synthetic LoROM and HiROM cartridges in-test; no game data is used.
