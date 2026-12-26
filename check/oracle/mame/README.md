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

### Results (relift with exact drive timing)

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

## WD floppy controllers (wd)

`wd/build.sh` builds MAME unmodified at a8572262e93dbc7125d34ba01ce05440044c5beb,
the commit runtime/chips/wd and runtime/chips/floppy port wd_fdc.cpp,
fdc_pll.cpp and imagedev/floppy.cpp from (tarball SHA-256
eab663064172214cd8bcbb33064de32f359bdf3de85390d8fc487cf8e66f6c1d), with
four BSD-3-Clause drivers, one per controller family: ampro (WD1772 at
8 MHz), rm380z (FD1771 at 1 MHz), kaypro (FD1793 at 1 MHz) and osborne1
(MB8877 at 998,400 Hz). The drivers' ROMs are replaced by stub files of DI;
HALT (the CPU only halts; MAME warns of the checksums); no ROM is fetched or
stored. `wd/oracle.lua` first waits to a whole nanosecond, writes the FDC
registers from Lua at chosen times (the machine's own CPU is halted; each
command 62 ns after a poll instant) and logs them in nanoseconds and
picoseconds, and on a grid (every 250 ns, 1,000 ns for
type I, at 3 mod the poll) samples DRQ, INTRQ and the status variable from
the controller's saved state, taking or giving each data byte at the first
poll that sees DRQ, and logs every register access, every change and the
drive's cylinder. `wd/gen_disk.py` writes the synthetic disks as MAME MFI
and as RLFLOPPY with the same flux cells: 40 tracks, FM (8 sectors of 256)
and MFM (9 of 512), cylinder 2 with sizes 128 to 1024, deleted marks (F8,
FA, F9 in FM), a data CRC error, an ID CRC error, a sector without a data
mark and one with another cylinder in its ID, and cylinder 3 with an
unformatted (weak) zone in sector 5; every flux transition sits 62 ns after
its cell's centre. `script-mfm.txt` and `script-fm.txt`
run restore, seek, step in, step out, step with update, seek with verify,
a force interrupt during a seek, read sector on every sector, multi-sector
read, write sector and read back, read address, read track, write track of a
new format and reads of it, and force interrupts on index and immediate.
`wd/relift-replay.c` (MIT) makes the same accesses at the same times on
runtime/chips/wd and counts differences; `wd/gen_test.py` pins the logs as
runtime/chips/wd/tests/wd_mame_steps.h, replayed by `wd_mame_test.c` (which
builds the same disk itself) in `make -C runtime test-floppy-chips`.

    check/oracle/mame/wd/build.sh [cache dir]       # about 1.8 GB, 8 min at -j20
    check/oracle/mame/wd/run.sh [cache dir]         # 6 runs, about 15 min each
    relift-replay fd1793 1000000 <cache>/wd/mfm.rlfloppy ds40 <cache>/wd/out/fd1793.txt

Needs curl, sha256sum, python3, a C++ compiler and the SDL2, SDL2_ttf, ALSA,
fontconfig and X11 development packages.

MAME's drive turns once in 200,000,002.98 ns (60 / 300 rpm computed in
single precision) while it places flux at whole-ns positions from each
revolution's start; relift's drive turns in exactly 200 ms. The replay gives
its drive MAME's timing with rl_floppy_drive_set_timing (a 200,000,002,980 ps
revolution whose positions span 200,000,000 ns), so both place every flux
cell at the same picosecond; wd_mame_test does the same.

Where an event falls exactly on an instant that one side samples, the two
emulators can disagree by rounding alone, so the oracle avoids such
instants rather than copy MAME's floating point. MAME computes a flux
transition's time as the position / 1e9 seconds in double precision and
rounds it to attoseconds, a few attoseconds either side of the exact time;
the WD1772's digital separator samples every 125 ns from the command's
start. With cell centres at odd multiples of 1 us (MFM) or 2 us (FM), whole
multiples of 125 ns, 101,570 transitions of the WD1772 run fell exactly on
a sample instant (counted by a probe in relift), and 4,227 read track edges
differed by one clock. Moving every transition 62 ns past its centre leaves
none on a sample instant of the commands that read the disk as generated
(the 38,126 that remain are in one write sector's ID search over a track
the controller wrote itself, which ends in record not found on both sides).
In the same way relift's DRQ and INTRQ, ticking on the controller's clock
from the command's start, fell exactly on a poll instant 5,610 times when
the command was written on the poll grid; written 62 ns after it, 20 times,
none at an edge that is compared. MAME's Lua resumes at a sub-nanosecond
fraction (for example 20,000,003.999 ns); oracle.lua waits to a whole
nanosecond first, the logs carry each access in picoseconds, and the replay
makes it with rl_wd_write_ps and rl_wd_read_ps.

