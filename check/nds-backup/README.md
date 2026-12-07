# NDS backup chip proof

A bare ARM9 homebrew (`a9.c`, built by `build.sh` with arm-none-eabi-gcc and
ndstool, `mk.py` fixes the header) that drives the card's AUXSPI port the way
libnds' `cardWriteEeprom`/`cardReadEeprom` do: probe, write a header and
patterns, read back, print through the nocash port (0x04FFFA10), hash the chip.
A second run on the saved file prints what the first wrote (`second run`).

- `EE`: 8 KiB EEPROM (two address bytes). `FL`: 256 KiB FLASH (sector/page
  commands). `ED`: EEPROM plus a page-wrap write and block protect.
- `run-melon.sh` runs melonDS (oracle) twice on a blank 0xFF save,
  `run-lifted.sh V` imports, builds and runs the lifted game twice
  (`--save FILE`: `relift run -- --save` does not reach the game).
- `expect/` holds the printed lines per run and the SHA-256 of each .sav.

Result: EE and FL match melonDS on both runs, output and .sav bytes. ED
differs on purpose: melonDS (checked in NDSCart/CartRetail.cpp) neither wraps
a page write inside its page nor honours the status register's block protect
bits; the runtime does both (2ac7bae75), as the chip does. The lifted ED
files are the expected ones.
