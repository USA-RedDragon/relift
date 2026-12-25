# guests/pcfx

The PC-FX format crates. They read disc images and the boot record; the guest itself is not here yet.

| Crate | Folder | Does |
|---|---|---|
| `relift-pcfx-formats` | `formats` | BIN/CUE, cooked ISO and raw BIN readers, the track table and TOC, the boot record and the boot program |
| `relift-pcfx-tools` | `tools` | `relift-pcfxdisc`: `info` prints the tracks and boot record as text or JSON; `program` writes the boot program |

The boot track is the first data track whose sector at `INDEX 01` starts with `PC-FX:Hu_CD-ROM` (often track 2, after an audio track). Its next sector is the record the firmware loads from: the program's first sector and length, the RAM address it is loaded at and the entry address. The record is checked against the 2 MiB of RAM and the track's length. CHD is not read.

```sh
cargo test -p relift-pcfx-formats -p relift-pcfx-tools
relift-pcfxdisc info game.cue
relift-pcfxdisc program game.cue boot.bin
```

Tests build their input with `synth`; no game data is used.