### Results (relift at the commit making the disk tie-free)

Edges are DRQ rises and INTRQ changes; one agrees when relift's exact time
lies in the poll window MAME saw it in, and the error is its distance outside
that window. Reads are every status, track, sector and data register read.
The weak sector reads random bytes on both sides and is counted apart.

| Model, encoding | I restore/seek/step | II read/write sector | III read address/track, write track | IV force interrupt | Reads |
|---|---|---|---|---|---|
| FD1771 FM, 1 MHz | 13 edges, 0 differ | 4,495, 0 | 6,260, 4 (2 pairs), 0 ns | 2, 0 | 7,416, 0 |
| FD1793 FM, 1 MHz | 13, 0 | 4,495, 0 | 6,260, 4 (2 pairs), 0 ns | 2, 0 | 7,416, 0 |
| FD1793 MFM, 1 MHz | 13, 0 | 9,873, 0 | 12,512, 4 (2 pairs), 0 ns | 2, 0 | 15,665, 0 |
| MB8877 FM, 998,400 Hz | 13, 0 | 4,495, 0 | 6,255, 4 (2 pairs), 0 ns | 2, 0 | 7,416, 0 |
| MB8877 MFM, 998,400 Hz | 13, 0 | 9,873, 0 | 12,502, 4 (2 pairs), 0 ns | 2, 0 | 15,665, 0 |
| WD1772 MFM, 8 MHz | 13, 0 | 9,873, 0 | 12,512, 4 (2 pairs), 0 ns | 2, 0 | 15,665, 0 |

Every edge that differs is half of a pair: the two read address commands
end with their last DRQ and INTRQ in one poll slot, which MAME logs as one
change and the comparison counts as two (wd_mame_test allows the same case
at the end of the 6 write track commands). Every other edge lies in the poll
window MAME saw it in, 0 ns outside. Before the disk was made tie-free the
WD1772's read track differed in 4,227 edges, its read address in 6 more, and
the analog models had up to 12 edges 1 to 2 ns outside a window.

Not compared: the weak sector, read on both sides as random bytes (the
scripts end its read with a force interrupt, so the random number of bytes
it takes does not move the commands after it). Not proven against hardware:
the WD177x step timing Hatari measured (below and check/oracle/hatari).

