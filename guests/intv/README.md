# guests/intv

The Intellivision format crates (with the ECS and Intellivoice flags). They read cartridge images and nothing else; the guest itself (CP1610, STIC, PSG, runtime) is not here yet.

| Crate | Folder | Does |
|---|---|---|
| `relift-intv-formats` | `formats` | BIN with or without a CFG, Intellicart and CC3 `.ROM`, LUIGI, read into one memory map (LUIGI's model: mapping, permissions and Mattel page flipping tables) with the ECS, Intellivoice, Intellivision II, JLP and LTO mapper flags |
| `relift-intv-tools` | `tools` | `relift-intvrom`: `info` prints the result as text or JSON |

A BIN has no header: its CFG (found beside it by name, or `--cfg`) places it. Without one relift uses the common 16K-word layout (`$5000`, `$D000`, `$F000`) and says so. `.ROM` and LUIGI checksums are checked (Intellicart CRC-16; DOWCRC and CRC32/4). Encrypted LUIGI files are refused: relift reads decrypted images only. Written from the Intellicart manual, the LUIGI V1.0 specification and the ROM metadata tag draft, never from an emulator's source.

```sh
cargo test -p relift-intv-formats -p relift-intv-tools
relift-intvrom info game.bin            # uses game.cfg if present
relift-intvrom info --json game.rom
relift-intvrom info game.luigi
```

Tests build their input with `synth`; no game data is used.
