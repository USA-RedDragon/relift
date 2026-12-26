# Commodore 64

The image formats are read (`formats`, `tools`), code is discovered over the PLA's banked space under the 6510 (`analyze`: KERNAL, BASIC, character ROM as data, a PRG in RAM, a type 0 cartridge; seeds are the RESET, NMI and IRQ vectors, a BASIC SYS target or load address, CBM80 autostart, the KERNAL jump table and RAM vectors stored as constants; stores to `$00` and `$01` set the mode; misses are reported, never run) and lifted into one unit per source plus the interrupt entries (`guest`), but there is no stage or run loop yet, so nothing runs end to end.
