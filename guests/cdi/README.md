# guests/cdi

The CD-i guest's disc and module readers. Bytes only; no BIOS, ROM or game data is shipped, and tests build synthetic images.

| Crate | Folder | Does |
|---|---|---|
| `relift-cdi-formats` | `formats` | Green Book sectors (raw 2352, stripped 2336, cooked 2048), the disc label, the path table, directory records and files by path; OS-9/68K modules with header parity and 24-bit CRC checks |
| `relift-cdi-tools` | `tools` | `relift-cdidisc`: label, path table and tree, `--json`, `--verify`, `extract`, `modules` |

```sh
cargo build --release -p relift-cdi-tools
cargo test -p relift-cdi-formats -p relift-cdi-tools
relift-cdidisc disc.bin
relift-cdidisc --json --verify disc.bin
relift-cdidisc extract disc.bin cdi/file out.bin
relift-cdidisc modules file
```

## Rules

- Sectors: a raw image is recognised by the sync pattern and mode byte 2; 2336 and 2048 images by their length, and by the disc label at block 16 when the length fits both. Form 2 sectors give 2324 bytes through `Image::sector`; file reads count every sector as 2048 bytes, as the Green Book says.
- Label: records from block 16 up to the terminator (type 255); the first of type 1 or 2 is read. Fields the Green Book gives only as text (character set, dates, application use) are kept as raw bytes.
- Path table: big-endian, breadth first, the root's parent is 1. Directory records are read from the directory's first block; the first two records are the directory and its parent.
- Extraction: fixed interleave reads each run of file sectors and skips the following gap (Philips [Green Book, May 1994](https://www.icdia.co.uk/docs/cdi_may94_r2.pdf), III-21, III-23 and III-31). Raw and stripped sectors are checked against the directory record's file number; cooked sectors have no subheader to check. Extraction returns logical file bytes, not a real-time audio/video channel or raw sector payload. CD-DA tracks, references to other discs and invalid interleave fields return errors.
- Modules: header fields by type, parity is the complement of the exclusive-or of the first 23 header words, the CRC is the OS-9 24-bit CRC (polynomial `0x800063`, initial value `0xFFFFFF`) over the module without its last three bytes, stored complemented. Both checks are reported, not enforced. Modules follow each other; after the last, the rest is a trailer.
- Not confirmed against a real disc (none is held): that the Green Book's offsets are the ones discs use for the dates and the application use area; the tables say so under `partial` in `docs/coverage/cdi/notes.tsv`.

## Reuse

`cdrom-xa` (MIT OR Apache-2.0, no dependencies, default features off) gives sector framing, subheaders, BCD addresses, error detection checks and the sector builders the synthetic tests use. `crc` (MIT OR Apache-2.0) computes the OS-9 CRC with a custom 24-bit algorithm. No crate or project under a compatible license reads the CD-i disc label, path table or OS-9 modules (searched crates.io and GitHub); those readers are our own, written from the Green Book and the OS-9 manuals.
