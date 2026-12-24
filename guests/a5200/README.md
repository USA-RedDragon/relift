# guests/a5200

The Atari 5200 format crates. They read `.a52` and `.bin` cartridge images and nothing else; the guest itself is not here yet.

| Crate | Folder | Does |
|---|---|---|
| `relift-a5200-formats` | `formats` | Size-based layout, the one- or two-chip judgement of a 16 KiB image, the 40 KiB bank-switched board, the BIOS size check |
| `relift-a5200-tools` | `tools` | `relift-a5200rom`: `info` prints the layout as text or JSON; `bios` checks a BIOS size |

The cartridge has no header; the layout follows from the size: 4 KiB at `$B000`, 8 KiB at `$A000`, 16 KiB, 32 KiB at `$4000`, and 40 KiB (two 4 KiB windows at `$4000` and `$5000` with four banks each). A 16 KiB image is one chip at `$8000` or two 8 KiB chips: the crate counts the `JSR`/`JMP` targets in each half of the window, reports that evidence, and says `ambiguous` when none decides. `--layout` overrides it. The 2 KiB BIOS is supplied by the user; only its size is checked.

```sh
cargo test -p relift-a5200-formats -p relift-a5200-tools
relift-a5200rom info game.a52
relift-a5200rom info --layout two-chip game.bin
relift-a5200rom bios 5200.rom
```

Tests build their input with `synth`; no game data is used.
