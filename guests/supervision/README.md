# Watara Supervision

The Supervision guest: the cartridge image reader (`formats`), its info tool (`tools`) and, in `runtime/guests/supervision`, the machine layer. Its coverage is in `docs/coverage/supervision`; the parts not yet settled by an oracle are the partial rows of `notes.tsv`.

## Oracle

The machine layer was compared with an unmodified MAME 0.289 (official source tarball, sha256 0929cc749afabcef892900e10dd90bd8b05f94a7dde8f367ac6a5d2082589f84) built with only its Supervision driver and used as a black box: synthetic cartridges, its Lua API for the screen, write taps and CPU state, and `-wavwrite` for the sound. The register writes MAME logged, with their clocks, were replayed into the machine layer and the picture and sound compared.

- Picture (`sv_video.sv` of `tests/oracle_test.c`): 0 of 25600 pixels differ once the four grey levels are mapped (relift FF/AA/55/00, MAME E0/B9/54/12).
- Sound: square periods, duty polarity, length and the noise rate differ; the numbers are in `notes.tsv`.
- LCD DMA: MAME shows no CPU stall; relift stalls one clock per byte.
- Frame NMI: relift 65536 clocks, MAME 65572 to 65575 (its 61 Hz frame).

## CPU: 65SC02

Synthetic cartridges run on the oracle (MAME 0.289's Supervision CPU) show a CMOS 6502 without the Rockwell bit instructions and without WDC WAI and STP, the cpus/mos6502 `Variant::Sc02` set:

- INC A (0x1A) gives 0x42 from 0x41 and STZ (0x9C) stores 0: CMOS instructions are there.
- Decimal 0x99 + 1 pushes flags 0x3F (Z set, N clear): CMOS decimal flags, not NMOS.
- RMB2 (0x27) and SMB0 (0x87) leave the zero page byte 0x54 as it was and write nothing; 0x87 and 0x8F, 0x0F, 0x1F each run as a one-byte NOP followed by their next byte as an opcode.
- WAI (0xCB) with the NMI on does not wait (the next store comes 5 clocks later, the NMI 65536 clocks later), and STP (0xDB) does not stop: both are one-byte NOPs.
