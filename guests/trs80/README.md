# guests/trs80

The TRS-80 (Model I, III and 4) format crates. They read DOS `/CMD` load modules, `.cas` cassette images and JV1, JV3 and DMK disk images and nothing else; the guest itself is not here yet.

| Crate | Folder | Does |
|---|---|---|
| `relift-trs80-formats` | `formats` | CMD records and a merged memory image, CAS tapes at 500 and 1500 baud, JV1, JV3 and DMK sectors with CRC checks, a machine guess |
| `relift-trs80-tools` | `tools` | `relift-trsfile`: `info` prints the result as text or JSON |

A CMD file gives its load blocks, transfer address, module name and copyright text. A CAS file gives its speed, its kind (SYSTEM, BASIC, source, Level I or data), its SYSTEM blocks with their checksums and its entry address; tapes whose bits are not aligned to the file's bytes are read too. A disk image gives every sector by track, side and sector with its density, data address mark and CRC state. The machine guess comes from the tape speed, the density of track 0 and the load addresses.

Not read: HFE, IMD, TD0 and hard disk images, and DMK real-disk specification files (they name a host drive, not track data). Level I tapes are read best effort.

```sh
cargo test -p relift-trs80-formats -p relift-trs80-tools
relift-trsfile info program.cmd
relift-trsfile info --json disk.dsk
```

Tests build their input with `synth`; no program or disk data is used.
