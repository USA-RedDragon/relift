# guests/intv

The Intellivision crates: the cartridge formats (with the ECS and Intellivoice flags), code discovery and the guest that lifts the code discovery found into units for the C emitter. The runtime machine (STIC, PSG, controllers) is not here yet, so nothing runs.

| Crate | Folder | Does |
|---|---|---|
| `relift-intv-formats` | `formats` | BIN with or without a CFG, Intellicart and CC3 `.ROM`, LUIGI, read into one memory map (LUIGI's model: mapping, permissions and Mattel page flipping tables) with the ECS, Intellivoice, Intellivision II, JLP and LTO mapper flags |
| `relift-intv-tools` | `tools` | `relift-intvrom`: `info` prints the result as text or JSON |
| `relift-intv-analyze` | `analyze` | discovery over the lifted CP1610 IR: header start and after-title code, ISR vector writes, `JSR R5` inline arguments, page flips and Intellicart banks; misses are reported |
| `relift-intv` | `guest` | the discovered instructions (system ROM when given, cartridge pages and banks) lifted as one code unit with every instruction a dispatch entry, and the interrupt and reset entries as another |

A BIN has no header: its CFG (found beside it by name, or `--cfg`) places it. Without one relift uses the common 16K-word layout (`$5000`, `$D000`, `$F000`) and says so. `.ROM` and LUIGI checksums are checked (Intellicart CRC-16; DOWCRC and CRC32/4). Encrypted LUIGI files are refused: relift reads decrypted images only. Written from the Intellicart manual, the LUIGI V1.0 specification and the ROM metadata tag draft, never from an emulator's source.

```sh
cargo test -p relift-intv-formats -p relift-intv-tools -p relift-intv-analyze -p relift-intv
relift-intvrom info game.bin            # uses game.cfg if present
relift-intvrom info --json game.rom
relift-intvrom info game.luigi
```

Code a program copies to RAM and runs there is not lifted: a transfer into RAM is a discovery miss and the runtime stops with a report. It waits for relift's CPU-neutral RAM-code support; there is no interpreter or JIT fallback.

Tests build their input with `synth` or assemble it; no game data is used.
