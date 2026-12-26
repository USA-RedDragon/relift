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
colour bars. Mid-line: 10 switches on every model (text, lo-res and hi-res in
each direction, PAGE2 in lo-res, hi-res and text, MIXED) and 9 more on the
IIe (40/80 columns, double lo-res and hi-res in and out, 80COL and DHIRES
toggles in hi-res, 80STORE) at columns 1, 5, 12, 20, 27, 33 and 39 of line 90.

## Results

Full per-model table: `results.tsv` (3 random screens a mode and flash phase,
models II, IIe, enhanced IIe; II+ has the II's video and is not run
separately; 128 mono rows plus 9 right-edge rows, 336 mid-line scenarios). Mono mismatch counts dots (of
107,520 a screen). Colour columns count pixels that differ at all and the
largest channel error (0-255) against MAME's colour output: `ideal` against
its pixel-run algorithm (a heuristic for artifact colour, not hardware; the
palette is the Apple II Video Display Theory one and relift's `a2_palette` is
the same table), `ntsc` against its box filter with lo-res artifacts. The
`solid` columns count pixels inside areas where the dot stream repeats every 4
dots for 4 or more dots (a solid colour), and how many differ from MAME's
colour there and by how much.

| mode | screens | dots | mono mismatch | ideal diff px / max | ntsc diff px / max | solid px / differing / max |
|---|---|---|---|---|---|---|
| text 40 | 48 | 5,160,960 | 0 | 0 / 0 | 3,566,969 / 143 | 1,892,938 / 342,900 / 128 |
| text 80 | 36 | 3,870,720 | 0 | 0 / 0 | 3,322,307 / 191 | 1,103,615 / 571,374 / 191 |
| lo-res | 48 | 5,160,960 | 0 | 0 / 0 | 1,565,032 / 155 | 3,506,216 / 0 / 0 |
| lo-res mixed | 30 | 3,225,600 | 0 | 0 / 0 | 1,190,554 / 255 | 2,020,728 / 36,894 / 255 |
| hi-res | 48 | 5,160,960 | 0 | 1,164,807 / 255 | 3,951,182 / 155 | 1,178,652 / 0 / 0 |
| hi-res mixed | 36 | 3,870,720 | 0 | 729,180 / 255 | 2,911,282 / 255 | 976,645 / 41,822 / 255 |
| hi-res bars, dots, lines | 15 | 1,612,800 | 0 | 108,504 / 255 | 674,364 / 155 | 910,917 / 0 / 0 |
| double hi-res | 40 | 4,300,800 | 0 | 1,653,274 / 255 | 3,495,487 / 255 | 817,869 / 31,814 / 255 |
| double lo-res | 40 | 4,300,800 | 0 | 0 / 0 | 2,673,603 / 255 | 1,624,054 / 37,220 / 255 |
| hi-res with DHIRES, 80COL clear | 12 | 1,290,240 | 0 | 160,338 / 255 | 968,368 / 155 | 313,772 / 0 / 0 |
| lo-res with DHIRES, 80COL clear (7M LORES, documented deviation from MAME) | 12 | 1,290,240 | 502,776 | 1,096,104 / 255 | 1,157,216 / 255 | 877,000 / 767,112 / 255 |
| mid-line switches | 336 | 36,126,720 | 0 | 3,895,629 / 255 | 23,503,548 / 255 | n/a |

Every monochrome dot of every row matches MAME except the documented
deviations below: 0 mismatches in 126 of 128 result rows, including text, lo-res, hi-res (both bit 7 states), double modes, mixed,
page 2, 80STORE, flash and every mid-line switch.

### How the exactness was reached

1. Mid-line switches. `a2_display_run` renders one 14-dot column at a time
   (cycle 25 + column of the line) with the switches in effect when the beam
   reaches it, as `update_partial` does in MAME. The synthetic test in
   `video_test.c` and the 336 scenarios here need 0 differing dots.
2. Double lo-res. The main cell's nibble is rotated one dot (dot d is lit by
   bit (d + 1) & 3); the auxiliary cell is not.
