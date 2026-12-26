# guests/x68k

The Sharp X68000 format crates. They read the plain, decrypted media of the machine and nothing else; the guest itself (CPU wiring, devices, runtime) is not here yet.

| Crate | Folder | Does |
|---|---|---|
| `relift-x68k-formats` | `formats` | Floppy images (raw XDF/HDM/2HD and the other raw sizes, DIM, D88) behind one sector view, hard disks (HDF, HDS with the `X68K` partition table), the Human68k file system read only, HU `.X` executables with relocation, `.R` images, ROM roles by size and the boot record entry |
| `relift-x68k-tools` | `tools` | `relift-x68k`: `info` describes an image as text or JSON, `ls` lists a directory, `cat` writes a file, `x` prints the header and relocation count of a `.X` |

Floppies: a raw 2HD image is 77 cylinders of 2 heads and 8 sectors of 1024 bytes; DIM has a 256-byte header (type byte, per-track present flags, `DIFC HEADER` at 0xAB); D88 has a 0x2B0-byte header and a 16-byte header per sector. All three give the same view: `read(cyl, head, sector_id)`, the geometry and a linear logical-sector view. Hard disks: HDS has an `X68SCSI1` header and a partition table at 0x800 (name, status and start record, record count; records are 1024 bytes). Human68k: FAT12 and FAT16, the big-endian BPB at 0x12 and the plain little-endian one at 0x0B, the default 2HD layout when no BPB reads, 32-byte entries with the 18+3 names; names stay raw Shift-JIS bytes and are shown as `\xNN` escapes. `.X` files: 64-byte HU header, delta relocation stream (a word of 1 announces a 32-bit distance); bad streams are refused. `.Z` is not supported.

The IPL (128 KiB), CGROM (768 KiB) and SCSI (8 KiB) ROMs are identified by size only; none is embedded or shipped. The boot record is the first 1024 bytes of the boot device, loaded by the IPL at 0x2000.

```sh
cargo test -p relift-x68k-formats -p relift-x68k-tools
relift-x68k info disk.xdf
relift-x68k info --json disk.hds
relift-x68k ls disk.dim SUB
relift-x68k cat disk.d88 SUB/FILE.TXT > file.txt
relift-x68k x program.x
```

Sources are facts only: MAME's `dim_dsk.cpp` and `d88_dsk.cpp` (BSD-3-Clause), Fuman68k (MIT) and `scsitools` (MIT). Tests build their input with `synth`; no game data is used.
