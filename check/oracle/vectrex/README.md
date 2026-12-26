# Vectrex beam oracle (MAME vectrex analog model)

Proves `runtime/guests/vectrex/beam.c` and its VIA wiring in `vectrex.c`
against MAME's own Vectrex analog and video code, run unmodified. Both sides
get the same stream of VIA register writes at the same CPU cycles; each prints
what it drew; `compare.py` fits one space to the other and reports the error.

## Licences

MAME's Vectrex driver (`vectrex.cpp`, `vectrex.h`, `vectrex_m.cpp`,
`vectrex_v.cpp`, Mathis Rosenhauer) and `6522via.cpp`/`6522via.h` (Peter
Trauner, Mathis Rosenhauer) are all `license:BSD-3-Clause` in their headers at
the pin. No GPL file is used. Files are fetched, sha256-checked, never
vendored. `build.sh`, `compare.py`, `shim/`, `vectrex-beam-step.cpp`,
`vectrex-ours-step.c` and `tu-*.cpp` are MIT.

## Pinned source

`https://github.com/mamedev/mame` commit `6065dea60b64442a9a64076c61c2093893e6d400`:
`src/mame/miltonbradley/{vectrex.cpp,vectrex.h,vectrex_m.cpp,vectrex_v.cpp}` and
`src/devices/machine/{6522via.cpp,6522via.h}`; sha256 of each is in `build.sh`.

## Build and run

    check/oracle/vectrex/build.sh [cache dir] [build dir]
    python3 -I check/oracle/vectrex/compare.py <build dir>/bin

Needs curl, sha256sum, python3, clang++ and clang (`CXX`, `CC` override).
Through the heavy queue: `$H --light sh check/oracle/vectrex/build.sh`.

`shim/emu.h` stands in for MAME's `emu.h`: 128-bit attotime, a timer
scheduler (`timer_alloc`, `timer_set`, `adjust`, `remaining`), the 1.5 MHz CPU
clock, device handlers, and a `vector_device` that records nothing (the
stepper reads `add_point`'s points out of `m_points`). The stepper
`vectrex-beam-step` includes MAME's translation units with `private` made
public, builds a `vectrex_state`, wires `mos6522_device` to `via_pa_w`,
`via_pb_w`, `via_ca2_w`, `via_cb2_w`, and runs the scheduler to each write.

Protocol (stdin): `w <cycle> <reg 0-15> <value>`, `e <end cycle>`. MAME
prints `P <cycle> <x> <y> <intensity>` per `add_point`; ours prints
`S x0 y0 x1 y1 brightness start end` (ticks, `Q` gives ticks per clock).

## Scenes

Synthetic, in the style of the executive's routines (Reset0Ref, Intensity_a,
Moveto_d, Draw_VL, Dot_d, dashed lines through the shift register), after the
Vectrex Programmer's Manual vol. I (F. Taft) and the programming notes at
`oldies.malban.de/firstvectrex/vectrex/VECTREX.TXT`: Y to the DAC with the mux
selecting the hold, mux off, X to the DAC, T1 scale, SR=$FF unblanks, T1H
starts the ramp, SR=0 blanks.

## Results

Scale fit over 210 endpoint pairs: ours = a * MAME + b, a = 0.03091541
(expected 17/550 = 0.03090909, MAME's `INT_PER_CLOCK` 550 against our 17 per
unit per clock); per axis 0.03091929 and 0.03090939; offsets are the half
visible area (303946 and 405135 beam units, centre of 300x400 px). MAME's
ROT270 mapping (MAME x is our y) is applied in `compare.py` only.

Endpoint error is max over lit endpoints as a fraction of screen width; start
timing is ours minus MAME's lit start in clocks.

| scene | endpoint err before | after | start dt before (clk) | after |
|---|---|---|---|---|
| line h/v/d at scale 24, 60, 120 | 0.0267 - 0.0297 | 0.00014 - 0.00017 | -16.75 | 0.00 |
| line_neg | 0.0283 | 0.00016 | -16.75 | 0.00 |
| zero_recentre | 0.0285 | 0.00016 | -16.75 | 0.00 |
| offset +10, -20 | 0.0280, 0.0284 | 0.00015, 0.00014 | -16.75 | 0.00 |
| dash f0, cc, aa, fe | 0.0346 | 0.00014 - 0.00021 | 0.00 | 0.00 |
| brightness | 0.0331 | 0.00014 | -16.75 | 0.00 |
| box | 0.0286 | 0.00015 | -16.75 | 0.00 |
| vector_list (28 lines) | 0.0297 | 0.00016 | -16.75 | 0.00 |
| dot (stationary dwell end) | not paired | end dt 0.00 | - | 0.00 |

