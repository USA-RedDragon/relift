# Atari ST / STE

Inputs are read (boot sector, FAT12, GEMDOS programs, TOS and cartridge headers; ST, MSA and STX images through the shared disk image crate), 68000 code is discovered statically, and the runtime has the machine's devices (MMU, GLUE timing, MFP, ACIAs with an IKBD protocol emulation, YM2149, DMA and WD1772) with unit tests; there is no Shifter video, guest crate or lifted boot yet, so nothing runs.
