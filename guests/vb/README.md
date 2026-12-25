# guests/vb

The Virtual Boy crates: the cartridge format, discovery, the guest that lifts a cartridge and the stage of the `relift` command.

| Crate | Folder | Does |
|---|---|---|
| `relift-vb-formats` | `formats` | ROM size and mirroring in the 16 MiB window, the header before the vector table (Shift-JIS title, maker, game code, version), the vector slots |
| `relift-vb-tools` | `tools` | `relift-vbrom`: `info` prints the result as text or JSON |
| `relift-vb-analyze` | `analyze` | discovery from the vectors over the lifted V810 IR |
| `relift-vb` | `guest` | the V810 (NVC) frontend, the lifted units and the program file |
| `relift-vb-stage` | `stage` | `relift import`, `build` and `run` of a `.vb` image behind the stage toolkit |

A cartridge image is the ROM the console maps at `0x07000000`; a size below 16 MiB repeats through the window, so the image's last bytes are what the CPU reads at the top of the address space. The header sits `0x220` bytes from the end, right before the vector table at `0xFFFFFE00`; the reset vector is the slot at `0xFFFFFFF0`.

```sh
cargo test -p relift-vb-formats -p relift-vb-tools
relift-vbrom info game.vb
relift-vbrom info --json game.vb
relift import game.vb && relift build && relift run -- --headless --frames 60
```

The program runs headless only (`--headless --frames N`), since the VIP draws nothing yet; a build for Android or iOS is refused.

Tests build their input with `synth`; no game data is used.
