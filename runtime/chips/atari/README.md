# Atari custom chips

ANTIC, CTIA/GTIA and POKEY, shared by the Atari 400/800, XL, XE and XEGS computers (`runtime/guests/a8`), the 5200 and the 7800 cartridges that carry a POKEY. Each chip catches up to the cycle of every access, so the machine calls it with the bus cycle of the CPU access and nothing runs ahead.

| File | Chip |
|---|---|
| `antic.h`, `antic.c` | ANTIC: display list, playfield and player/missile DMA, CPU halts, WSYNC, VCOUNT, DLI and VBI |
| `gtia.h`, `gtia.c` | CTIA/GTIA: players, missiles, priority, collisions, GTIA modes, triggers, CONSOL, palette |
| `pokey.h`, `pokey.c` | POKEY: four channels and timers, noise generators, keyboard scan, pots, serial port, IRQs |
| `audio.h`, `audio.c` | POKEY samples resampled to 16-bit stereo for the runtime's audio output |

## Sources (facts only)

- Altirra Hardware Reference Manual, Avery Lee, 2026-01-02 edition (a document; timing facts such as timer periods, the 15 kHz and 64 kHz clock offsets after initialization mode, keyboard scan states and pot scan counts).
- Atari Home Computer Hardware Manual, De Re Atari, the Atari OS User's Manual.

Altirra, Atari800 and MAME are GPL: relift uses them only as documents or as unmodified oracle binaries, never as code.
