# guests/a7800

The Atari 7800 format crates. They read `.a78` and headerless cartridge images and nothing else; the guest itself is not here yet.

| Crate | Folder | Does |
|---|---|---|
| `relift-a7800-formats` | `formats` | The 128-byte `.a78` header (versions 1 to 4), headerless images, the mapper and bank layout |
| `relift-a7800-tools` | `tools` | `relift-a7800rom`: `info` prints the result as text or JSON; `mappers` lists the names |

The header gives the title, ROM size, mapper (the cart-type bits, and the version 4 mapper byte), POKEY and YM2151 flags, RAM, controllers, TV type and save device. A headerless image gets its mapper from its size (linear below 64 KiB, Absolute at 64 KiB, SuperGame above, with Activision and Souper as alternatives) and is marked `ambiguous` where several fit. `--mapper` overrides it. A header that declares more ROM than the file holds is refused.

```sh
cargo test -p relift-a7800-formats -p relift-a7800-tools
relift-a7800rom info game.a78
relift-a7800rom info --json game.bin
relift-a7800rom info --mapper activision game.bin
relift-a7800rom mappers
```

Tests build their input with `synth`; no game data is used.
