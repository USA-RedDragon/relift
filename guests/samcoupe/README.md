# guests/samcoupe

The SAM Coupé format crates. They read MGT, IMG and SAD disk images, the SAMDOS, MasterDOS and BDOS directory, file chains and SBT bootable files; the guest itself is not here yet.

| Crate | Folder | Does |
|---|---|---|
| `relift-samcoupe-formats` | `formats` | Disk image layouts, the directory, file headers and chains, the boot signature, SBT files |
| `relift-samcoupe-tools` | `tools` | `relift-samfile`: `info` prints the result as text or JSON |

An MGT image holds 80 tracks on 2 sides, 10 sectors of 512 bytes, with the sides interleaved; IMG and SAD put all of side 0 first, and SAD adds a 22-byte header with its geometry. The directory fills the first four tracks with 256-byte entries. A file's sectors carry 510 data bytes and a link to the next sector; its data starts with a 9-byte header. The ROM boots a disk whose track 4 sector 1 has `BOOT` at byte 256.

```sh
cargo test -p relift-samcoupe-formats -p relift-samcoupe-tools
relift-samfile info disk.mgt
relift-samfile info --json demo.sbt
```

Tests build their input with `synth`; no game data is used.