"Before" is the vectrexy-derived model (ramp up 5 / down 10, X delay 6, blank
delayed with the VIA, /ZERO held) measured against MAME with a fresh fit; that
model's own fit gave a = 0.0332 (7% off 17/550) because its line lengths differ.
Brightness: MAME's intensity is `2 * Z` and ours is `Z`; every level pairs
exactly (2->1, 32->16, 64->32, 128->64, 160->80, 192->96, 254->127).

Remaining error: 0.00021 of screen width at worst (dash_aa), 88 beam units.
Reason: MAME computes a line's length in whole integrator units per update
(`int length = ... * INT_PER_CLOCK * dt` truncated) and its time base is
attoseconds truncated per clock; ours is exact integer arithmetic in quarter
clocks. The analog delay is 8500 ns = 12.75 clocks, represented exactly as 51
quarter-clock ticks. MAME's integrator is itself a simplification of the real
circuit (no settling curve, linear ramp, instant switch).

Where MAME and vectrexy disagree (all analog inputs 12.75 clocks late and
/BLANK immediate against ramp up 5 / down 10, X 6, blank delayed), no
published scope measurement was found, so MAME is the oracle.

## Corner gaps

`corners.py` runs a box and a triangle (the lane's PNG demo program) as a VIA write stream (ACR $18,
PCR via CA2 /ZERO and CB2 /BLANK, PB mux and S/H, PB7 /RAMP, port A DAC) through both steppers:

    python3 -I check/oracle/vectrex/corners.py <build dir>/bin

Stream `early` asserts /BLANK 2 clocks after /RAMP is released; stream `late` keeps /BLANK released
14 clocks after it, past the 12.75 clock analog delay, which is how the executive's Draw_VL sequences
a line (the ramp is still running in the analog circuit when the software releases it, so the beam
must stay lit until the delay has passed; see the programming notes cited above). Gap is the
distance from one lit line's end to the next one's start; fraction is of the screen width
(606,000 beam units).

| joint | early MAME | early relift | late MAME | late relift |
|---|---|---|---|---|
| box (sq,-sy) | 21928 (0.0361) | 21930 (0.0361) | 0 | 0 |
| box (sq,sy) | 21928 (0.0361) | 21930 (0.0361) | 0 | 0 |
| box (-sq,sy) | 21745 (0.0358) | 21747 (0.0358) | 0 | 0 |
| box closing at the start | 21564 (0.0355) | 21565 (0.0355) | 511 (0.0008) | 511 (0.0008) |
| tri 1 | 21563 (0.0355) | 21564 (0.0355) | 0 | 0 |
| tri 2 | 23448 (0.0386) | 23450 (0.0386) | 0 | 0 |
| tri 3 | 25747 (0.0424) | 25750 (0.0424) | 0 | 0 |
| tri 4 | 25848 (0.0425) | 25851 (0.0425) | 0 | 0 |
| tri end vs its first point | 8388 (0.0138) | 8393 (0.0138) | 656 (0.0011) | 653 (0.0011) |

MAME and relift agree within 3 units (0.000005 of the width) in both streams. Early /BLANK leaves
every corner open by the ramp's 10.75 unblanked-clock overrun (about 0.036 of the width) in MAME
exactly as in relift; late /BLANK closes every joint in both. The residual closing gaps are the demo's
own integer velocity rounding.

## Screen edge

`beam.h` carries `VECTREX_SCREEN_HALF_W` (303826) and `VECTREX_SCREEN_HALF_H`
(405101) beam units, portrait 3:4. Source: `vectrex.cpp` `set_visarea(0, 399, 0, 299)`
with `ROT270` (width 300, height 400 px), 65536 MAME units a pixel, times the
fitted 17/550.
