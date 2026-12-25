# guests/c64

The Commodore 64 (with the 1541 drive) format crates. They read program, tape, disk and cartridge images and nothing else; the guest itself (6510, VIC-II, SID, CIAs, the drive, runtime) is not here yet. Plan: `.work/design/547-c64-plan.md`.

| Crate | Folder | Does |
|---|---|---|
| `relift-c64-formats` | `formats` | PRG (and the BASIC `SYS` stub), P00, T64, TAP v0-v2, D64 (35/40/42 tracks, error bytes, BAM, directory, chains, a writer), G64 and the 1541 GCR code, CRT (header, CHIP packets, hardware types), kind detection |
| `relift-c64-tools` | `tools` | `relift-c64img`: `info` prints an image as text or JSON; `kinds` lists the formats |

The layouts follow the public format descriptions (chapter 17 of the VICE manual), read for facts only; no emulator code is used. A D64 converts to a G64 the way the drive formats a disk, and the GCR decoder reads every sector back, which the tests check track by track.

```sh
cargo test -p relift-c64-formats -p relift-c64-tools
relift-c64img info disk.d64
relift-c64img info --json cart.crt
relift-c64img info --kind prg file.bin
relift-c64img kinds
```

Tests build their input with `synth`; no program, tape or disk of anyone else is used.
