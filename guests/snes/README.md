# guests/snes

The SNES / Super Famicom format crates. They read `.sfc` and `.smc` cartridge images and nothing else; the guest itself is not here yet.

| Crate | Folder | Does |
|---|---|---|
| `relift-snes-formats` | `formats` | Copier header, internal header found by scoring the LoROM, HiROM and ExHiROM locations, extended header, chip and region, checksum over mirrored sizes, the power-on CPU address map of each board and its save RAM |
| `relift-snes-analyze` | `analyze` | Static 65C816 code discovery on `relift-discover`: units per mode from RESET and the interrupt vectors, jump tables, pushed returns, misses reported |
| `relift-snes-tools` | `tools` | `relift-snesrom`: `info` prints the result as text or JSON |

A 512-byte copier header is skipped. The internal header is read at ROM `$7FC0` (LoROM), `$FFC0` (HiROM) and `$40FFC0` (ExHiROM) where the image is large enough; each place is scored by its checksum and complement, its map mode, its sizes and region, and the first opcode at its reset vector, and the best one wins (a tie is reported as `ambiguous`; `--layout` overrides it). The checksum is the byte sum of the image mirrored up to a power of two, as the boards decode it.

The map (`Map::resolve`) turns a 24-bit CPU address into ROM, save RAM, work RAM, console registers, a chip's registers, SA-1 I-RAM and BW-RAM or a DSP-n port, for LoROM, HiROM, ExHiROM, SA-1, Super FX, S-DD1 and SPC7110 boards in their power-on state; boards with a memory controller change their upper banks at run time, which the runtime applies. The SPC7110 data ROM is read through the chip and is not in the map. Enhancement chip firmware is never part of an image and is not read here.

```sh
cargo test -p relift-snes-formats -p relift-snes-tools
relift-snesrom info game.sfc
relift-snesrom info --layout hirom --json game.smc
```

Tests build their input with `synth`; no game data is used.
