# guests/genesis

The Sega Genesis / Mega Drive. The cartridge format and static code discovery exist so far: there is no guest, runtime or `relift import` wiring.

| Crate | Folder | Does |
|---|---|---|
| `relift-genesis-formats` | `formats` | Raw (`.bin`, `.md`, `.gen`) and interleaved (`.smd`) images, the `$100-$1FF` header with its checksum, system detection (Genesis or 32X), the SRAM and EEPROM descriptor, the region field in both styles, a static mapper guess |
| `relift-genesis-analyze` | `analyze` | 68000 code discovery from the vectors over abstract values of the lifted IR (jump and call tables, pushed returns, code pointers in RAM, object fields and RAM records, callbacks in registers and on the stack, halt stops), the Z80 driver images recovered by running the 68000 writers, and Z80 discovery over each image with its self-modified variants |
| `relift-genesis-tools` | `tools` | `relift-mdrom`: `info` prints all of the above as text or JSON; `functions` runs the discovery |

```sh
cargo build --release -p relift-genesis-tools
cargo test -p relift-genesis-formats -p relift-genesis-analyze -p relift-genesis-tools
relift-mdrom info rom.bin
relift-mdrom info --json rom.smd
relift-mdrom functions --json --images z80/ rom.bin
```

An image is taken for `.smd` when its size is 512 bytes plus whole 16 KiB blocks and the copier marker, a `SEGA` text that appears only after de-interleaving, or the extension says so. The system is 32X when the system type field names it or the `MARS` entry text is at `$3C0`. The mapper guess is the SSF2 bank mapper for `SEGA SSF` or a ROM over 4 MiB, SRAM at `$200000` behind the `$A130F1` toggle when the header places SRAM there, else plain. With several regions listed the Americas win over Japan, Japan over Europe. Tests build their input with `synth`; no game data is used.

Sources: the plutiedev ROM header, SRAM and cartridge banking pages, and the Sega Retro header page.
