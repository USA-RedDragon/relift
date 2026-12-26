# Apple II video oracle (MAME a2_video_device)

Proves `runtime/guests/apple2/video.c` against MAME's own Apple II video code
(`a2_video_device`), run unmodified. Both sides get the same main and
auxiliary RAM, the same soft-switch state and the same character generator
image; each renders 192 lines of 560 dots; `compare.py` compares the
monochrome dot streams exactly and the color output as pixel differences.

## Licences

`apple2video.cpp` and `apple2video.h` (R. Belmont) are `license:BSD-3-Clause`
in their headers at the pin (`build.sh` checks the header line). No GPL file
is used and no MAME file is vendored. Files are fetched, sha256-checked, never
committed. `build.sh`, `compare.py`, `shim/`, `apple2video-mame-step.cpp`,
`apple2video-ours-step.c`, `tu-a2v.cpp` and `results.tsv` are MIT.

No Apple ROM is used. The character ROM image is generated at run time from
relift's own MIT glyph table (`runtime/guests/apple2/font.c`, through
`a2_video_init`) and laid out the way `a2_video_device` reads its character
region: 8 bytes a character, bit 0 the leftmost dot for the IIe, reversed for
the II and II+ (MAME flips them), inverse and flash polarity as each model's
`get_text_character` expects.

## Pinned source

`https://github.com/mamedev/mame` commit `6065dea60b64442a9a64076c61c2093893e6d400`:
`src/mame/apple/{apple2video.cpp,apple2video.h}`; sha256 of each is in
`build.sh`.

## Build and run

    check/oracle/apple2video/build.sh [cache dir] [build dir]
    python3 -I check/oracle/apple2video/compare.py <build dir>/bin <work dir> <results.tsv> [screens per mode]

Needs curl, sha256sum, python3, clang++ and clang (`CXX`, `CC` override).
Through the heavy queue: `$H --light sh check/oracle/apple2video/build.sh`.

`shim/emu.h` stands in for MAME's `emu.h`, `emupal.h`, `screen.h` and
`machine/ram.h`: a bitmap, a screen with a frame counter, a device base, a
palette interface, a vidconfig port whose value the stepper sets. The stepper
includes MAME's translation unit with `private` made public, builds an
`a2_video_device` for model II or IIe, points it at the scenario's RAM and
character image, sets the switches directly and calls `screen_update`.

Protocol: a scenario file is a run of 131080-byte records: model (0 II, 1 II+,
2 IIe, 3 enhanced IIe), switch flags A, switch flags B, switch column (0: no
mid-line change), switch line, flash phase, 2 spare bytes, 64 KiB main RAM,
64 KiB auxiliary RAM. Flags: TEXT 1, MIXED 2, PAGE2 4, HIRES 8, 80STORE 16,
80COL 32, ALTCHARSET 64, DHIRES (AN3 clear) 128. Each side writes, per
scenario, 192 x 560 monochrome dots (MAME: `B&W for NTSC shader` monitor,
white pen = dot; ours: `a2_video_frame` dots), then two color frames of
RGBA: MAME with the pixel-run algorithm (color monitor, lo-res artifacts off)
and with the box filter plus lo-res artifacts; ours with `A2_COLOR_IDEAL` and
`A2_COLOR_NTSC`.

Mid-line change: MAME renders columns `0..col-1` of the line with flags A and
the rest with flags B, through the same cliprect path its `update_partial`
uses (the 14-dot cliprect granularity of `screen_update`). Ours calls
`a2_display_run` to the cycle of that column, changes the switches and runs
on.

## Scenes

Seeded random bytes (`random.Random(1234)`) in every display mode and model:
text 40 and 80, alternate set, lo-res, hi-res, double lo-res, double hi-res,
mixed, page 2, 80STORE with page 2, DHIRES without 80COL, flash both phases.
Hand-made: hi-res bars with bit 7 set and clear, single dots, one-dot lines,
double lo-res nibble ramps (plain and mixed), double hi-res patterns and
colour bars. Mid-line: text to hi-res, lo-res to hi-res, hi-res to text at
columns 5, 20 and 33 of line 90.

## Results

