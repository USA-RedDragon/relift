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

## Enterprise DAVE and NICK (ep-step)

`ep-step` runs MAME's DAVE and NICK devices (`src/mame/enterprise/dave.cpp`,
`dave.h`, `nick.cpp`, `nick.h`, BSD-3-Clause, Curt Coder) and the resistor
network helper they use (`src/emu/video/resnet.cpp`, `resnet.h`,
`src/devices/machine/rescap.h`, BSD-3-Clause), wired as MAME's ep64 driver
wires them (8 MHz clocks, NICK's VIRQ on DAVE's INT1). They are fetched from
MAME commit `a8572262e93dbc7125d34ba01ce05440044c5beb`, each checked against
its SHA-256 in `ep-sources.txt`, and built unmodified. `ep/emu.h`,
`ep/screen.h`, `ep/logmacro.h` (the device, timer, memory, sound and screen
pieces the devices use; MAME's timers become an ordered list fired by
attoseconds) and `ep/ep-step.cpp` are MIT and contain no MAME code.
`ep/relift-step.c` runs relift's `runtime/guests/enterprise` on the same
script; `ep-scripts.py` writes the 48 scripts (port writes and reads at
T-states, video RAM contents) and `ep-compare.py` compares two outputs:
D/A levels on the 16 T-state sound grid, D/A and IRQ edge times, IN
results, and every scanline's 736 colour bytes. The script and output
formats are in the header of `ep/ep-step.cpp`.

    check/oracle/mame/build-ep.sh [cache dir]
    check/oracle/mame/ep-run.sh [cache dir] [test...]

Needs curl, sha256sum, clang and clang++ (`CC`, `CXX`). `ep-run.sh` builds
`relift-step`, writes the scripts to `<cache>/ep-run/scripts`, the outputs
to `<cache>/ep-run/out` and prints one comparison line per test.

### Results (relift at the commit adding this section)

