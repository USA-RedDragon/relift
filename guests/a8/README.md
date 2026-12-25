# guests/a8

The Atari 8-bit computer (400, 800, XL, XE, XEGS) format crates. They read disk, tape, program and cartridge images and nothing else; the guest itself (6502C, ANTIC, GTIA, POKEY, PIA, the OS entry points, runtime) is not here yet. Plan: `.work/design/564-atari8-plan.md`.

| Crate | Folder | Does |
|---|---|---|
| `relift-a8-formats` | `formats` | ATR (header, 128/256/512-byte sectors, packed or padded boot sectors, densities, boot header) and XFD; DOS 2.0/2.5 VTOC, directory and file chains; ATX (track records, sector lists with FDC status and angular position, weak and extended chunks, duplicate sectors); XEX segments with RUNAD and INITAD; CAS chunks, SIO records with checksums and the boot file; CAR header, checksum and the numbered type table; raw ROM size guess; kind detection |
| `relift-a8-tools` | `tools` | `relift-a8img`: `info` prints an image as text or JSON; `kinds` lists the formats |

The layouts follow public format descriptions (the SIO2PC ATR notes, the A8CAS CAS page, the VAPI/ATX notes, the Atari800 project's cartridge type list), read for facts only; no emulator code is used. A raw ROM has no header: 8 KiB and 16 KiB images are taken as the standard cartridges and marked ambiguous, and `--cart-type` overrides the guess.

```sh
cargo test -p relift-a8-formats -p relift-a8-tools
relift-a8img info disk.atr
relift-a8img info --json program.xex
relift-a8img info --cart-type 15 cart.rom
relift-a8img kinds
```

Tests build their input with `synth`; no program, tape, disk or cartridge of anyone else is used.
