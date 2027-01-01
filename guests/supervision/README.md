# Watara Supervision

The Supervision guest: the cartridge image reader (`formats`), its info tool (`tools`) and, in `runtime/guests/supervision`, the machine layer. Its coverage is in `docs/coverage/supervision`; the parts not yet settled by an oracle are the partial rows of `notes.tsv`.

## Sources

The machine layer is relift's own code from two public reverse engineering sources, used for facts only (no text or tables copied):

- Kevin Horton's notes, Supervision_Tech.txt V4.00 (2011), preserved under the Unlicense at github.com/GrenderG/supervision_reveng_notes.
- [Osman Celimli's notes, EQU_WATARA.asm](http://tailchao.com/Wataroo/EQU_WATARA.asm) (sha256 0e40720a441051ee48042fd7538bd67818d97fbd1e60a6c59ff104d94baefb3d; no licence header, so facts only). They are hardware-derived and win where the two sources or MAME differ: the LCD DMA's directions and speed, the timer on the free running prescaler, the 0x2026 blank and next-frame enable, the field fetch with its quirk line, the link port registers, the separate IRQ masks, the length counters, the noise divisors and output, and the audio DMA halt.
- [Celimli's Wataroo release history](http://tailchao.com/Wataroo/index.php?Extend#Archive), version 0.7.1.1, explicitly says the CPU stays halted on the sixth, LCD-owned clock as well. The DMA section of EQU_WATARA documents IRQ and NMI deferral but does not pin the six-cycle group to the trigger write or LCD fetch edge. `sv_cpu_lcd_dma_defers_irq_and_nmi_with_display_on` tests the stall and both deferred entries, not the physical phase.
- The LCD Controller section of EQU_WATARA and the VRAM Timing section of Horton's notes describe the two bitplanes forming four tone codes. `sv_vram_to_pixels_four_greys` checks both planes, the reconstructed codes and the separate host palette. The Audio Overview section of EQU_WATARA describes the per-side digital sum clamped at 15. `sv_mix_adds_and_clips_at_15` checks side routing and exact values below and above clipping, before the host PCM scale. Neither the host RGB palette nor the host PCM gain is a measurement of the console's analog response.

## What the screen shows

Some programs erase a strip of scenery and draw it again while the LCD is scanning. A real unit shows the wipe, softened by its slow panel. The following is a presentation choice for modern displays, not a hardware accuracy correction.

The window and browser take both tone bits from the later of the two fetches so that a changing byte cannot produce a third tone. During a repeated broad CPU clear, they can keep the old tone of a recently restored byte until a nonzero redraw or a 64 ms timeout. Zeroes in the same erase are not redraws. The hold is not a blur or an extra queued picture. A moving edge inside a detected wipe can linger briefly.

On the first clear there is no redraw history yet. If the CPU erases a broad area of ink spanning the panel width and passes over at least a visible row's worth of the same addresses twice, the display keeps those cells together. This avoids showing a gap where a partly drawn byte meets the old picture. The later scan takes over when the program has redrawn as many distinct nonempty cells as it erased, a picture passes without progress, or 64 ms have elapsed since the clear started. A single pass can still flash.

Blanking, LCD DMA, scroll or size changes, a blank picture and broad scene cuts discard the history. The machine still reads the original VRAM and scans the two fields separately. Raw pictures and their hashes still use the two original bits.

## Screen colors

Picture → Screen colors switches live between Original (`picture.monochrome_palette=original`, the default) and Black and white (`grayscale`). Only the presentation changes. The original colors, light to dark, are estimates: `#93C29A`, `#83B08F`, `#5E8677`, `#456967`.

We estimated the endpoints from the lightest and darkest tenths of a screen area in four photos of hinged units, using the gray casing as a rough neutral reference. The middle two colors are 20.2% and 67.5% of the way between the endpoints in encoded RGB, from the relative luma of the [published scan](tools/probes/README.md#lcdgreys). These are not calibrated measurements. The TV-Link palette is separate.

Photos: [QuickShot](https://preview.redd.it/a-working-watara-quickshot-supervision-v0-nmesu5y8xpdd1.jpg?width=1080&crop=smart&auto=webp&s=7620d3e0efd95912f99524efea0c45152f85e817), [Obsolete Worlds](https://www.obsoleteworlds.com/uploads/1/4/9/0/14906210/published/screen-shot-2020-02-18-at-7-44-44-pm.png?1582048465), [QuickShot at an angle](https://preview.redd.it/watara-supervision-haul-arrived-this-week-v0-679u4l96u20h1.jpg?width=640&crop=smart&auto=webp&s=5350d47b2dfeba160c4e9a0139bda834f84b01fa), [Watara on a repair mat](https://i.redd.it/obscure-console-repair-v0-0curwos7fpea1.jpg?width=3072&format=pjpg&auto=webp&s=ec0f9f2cb1fe1eb7bd59e8a77ee8144eeb52147e).

## Oracle

The machine layer was compared with an unmodified MAME 0.289 (official source tarball, sha256 0929cc749afabcef892900e10dd90bd8b05f94a7dde8f367ac6a5d2082589f84) built with only its Supervision driver and used as a black box: synthetic cartridges, its Lua API for the screen, write taps and CPU state, and `-wavwrite` for the sound. The register writes MAME logged, with their clocks, were replayed into the machine layer and the picture and sound compared.

- Picture (`sv_video.sv` of `tests/oracle_test.c`): 0 of 25600 pixels differ once the four grey levels are mapped (relift Black and white FF/AA/55/00, MAME E0/B9/54/12).
- Sound: MAME differs from Celimli's notes, which relift follows: square period (MAME 1297 Hz for divider 99, the notes 1250), duty polarity, length (2 frames give 18 cycles at 434 Hz in MAME, 21 in relift, 29 before the notes), noise rate (MAME 345 rising edges per second at frequency 10, relift 95, 40 before).
- LCD DMA: MAME shows no CPU stall; relift stalls per the notes (1 clock per byte with the display off, 6 per 5 bytes on).
- Frame NMI: relift 65536 clocks per the notes, MAME 65572 to 65575 (its 61 Hz frame).

## CPU: 65SC02

Synthetic cartridges run on the oracle (MAME 0.289's Supervision CPU) show a CMOS 6502 without the Rockwell bit instructions and without WDC WAI and STP, the cpus/mos6502 `Variant::Sc02` set:

- INC A (0x1A) gives 0x42 from 0x41 and STZ (0x9C) stores 0: CMOS instructions are there.
- Decimal 0x99 + 1 pushes flags 0x3F (Z set, N clear): CMOS decimal flags, not NMOS.
- RMB2 (0x27) and SMB0 (0x87) leave the zero page byte 0x54 as it was and write nothing; 0x87 and 0x8F, 0x0F, 0x1F each run as a one-byte NOP followed by their next byte as an opcode.
- WAI (0xCB) with the NMI on does not wait (the next store comes 5 clocks later, the NMI 65536 clocks later), and STP (0xDB) does not stop: both are one-byte NOPs.
