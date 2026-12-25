# guests/nes

The NES, Famicom and Famicom Disk System format crates. They read cartridge and disk images and nothing else; the guest itself is not here yet.

| Crate | Folder | Does |
|---|---|---|
| `relift-nes-formats` | `formats` | iNES and NES 2.0 headers, UNIF chunks, FDS and QD disk sides with their files, and the iNES mapper table |
| `relift-nes-tools` | `tools` | `relift-nesrom`: `info` prints the result as text or JSON; `mappers` lists the mapper table |

The iNES reader gives the 12-bit mapper and submapper, PRG and CHR ROM sizes (including the NES 2.0 exponent form), PRG RAM, NVRAM, CHR RAM and CHR NVRAM sizes, battery, trainer, mirroring, console type, timing, miscellaneous ROMs and the default expansion device, and the file ranges of PRG and CHR. Archaic images with garbage in bytes 7 to 15 read as iNES with the low mapper nibble only. A header that declares more ROM than the file holds is refused. UNIF keeps the board name as text with the PRG and CHR chunks. FDS images (with or without the 16-byte header) and QD images (65,536-byte sides, CRCs skipped) list the files of every side with their data ranges; a malformed block is reported with its offset. Every mapper is marked `planned`: relift runs none yet.

```sh
cargo test -p relift-nes-formats -p relift-nes-tools
relift-nesrom info game.nes
relift-nesrom info --json disk.fds
relift-nesrom mappers
```

Tests build their input with `synth`; no game data is used.
