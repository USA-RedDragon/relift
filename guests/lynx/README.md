# guests/lynx

The Atari Lynx format crates. They read `.lnx`, headerless `.lyx` and BLL (`.o`, `.com`) images and nothing else; the guest itself is not here yet.

| Crate | Folder | Does |
|---|---|---|
| `relift-lynx-formats` | `formats` | The 64-byte `.lnx` header, headerless images, BLL programs, the location of the loader block |
| `relift-lynx-tools` | `tools` | `relift-lynxrom`: `info` prints the result as text or JSON |

The `.lnx` header gives the bank sizes, version, name, manufacturer, rotation and EEPROM type. A headerless image is sized by its power-of-two bank. A BLL program has a load address and a length.

The first block of a commercial cartridge holds the encrypted loader that the console's boot ROM decrypts. relift only locates and reports that block. It never decrypts it and implements none of that cryptography.

```sh
cargo test -p relift-lynx-formats -p relift-lynx-tools
relift-lynxrom info game.lnx
relift-lynxrom info --json demo.o
```

Tests build their input with `synth`; no game data is used.