3. Hi-res with HIRES set, TEXT clear, 80COL clear and AN3 clear on the IIe and
   IIc: bit 7 is ignored (no half-dot delay), as MAME's `hgr_update` does.
   Apple IIe Technical Note #3, "Double High-Resolution Graphics" (Baum 1983,
   rev. Deatherage, Baxter and Birse, November 1988) says that in double
   hi-res (80COL set, AN3 clear) the most significant bit is ignored and "the
   half-dot shift does not exist"; it is silent on 80COL clear with AN3 clear
   (no published document found that describes it; the IIe and IIc Technical
   Reference Manuals and Sather were not available to read). MAME's source
   comment says the behaviour was verified on hardware, so relift follows
   MAME, and the hardware gate is AN3 alone. The same note says Control-Reset
   turns AN3 on, so reset now sets annunciator 3 on the IIe and IIc and the
   delay is on by default.
4. NTSC. See the doc comments in `video.h` and `video.c`: a 7-tap triangular
   luma/chroma filter and a synchronous demodulator at the dot phase, the 80
   column streams one dot later against the burst, the FCC YIQ matrix scaled
   to the published palette. Solid colours decode to the published palette
   to the integer on every solid area of the full-screen lo-res, hi-res and
   DHIRES-without-80COL scenes (0 differing of 6.8 million solid pixels). The
   solid-area differences in the double modes are rows where text meets
   graphics (their mixed scenes); the rest are in rows MAME draws with no
   colour processing at all: text (white or black dots, 40 and 80 columns)
   and the text rows of mixed mode. relift runs those dots through the same
   band-limited decode (a 2-dot lit run decodes as grey, not white), which is
   what a composite monitor shows; MAME's monochrome text path is not a model
   of the signal. Against MAME's pixel-run heuristic hi-res differs at fringes
   by up to 155 per channel and in nearly every coloured pixel, as expected of
   two different colour models.

## Reproducing

    sh check/oracle/apple2video/build.sh <cache> <build>
    python3 -I check/oracle/apple2video/compare.py <build>/bin <work> results.tsv 3

## Documented deviations from MAME

`compare.py` writes a `status` column and exits non-zero for any row that is
neither `match` nor a documented deviation whose own check passes. These rows
are not passes; they are behaviour MAME's `a2_video_device` lacks, taken from
Sather, "Understanding the Apple IIe" and tested against an independent model
in `compare.py`:

| row | MAME | relift | source |
|---|---|---|---|
| IIe and enhanced IIe, lo-res with DHIRES set and 80COL clear (7M LORES, AN3 low with a 64K card) | uses the ordinary 14M pattern; both branches emit the same bits in `lores_update` | Sather specifies a 7 MHz shift clock and the ROM's repeated, odd-column-rotated nibble. Relift uses the documented shift pattern: seven bits per cell, two dots per bit. Its monochrome output agrees with the independent RAM model for all 12 screens in these two rows; the pinned MAME renderer does not implement this mode. | p. 8-23 items 3 and 5, Table 8.9 (S1, S3), Table 8.10 (p. 8-28) |
| II, nine hi-res scene rows under "right edge dot" (II+ has the same model) | clips at the 560-dot visible raster and does not model the blanked dot | Sather specifies that the II can retain the last delayed dot depending on the first HBL byte's MSB. The edge query models retention when that MSB is set and the last visible byte has both its delay bit and trailing pixel set. The nine rows agree with the separate scanner model, not with a physical capture; the MSB polarity is inferred, and relift does not present the extra dot. | p. 8-25 (right side cutoff), p. 3-8 (Figure 3.2) |

The IIe edge dot is always cut off, so MAME's rendering of the 560 visible dots
is unchanged there and the IIe rows are plain matches. The `edge` mode of
`apple2video-ours-step` reports `a2_video_edge_dot` per line.

Sather's Table 8.6 and pp. 8-23–8-24 describe the stock 64K card's connection
from AN3 to FRCTXT'. `a2_an3_reaches_the_video_only_through_a_64k_card` tests
both graphics timings with no card, the 1K card and the 64K card, including
the effect of held RESET. This does not test a custom slot jumper.
