# guests/atarist

The Atari ST and STE format crates. They read inputs and nothing else; the guest itself (devices, discovery, runtime) is not here yet.

| Crate | Folder | Does |
|---|---|---|
| `relift-atarist-formats` | `formats` | The boot sector and its executable check; a read-only FAT12 view over any sector source, laid out by the parameter block as TOS reads it; GEMDOS executables and their relocation; TOS ROM and cartridge headers |
| `relift-atarist-tools` | `tools` | `relift-atarist`: `info` (text or JSON), `files`, `extract` |

A FAT12 volume is a floppy's sectors in order with its boot sector first, which is what a plain `.st` image is. Floppy image containers (`.msa`, `.stx` and the rest) are read by the shared disk image crate, which hands the FAT view its sectors. relift never ships a TOS ROM: the reader only checks the header of one the user imports. The structures are written from the public Atari documentation; MAME's BSD-3-Clause Atari ST driver was used to cross-check layouts, and no emulator code is copied.

```sh
cargo test -p relift-atarist-formats -p relift-atarist-tools
relift-atarist info disk.st
relift-atarist info --json game.prg
relift-atarist files disk.st
relift-atarist extract disk.st AUTO/START.PRG --out start.prg
```

Tests build their input with `synth`; no software images are used.
