# PSP guest

See STATE.md for what exists.

## Library choices

| Need | Choice | License |
| --- | --- | --- |
| Generic ELF32 headers, program and section headers (read-only) | `object` 0.40.0 (`elf`, `read_core`, `std`) | MIT OR Apache-2.0 |
| ISO 9660 | Own small reader in `formats/src/iso.rs` (both-endian directory records, same layout logic as the PS1 disc reader in `relift/src/ps1/disc.rs`); no ISO crate fitted a seekable-reader plus extracted-tree API | MIT (this repository) |
| PSP module info, export and import stub tables, relocation sections `0x700000A0` and program header `0x700000A1`, PBP, SFO, `~PSP`/`~SCE` detection | Hand-written from public facts: pspsdk headers (BSD), PSP developer wiki, prxtool (AFL-2.0, facts only) | n/a |

No emulator source was read; PPSSPP (GPL) was never consulted.
