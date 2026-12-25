# guests/amiga

The Commodore Amiga (OCS, ECS and AGA machines, A500 to A1200) and the Amiga CD32. The import formats exist so far: there is no discovery, guest, runtime or `relift import` wiring yet.

| Crate | Folder | Does |
|---|---|---|
| `relift-amiga-formats` | `formats` | ADF floppies (double and high density, 80 to 83 cylinders), the UAE extended ADF (both variants, AmigaDOS and raw MFM tracks), Amiga trackdisk MFM encode and decode at any bit offset, the bootblock and its checksum, the Old and Fast File Systems (international and directory cache flavours, hard and soft links, the bitmap), AmigaDOS hunk load files with their relocations, hard disk images with the Rigid Disk Block or a bare partition, and Kickstart ROM identification |
| `relift-amiga-tools` | `tools` | `relift-amiga`: `info` prints what an input is as text or JSON; `files` and `cat` read a volume; `hunks` lists a load file's hunks, also from a path on a disk image |

```sh
cargo build --release -p relift-amiga-tools
cargo test -p relift-amiga-formats -p relift-amiga-tools
relift-amiga info --json disk.adf
relift-amiga files work.hdf --partition 1
relift-amiga hunks disk.adf:c/program
```

relift never ships a Kickstart ROM. A ROM dump a player supplies is identified (size, slot, version, checksum, whether it is AROS) and imported like a game file; an encrypted ROM file is refused with a message, never decrypted. DMS-packed disks and CD images are recognised but read elsewhere (DMS later in this crate, discs by the shared disc reader). Overlaid and object hunk files and the long-name filesystems (`DOS6`, `DOS7`) are refused cleanly. Tests build their input with `synth`; no game or ROM data is used.

Sources: the ADF FAQ (Laurent Clevy), the AmigaDOS Technical Reference Manual (hunks and filesystem), the Amiga ROM Kernel Reference Manual (trackdisk MFM layout, Rigid Disk Block) and the UAE extended ADF description.
