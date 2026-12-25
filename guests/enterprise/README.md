# guests/enterprise

The Enterprise 64/128 format crates. They read EXOS files and EXDOS disk images; the guest itself is not here yet.

| Crate | Folder | Does |
|---|---|---|
| `relift-enterprise-formats` | `formats` | EXOS module headers, the relocatable bit stream, FAT12 volumes |
| `relift-enterprise-tools` | `tools` | `relift-epfile`: `info` prints the result as text or JSON |

An EXOS file is a series of modules, each led by a 16-byte header: byte 0 is zero and byte 1 the type. A new applications program (type 5) is loaded at 0x0100 and started there; an absolute system extension (type 6) goes to 0xC00A; relocatable modules (types 2 and 7) carry a bit stream of absolute bytes, relocatable words and location counter items. EXDOS disks are FAT12 volumes; one without a boot sector is sized by its length and media byte.

```sh
cargo test -p relift-enterprise-formats -p relift-enterprise-tools
relift-epfile info game.com
relift-epfile info --json disk.img
```

Tests build their input with `synth`; no game data is used.
