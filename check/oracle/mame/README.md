# MAME oracles

## V810 (v810-step)

`v810-step` runs one instruction of MAME's NEC V810 core, or takes one
interrupt, the NMI or the address trap, per input line, so
`cpus/v810/tests/mame.rs` can compare the templates of `relift-cpu-v810`
with an independent implementation on random states. MAME's
`src/devices/cpu/v810` (BSD-3-Clause, Tomasz Slanina and Angelo Salese) and
the SoftFloat 3e files it uses (BSD-3-Clause, the Regents of the University
of California) are fetched from MAME commit
`6065dea60b64442a9a64076c61c2093893e6d400`, each checked against its
SHA-256 in `sources.txt`, and built unmodified; nothing is vendored, and the
binary is a separate process nothing in relift links. `emu.h` (the few
pieces of MAME's device and memory interfaces the core uses), `v810dasm.h`
and `v810-step.cpp` are MIT and contain no MAME code. The core runs without
bus timing (no wait-state callback), so its clocks are the ones the model
ports.

    check/oracle/mame/build-step.sh [cache dir]
    RELIFT_V810_CASES=cases.txt cargo test -p relift-cpu-v810 --test mame -- --nocapture
    <cache>/bin/v810-step < cases.txt > mame.txt
    RELIFT_V810_MAME_OUT=mame.txt cargo test -p relift-cpu-v810 --test mame -- --nocapture

Needs curl, sha256sum and clang++ (`CXX` overrides it). The input and
output line formats are in the header of `v810-step.cpp`. Memory nothing
wrote reads as a hash of the case's seed and the address on both sides;
every write is logged in order. The system registers MAME keeps but the
V810 reserves are cleared before each case.

The test makes random states for every encoding of both variants (V810 and
NVC; `RELIFT_V810_N` per encoding, default 200, `RELIFT_V810_SEED`), random
words that decode to nothing, and the interrupt, NMI and address-trap
entries; floating-point operands are drawn around the special exponents.
It compares the PC, every register, the PSW, the system registers, the
cycles, HALT and the fatal halt, and the writes. `RELIFT_V810_MUTATE=1`
breaks every lifted block (flips the low bit of every constant, adds a
cycle to every tick, moves a constant exit address by 4) and requires the
comparison to catch it in at least 95% of the forms (encodings, illegal
words and entries).

Result with `RELIFT_V810_N=200 RELIFT_V810_SEED=31`: 45,200 cases, 45,195
equal (3,382 of them a fatal halt on both sides), 5 known departures, 0
others.

### Where MAME and relift differ

| Case | Difference |
|---|---|
| ORBSU..NOTBSU with r28 = 0 | the template reads its words and writes the destination word back unchanged (the lifter makes no bus access under a run-time condition); MAME makes no access. Registers, flags and cycles agree |

Reads are not compared: the bit-string templates read the next source word
even where MAME does not.
