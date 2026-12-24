# guests/jaguar

The Atari Jaguar format crates. They read cartridge ROMs, executables and raw binaries and nothing else; the guest itself is not here yet.

| Crate | Folder | Does |
|---|---|---|
| `relift-jaguar-formats` | `formats` | `.j64`/`.rom` cartridges, DRI ABS (`$601A`, `$601B`), COFF, raw binaries with a load address |
| `relift-jaguar-tools` | `tools` | `relift-jagrom`: `info` prints the result as text or JSON |

A cartridge ROM maps at `$800000` and is entered at `$802000`; the header area marker is looked for at `$400`. ABS and COFF are read from their headers (text, data, bss and section addresses, entry). The COFF reader is our own: the Jaguar toolchains write a big-endian COFF with magic `$0150`, which is not the layout the `object` crate reads, so no existing crate takes it. The boot ROM is supplied by the user and never read.

```sh
cargo test -p relift-jaguar-formats -p relift-jaguar-tools
relift-jagrom info game.j64
relift-jagrom info --json demo.abs
relift-jagrom info --load 0x4000 blob.bin
```

Tests build their input with `synth`; no game data is used.