Full per-model table: `results.tsv` (3 random screens a mode and flash
phase, models II, IIe, enhanced IIe; II+ has the II's video and is not run
separately). Mono mismatch counts dots (of 107,520 a screen); color columns
count pixels that differ at all and the largest channel error (0-255). The
color columns are against MAME's color output and its palette (the Apple II
Video Display Theory palette), which relift's `a2_palette` does not match
exactly (relift's is the common ideal palette), so every colored pixel counts
as differing there; the max error is the figure to read.

| mode | screens | dots compared | mono mismatch | ideal diff px / max | ntsc diff px / max |
|---|---|---|---|---|---|
| text 40 (page 1, 2, alternate) | 48 | 5,160,960 | 0 | 0 / 0 | 2,362,738 / 128 |
| text 80 (page 1, 2, alternate) | 36 | 3,870,720 | 0 | 0 / 0 | 2,675,529 / 192 |
| lo-res (page 1, 2, 80STORE) | 48 | 5,160,960 | 0 | 4,519,200 / 110 | 4,517,728 / 38 |
| lo-res mixed | 30 | 3,225,600 | 0 | 2,354,408 / 110 | 2,600,159 / 252 |
| hi-res (page 1, 2, 80STORE) | 48 | 5,160,960 | 0 | 1,693,651 / 255 | 3,227,935 / 38 |
| hi-res mixed | 36 | 3,870,720 | 0 | 1,059,244 / 255 | 2,310,971 / 252 |
| hi-res bars, dots, lines | 15 | 1,612,800 | 0 | 200,364 / 255 | 473,688 / 38 |
| double hi-res | 40 | 4,300,800 | 0 | 3,631,849 / 255 | 3,749,086 / 255 |
| double lo-res | 40 | 4,300,800 | 1,013,996 | 3,548,636 / 255 | 3,826,714 / 255 |
| hi-res with DHIRES, 80COL clear | 12 | 1,290,240 | 161,524 | 320,008 / 255 | 885,798 / 172 |
| lo-res with DHIRES, 80COL clear | 12 | 1,290,240 | 0 | 1,127,744 / 255 | 1,125,816 / 38 |
| mid-line text, lo-res, hi-res changes | 27 | 2,903,040 | 3,672 | 888,601 / 255 | 1,755,268 / 255 |

Text, lo-res, hi-res (both bit 7 states), mixed, page 2, 80STORE, 80-column,
alternate set and double hi-res monochrome dots match MAME exactly. All
differences in the mono column are the known approximations below, plus one
mode difference (listed after them).

### The three known approximations, sized

1. Mid-line mode changes. Ours switches mode at a line boundary, MAME at the
   dot. Every differing dot of a mid-line scenario is on the switch line and
   left of the switch (ours has the new mode there): at columns 5, 20 and 33
   (70, 280 and 462 dots before the switch) text to hi-res differs in 32,
   135 and 218 dots, lo-res to hi-res in 29, 139 and 228, hi-res to text in
   42, 136 and 235 (`logs/g11/midline.txt` of the lane). Dots right of the
   switch and all other lines match. Cost: up to one line of up to 560 dots
   per mode switch; a game that switches mid-line for a split screen is
   wrong on that line by up to the whole part left of the switch.
2. Double lo-res aux/main nibble rotation. The auxiliary cell matches; the
   main cell is the same nibble rotated one dot on MAME, which ours does not
   apply. On 6 random screens 11,520 of
   11,520 auxiliary cells match and 1,462 of 11,520 main cells match; over
   all double lo-res scenes 1,013,996 of 4,300,800 dots (23.6%) differ.
3. NTSC color filter. Relift's 4-dot box with a 20 degree chroma rotation
   against MAME's box filter on its palette: max channel error 38 on lo-res
   and hi-res (up to 255 on pixels at a mode edge, where text rows meet
   graphics in mixed mode, 252), 128 on 40-column text, 192 on 80-column text
   and 255 on double modes. Against MAME's pixel-run algorithm the ideal
   renderer differs in nearly every colored pixel (palette), max channel error
   110 on lo-res, 255 on hi-res and double modes (an ideal hi-res pixel is a
   solid color where MAME's run coloring shades runs of 2-3 dots).

### Not a known approximation: DHIRES set, 80COL clear (hi-res)

With AN3 clear and 80COL clear, MAME's `hgr_update` ignores bit 7 of every
byte ("verified on h/w: setting dhires w/o 80col emulates a rev. 0 Apple ][
with no orange/blue"); relift still delays the byte's 14 dots. 161,524 of
1,290,240 dots differ on random screens. Minimal repro: IIe, HIRES set, TEXT
clear, 80COL clear, AN3 clear, byte $81 at $2000: MAME's line 0 starts at dot
0 with the lit pixel, ours one dot late.

## Reproducing

    sh check/oracle/apple2video/build.sh <cache> <build>
    python3 -I check/oracle/apple2video/compare.py <build>/bin <work> results.tsv 3
