# guests/c64

The Commodore 64 (with the 1541 drive). The format crates read program, tape, disk and cartridge images; the analyze and guest crates find the code of an image set over the PLA's banked space and lift it into units for the runtime's C64 layer. There is no stage or run loop yet, so nothing runs end to end. Plan: `.work/design/547-c64-plan.md`.

| Crate | Folder | Does |
|---|---|---|
| `relift-c64-formats` | `formats` | PRG (and the BASIC `SYS` stub), P00, T64, TAP v0-v2, D64 (35/40/42 tracks, error bytes, BAM, directory, chains, a writer), G64 and the 1541 GCR code, CRT (header, CHIP packets, hardware types), kind detection |
| `relift-c64-tools` | `tools` | `relift-c64img`: `info` prints an image as text or JSON; `kinds` lists the formats |
| `relift-c64-analyze` | `analyze` | discovery over RAM, BASIC, KERNAL, ROML and ROMH under the mode the 6510 port's stores set; seeds, RAM vectors and misses are described in the crate docs |
| `relift-c64` | `guest` | the 6510 frontend under the console's map, one lifted unit per source and one for the interrupt entries, and the `program.c` tables (`rl_c64_guest_units`, `rl_c64_guest_banked_units`) |

A banked unit's functions become `rl_c64_code` entries (source, offset from the source's base, function); RAM code and the entry blocks are ordinary registered units. Sources are the runtime's `rl_c64_source` numbers. The character ROM is data, never code.

The layouts follow the public format descriptions (chapter 17 of the VICE manual), read for facts only; no emulator code is used. A D64 converts to a G64 the way the drive formats a disk, and the GCR decoder reads every sector back, which the tests check track by track.

```sh
cargo test -p relift-c64-formats -p relift-c64-tools -p relift-c64-analyze -p relift-c64
relift-c64img info disk.d64
relift-c64img info --json cart.crt
relift-c64img info --kind prg file.bin
relift-c64img kinds
```

Tests build their input with `synth` and hand-assembled bytes; no program, tape, disk or ROM of anyone else is used.
