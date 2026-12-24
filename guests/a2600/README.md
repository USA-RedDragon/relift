# guests/a2600

The Atari 2600 format crates. They read `.a26` and `.bin` cartridge images and nothing else; the guest itself (CPU, TIA, runtime) is not here yet.

| Crate | Folder | Does |
|---|---|---|
| `relift-a2600-formats` | `formats` | Bankswitch scheme detection from the image size and static hotspot evidence, Superchip RAM, an override and an ambiguity report |
| `relift-a2600-tools` | `tools` | `relift-a2600rom`: `info` prints the result as text or JSON; `schemes` lists the names |

The cartridge has no header. The scheme comes from the size and from the code bytes: reads and writes of the hotspot addresses, the Superchip RAM write port, the stores of a 3F or 3E cartridge, jumps into both pages of an FE image. Names: 2k, 4k, f8, f6, f4, fa, fe, e0, e7, f0, ef, 3f, 3e, ua, cv, dpc (detect only), 0840, x07, sb, ar. The result gives the scheme, bank count and RAM size, whether another scheme fits as well (`ambiguous`), the alternatives and the reasons; `--scheme` overrides it. Detection is written from the public bankswitching documentation, never from an emulator's source.

```sh
cargo test -p relift-a2600-formats -p relift-a2600-tools
relift-a2600rom info game.a26
relift-a2600rom info --json game.bin
relift-a2600rom info --scheme f6 game.bin
relift-a2600rom schemes
```

Tests build their input with `synth`; no game data is used.