The comparison found and fixed four differences in relift: the drive now
keeps its rotation phase while the motor is off (MAME's stopped position)
and counts the index it stops on towards spin-up; a WD177x command with the
h flag that starts the motor no longer takes an index pulse at that instant
as the first of its 5-revolution search; and the analog data separator keeps
the fractional part of its bit cell (the MB8877's 998,400 Hz clock), which
had drifted 1 ns per byte against MAME. Following Hatari's measurement on a
520 STF (check/oracle/hatari/README.md), a WD177x seek that has nothing to do
now takes at least 90 us where MAME ends it after the 6 us command commit.

## TRS-80 Model I, III and 4 (trs80)

`trs80/build.sh` builds MAME unmodified at a8572262e93dbc7125d34ba01ce05440044c5beb
(the same tarball as wd) with only the BSD-3-Clause drivers
src/mame/trs/trs80.cpp and trs80m3.cpp (with their trs80_m, trs80_v,
trs80m3_m and trs80m3_v parts) as the `trs80oracle` subtarget. MAME has no
separate Model 4 driver at that commit: trs80m4 lives in trs80m3.cpp.
`trs80/stubs.py` writes stub ROMs (a pattern with DI, LD SP and a jump to
itself at 0000, HALT at 0038 and 0066, so the CPU idles) and a patterned character generator for
the trs80 (Level I), trs80l2, trs80m3 and trs80m4 sets; no Tandy ROM is
fetched or stored. `trs80/oracle.lua` drives the idling machine from Lua:
memory and port writes and reads at chosen times, keys pressed through the
keyboard matrix's input fields, the floppy option of the CONFIG port, the
driver's latches read from its saved state (m_irq, m_mask, m_nmi_mask,
m_nmi_data, m_cassette_data, m_mode, m_port_ec, m_wait, m_cpl, the CPU's
INT, NMI and WAIT inputs and the cassette input level), polls of them on a
grid that log every change, and frames from the screen. `trs80/gen_cas.py`
writes the synthetic 250, 500 and 1500 baud CAS images MAME plays and
`trs80/gen_scripts.py` the scripts. `trs80/relift-replay.c` (MIT) replays a
log through runtime/guests/trs80 with the comparison in
runtime/guests/trs80/tests/oracle_replay.h; `trs80/gen_test.py` condenses
the logs (frames to hashes, the Model 4 map reads to every 111th address
plus 37E0-37EF, the 500 baud tapes to 400 ms) into
runtime/guests/trs80/tests/oracle_cases.h with the counts below, which
`oracle_test.c` checks in `make -C runtime test-trs80`.

    check/oracle/mame/trs80/build.sh [cache dir]     # about 3 min on top of the wd build at -j20
    check/oracle/mame/trs80/run.sh [cache dir]       # 10 scripts, about 4 min
    relift-replay 3 48 <cache>/trs80/out/m3.txt
    REPLAY_TOLERANCE_NS=90703 relift-replay 3 48 <cache>/trs80/out/m3cas.txt <cache>/trs80/out/m3cas.cas
    python3 check/oracle/mame/trs80/gen_test.py <cache>/trs80/out relift-replay runtime/guests/trs80/tests/oracle_cases.h

Build relift-replay from runtime/ with
`cc -O2 -std=c11 -D_GNU_SOURCE -Icore/include -Icore -Iguests/trs80 -Iguests/trs80/tests -Ichips/floppy -Ichips/wd ../check/oracle/mame/trs80/relift-replay.c guests/trs80/*.c chips/wd/*.c chips/floppy/*.c`.

### Results (relift at the commit adding this section)

Reads are memory and port reads; latch fields the driver variables at each
S line; edges the changes in a poll (each matched in order with MAME's, in
time within the poll step, or 90.7 us for the cassette, whose input MAME
samples at 11,025 Hz).

| Script | Machine | Reads | Latch fields | Edges | Pixels |
|---|---|---|---|---|---|
| m1 | Model I, 48K, floppy on | 12,418, 6 differ | 55, 0 | 14, 0 | 184,320 (3 frames), 0 |
| m3 | Model III, 48K | 12,430, 6 | 256, 0 | 9, 1 | - |
| m3video | Model III 64/32 columns, alternate set | 6, 0 | 48, 0 | - | 491,520 (6 frames), 0 |
| m4video | Model 4 pages, 80x24, 40x24, inverse, CRTC start | - | 88, 0 | - | 2,217,984 (19 frames), 9,225 in 2 frames |
| m4rtc | Model 4 heartbeat at 2 and 4 MHz | 16, 0 | 152, 0 | 16, 3 | - |
| m4map64 | Model 4, 64K, OPREG 00-73 | 699,600, 10 | 8, 0 | - | - |
| l1cas | Level I, 250 baud tape | - | 5, 2 | 1,510, 0 | - |
| m1cas | Model I, 500 baud tape | - | 5, 0 | 2,230, 0 | - |
| m3cas500 | Model III, 500 baud tape | - | 8, 0 | 2,230, 1 | - |
| m3cas | Model III, 1500 baud tape and interrupts | - | 8, 1 | 3,499, 1,748 | - |

Matched edges agree to 1 us on the heartbeat (the poll step), 2 us on the
1500 baud tape and 46 us on the 500 and 250 baud tapes (MAME's 90.7 us
cassette sampling). Every difference, and which side the Tandy manuals take:

- Printer status with nothing attached (17 reads: 5 Model I, 2 Model III, 10 Model 4): relift 30
  (selected, ready, paper, not busy, as xtrs), MAME 7F. The Model III
  Technical Reference Manual defines bits 7-4 only (busy, out of paper,
  unit select, fault; 1 = true); it does not say what the unconnected
  inputs read. Unsettled: partial.
- FDC status with an empty drive (1 Model I and 1 Model III read): relift's
  Model III/4 READY and HLT are "any drive selected" (Model III manual, disk
  bus selector logic); MAME takes not ready, write protect and index from
  its drive model with no disk.
- Port E4 (2 reads): relift shows the FDC's INTRQ line in bit 7, as the
  Model III manual describes the port ("status of FDC interrupt request");
  MAME shows only its latch. The motor timeout NMI (1 edge, 1 read) follows
  the manuals' 2 s one-shot; MAME's is commented out.
- Model 4 at 4 MHz (3 edges): relift interrupts on every 60 Hz vertical
  sync (Model 4 Technical Reference Manual 3.1.9, p.21: 30 Hz at 2 MHz,
  60 Hz at 4 MHz; xtrs TIMER_HZ_4 is 60); MAME stays at 30 Hz.
- Model 4 CRTC start past the 2K video RAM (2 frames, 9,225 pixels): relift
  wraps at 2K (the manual's 2K by 8 static video RAM, 3.1.8); MAME reads
  past its 2K buffer.
- 1500 baud port FF bit 7 (1,748 edges, 1 latch field): relift's 500 baud
  detector sets bit 7 on every falling edge (Model III manual p.17: two
  separate cassette circuits); MAME clears the whole byte when the falling
  edge interrupt is enabled. Bit 0 and both interrupt latches agree on all
  3,499 edges.
- l1cas's 2 latch fields: MAME's Level I machine has no Expansion
  Interface, so no 25 ms heartbeat; relift's Model I always has one.
- m3cas500's 1 edge: relift's bit 7 rises once at tape insertion (the
  replay starts relift's tape at MAME's first sample).

The stub ROMs first halted at 0004. MAME's Model I drives NMI from the
Z80's HALT output (trs80.cpp, the nmigate input merger), so the halted CPU
took an NMI, halted again at 0066 and took the next, pushing 0067 on each:
the stack walked down the whole address space every 277 ms and wrote 67 to
the FD1771's command register at 37EC (a step out with verify), whose
INTRQ then showed up in MAME only (4 edges, 2 latch fields and 1 read of m1
and m1cas). The stubs now loop at 0004 instead. The FD1771's own reset
restore (with no drive it steps 255 times at 40 ms and raises INTRQ) is
the same in both: MAME raised it within the 1 us poll ending 10,200,000,635
ns after reset, relift at 10,200,000,000 ns (wd_test checks it).

Fixed against the Tandy manuals while running this: the Model I heartbeat
is exactly 25 ms from the Expansion Interface's own 4 MHz oscillator
(Expansion Interface Service Manual, real-time clock; it was 44,352
T-states, 24.9997 ms); the Model III/4 heartbeat runs on the 60 Hz vertical
sync grid; the FDC wait watchdog ends a wait after 1,024 us (Model III
manual, wait state generation and WAITIMOUT logic; Model 4 manual 4.1.4; it
was 3 s); the Model III/4 motor one-shot is 2 s ("approximately two
seconds"); the Model III/4 FDC READY and HLT follow the drive select; the
1500 baud bit 0 latches only when its edge interrupt is enabled (Model III
manual p.17, ENCASINTF and ENCASINTR enable the latches); and Model I
addresses 37F0-37FF are not the FDC (the Expansion Interface decodes
37EC-37EF).

Not compared: the 128K Model 4 banks (MAME's RAM size option does not reach
the Model 4's RAM device), cassette output and Model 4 port 90 sound edges
(MAME's cassette output is not visible to Lua), side select, and the wait
watchdog (MAME has none). trs80gp is closed freeware for Windows with a GUI
and was not used. xtrs (Tim Mann, github.com/TimothyPMann/xtrs, master
tarball sha256 428063db08de8bab26b178aa1ac64ae549c1c23a3db156a68cd06c956b342b16)
is under a permissive licence (Clarendon Hill notice and MIT), not GPL; its
source was read for the 60 Hz and printer facts, and it was not run (it
needs a Tandy ROM and X11).

Sources (tmp copies, not stored): TRS-80 Micro Computer Technical Reference
Handbook, 2nd edition, 1982 (Model I); Expansion Interface Service Manual
(Radio Shack, catalogue 26-1140/1141/1142); Model III Technical Reference
Manual (Tandy, 1981); Model 4 Technical Reference Manual (Tandy, 1983); all
from archive.org.