| Tests | Compared | Result |
|---|---|---|
| nick_pixel, nick_lpixel, nick_attribute, nick_ch256, nick_ch128, nick_ch64, nick_margins, nick_vres_off, nick_lpt_reload | colour byte of every pixel of every scanline, 2-3 frames | 4,376,256 pixels, 0 differing; row placement equal |
| nick_altind, nick_fuzz_a/b/c | the same | 243,452 of 1,842,944 differ: MSBALT/LSBALT and ALTIND outside 2-colour PIXEL and character modes, and ATTRIBUTE in 4/16/256 colours, where relift follows ep128emu (MAME clears the bits without the alternate colours and always draws ATTRIBUTE in 2 colours) |
| nick_vint_irq | IRQ edges from VINT on INT1 | 8/8 edges, 0 T-states off |
| all | NICK palette RGB | 248/256 colours differ, max 16/255 per component, mean 4.83 (MAME: resistor network; relift: the Nick guide's formula) |
| tone_pure, tone_period_change, tone_volume, tone_max_period | D/A levels per 250 kHz tick | 0 of 65,607 ticks differ |
| int_tone0, int_tone1 | IRQ edges | 68/68, 0 T-states off |
| tone_sync | D/A levels | 367 of 12,474 ticks differ (max 63, mean 1.85): MAME restarts a released channel's timer from the write's time; relift and ep128emu reload the counter and count from the next 250 kHz tick |
| int_1khz, int_50hz, int_1hz, int_switch, fuzz_timers | IRQ edges, B4 reads | edge times off by up to 1,984 / 40,448 / 20,000 T-states; B4 reads mostly differ: MAME runs its dividers from its own start time, sets a latch only on a rising divider edge and keeps latches while an interrupt is disabled |
| dist_*, noise_*, hp_*, ring_*, dac_mode, fuzz_sound_*, fuzz_effects | D/A levels | 41-74% of ticks differ (single-feature scripts), 94-98% (random register runs), max 63 per channel: MAME's DAVE ignores R6 and the distortion, filter and ring modulator bits, and its D/A mode outputs R8/R12 once, not four times |

Where MAME does not model a part, relift follows Istvan Varga's DAVE notes
and is checked against ep128emu (`check/oracle/ep128emu`), where every sound
and timer script above is exact.

## uPD765A (upd765)

`upd765/run.sh` builds MAME unmodified at commit
`ccc8b7dcbe95d5ee34cf2a45fa625e6edc1601eb`, the commit
`runtime/chips/upd765` is ported from, with only the ZX Spectrum +3 driver
(`SOURCES=src/mame/sinclair/specpls3.cpp`; the tarball is checked against
its SHA-256), and runs its uPD765A from a Lua script. The +3 ROMs are fetched
from the Fuse project at run time and checked against MAME's CRCs; they are
never stored in relift. `upd765/gen_edsk.py` writes a synthetic EDSK disk.
`upd765/oracle.lua` parks the Z80 in a polling loop in RAM, writes the
commands of `scenario.txt` and `scenario-wp.txt` to the FDC ports, lets the
Z80 move the data bytes as a non-DMA +3 program does, and logs for every
step the bytes moved, their FNV-1a hash, the result phase and the emulated
time the last command byte was written. `upd765/gen_test.py` turns the two
logs into `runtime/chips/upd765/tests/upd765_mame_steps.h`, which
`upd765_mame_test.c` replays on `rl_upd765` with the same disk at the same
times (`make -C runtime test-floppy-chips`).

    check/oracle/mame/upd765/run.sh [cache dir]
    cp <cache>/upd765/out/upd765_mame_steps.h runtime/chips/upd765/tests/

Needs curl, sha256sum, python3, a C++ compiler and the SDL2, ALSA,
fontconfig and X11 development packages; the partial build takes about
2.5 GB in the cache dir.

The disk's rotational phase in MAME depends on the ROM's motor use before
the scenario, so two READ ID steps (`cal`, at the start and at the end) are
timed by the Z80's polls: the test moves its drive's phase until both find
MAME's sector within half a millisecond, which also checks the rotation
speed over the 53 s of the scenario.

### Results (relift at the commit adding this section)

| Scenario | Compared | Result |
|---|---|---|
| specify, sense interrupt, sense drive status, recalibrate, seek, read ID; read data, deleted data, skip, multi-sector, end of cylinder, missing sector, wrong cylinder, data CRC error, missing data mark, duplicate IDs; write data, format track, scan equal; write-protected write | bytes moved, data hash, result bytes of each of 39 steps | 39 of 39 equal; READ ID timing 3.4 us off at worst over 2 points |

Where the disk itself differs, the scenario avoids it rather than compare it:
MAME's EDSK loader writes a data CRC error sector as weak cells from its 256th
byte (only the count and result bytes of such a read are compared), and fills
a missing data field with gap bytes of its length where relift's floppy model
leaves it out (that sector is last on its track).

## SAA1099 (saa-step)

`ep/saa-step.cpp` (MIT, no MAME code) runs MAME's `saa1099_device`
(src/devices/sound/saa1099.cpp, BSD-3-Clause, built unmodified from the
files hashed in `saa-sources.txt`) at 8 MHz through the `ep/emu.h` shim
(its `sound_stream` now collects what `put_int` is given) and prints the
integer it hands its stream for each 31,250 Hz sample. It is built and run
by `check/oracle/saa1099/build.sh` and `run.sh`, beside SAASound and relift.

| Comparison | Scripts | Result |
|---|---|---|
| MAME vs SAASound | 40 | every script differs: 2,161,304 of 2,743,656 values, max 2400, mean 305.5 (SAASound raw units, 480 = one full channel) |
| relift (now a SAASound port) vs MAME | 40 | the same |

relift follows SAASound, which implements Hooper's real-chip measurements
and Jepael's noise recording (check/oracle/saa1099/README.md).
