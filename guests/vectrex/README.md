# guests/vectrex

The Vectrex crates read cartridge images, check a user-supplied system ROM, and lift 6809 code for native and WASI targets. The CLI imports `.vec` images.

| Crate | Folder | Does |
|---|---|---|
| `relift-vectrex-formats` | `formats` | The header the executive reads (copyright, music pointer, title lines), the code start, plain and 64 KiB PB6-banked images, the system ROM's size and vectors |
| `relift-vectrex-analyze` | `analyze` | Discovery over the lifted 6809 IR: constant values of registers, RAM and the PB6 bank from each bank's `code_start` and, with a system ROM, its vectors; calls, returns, SWI, jump tables, code copied to RAM, the RAM vectors; calls into `0xE000` with no ROM are recorded as external (a named stop at run time: the user's system ROM is lifted when supplied, never emulated); a miss is reported, never interpreted |
| `relift-vectrex` | `guest` | The 6809 frontend under the console's map and the lifted units: one per bank, one for code run from RAM, one for the system ROM, one for the interrupt entries, with the entry points |
| `relift-vectrex-tools` | `tools` | `relift-vecrom`: `info` prints a cartridge as text or JSON; `rom` checks a system ROM |

A cartridge is a plain dump of the bytes at 0x0000. Its header starts with the copyright string `g GCE` and the year, ended by 0x80, then a big-endian pointer to the title music, then title lines (height, width, relative Y and X, text ended by 0x80) and a 0 byte; the code starts right after. Images up to 32 KiB map at 0x0000-0x7FFF; a 64 KiB image is two 32 KiB banks that the VIA's PB6 line switches.

relift never ships the system ROM. To lift one with the cartridge, set `bios` under `[game]` in `relift.toml` to your own 8 KiB image. `relift-vecrom rom` checks its shape and vectors. With no system ROM, execution starts at the cartridge entry and stops with a diagnostic if it transfers to a system ROM address.

```sh
relift import /path/to/game.vec
relift build
relift run
relift build --target wasm32-wasip1
relift serve-web
```

Vector style defaults to Glow; set `video.vectrex_style` to `sharp`, `glow`, or `phosphor` to change it.

```sh
cargo test -p relift-vectrex-formats -p relift-vectrex-tools
relift-vecrom info game.vec
relift-vecrom info --json game.bin
relift-vecrom rom system.bin
```

Tests build their input with `synth`; no game data is used.
