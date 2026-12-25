# guests/3do

The 3DO guest's disc and executable readers. Bytes only; no BIOS, ROM or game data is shipped, and tests build synthetic images.

| Crate | Folder | Does |
|---|---|---|
| `relift-3do-formats` | `formats` | The Opera file system (volume label, directories with several blocks and copies, files by path) over 2048-byte and raw 2352-byte Mode 1 images; the AIF executable header and its entry address |
| `relift-3do-tools` | `tools` | `relift-3dodisc`: label and tree, `--json`, `extract`, `aif` |

```sh
cargo build --release -p relift-3do-tools
cargo test -p relift-3do-formats -p relift-3do-tools
relift-3dodisc disc.iso
relift-3dodisc --json disc.iso
relift-3dodisc extract disc.iso dir/file out.bin
relift-3dodisc aif program
```

## Rules

- Opera: all integers are big-endian. Block 0 is the label (record type 1, five `0x5A` bytes, block size 2048). Directory entries are read from their first copy (avatar).
- Raw images: sector prefix `00 FF*10 00`, mode byte 1, 2048 data bytes at offset 16. Other modes are an error.
- AIF: 128-byte header. Byte order is chosen from word 4 (the exit `SWI`, `0xEFxxxxxx`), big-endian first. A header word at index `k` that is a `BL` targets `image_base + 4k + 8 + 4 * sign_extend(imm24)`, so the entry address is `image_base + 0x14 + 4 * offset` for the entry `BL` in word 3. Sizes count from the file start; bytes after them are returned as an uninterpreted trailer. The 3DO binary header chunk is not decoded.

## Reuse

No crate or project under a compatible license reads the Opera file system or AIF headers (searched crates.io for 3do, opera filesystem, aif and GitHub topics; `opticaldiscs` is MIT but reads ISO 9660 and CHD only). The readers are our own, written from public documentation.
