# guests/ticalc

The TI graphing calculator format crates: TI-83, 83 Plus, 84 Plus (Z80), 84 Plus CE (eZ80) and TI-89, 92 Plus, Voyage 200, 89 Titanium (68000). The guest itself is not here yet.

| Crate | Folder | Does |
|---|---|---|
| `relift-ticalc-formats` | `formats` | Z80-family variable files, groups and backups; 68k variable files with folders and per-variable checksums; TIFL flash files with Intel-hex pages; program kinds and load addresses; ROM dump model detection |
| `relift-ticalc-tools` | `tools` | `relift-ticalc`: `info` prints a file or ROM dump as text or JSON, `kinds` lists the file kinds and models |

- `**TI83**` and `**TI83F*` files hold entries with an 11- or 13-byte header, a data length copy and a sum-of-bytes checksum; type `0x13` is a three-section backup. `**TI82**`, `**TI85**` and `**TI86**` are recognised and reported as unsupported.
- Program variables (`0x05`, `0x06`) are classified: tokenised BASIC, Z80 assembly (`AsmPrgm`, `0xBB 0x6D`, run at `0x9D95`), the same as hex text, and eZ80 assembly (`0xEF 0x7B`, run at `0xD1A881`) with the code bytes.
- `**TI89**`, `**TI92P*`, `**TI92**` and `**V200**` files have a 16-byte entry table with folders (type `0x1F`), the `A5 5A` data signature and a checksum per variable; assembly variables (`0x21`) report their size word and `0xF3` tag.
- `**TIFL**` flash files may hold several headers (license, application, OS, certificate). Z80 data is Intel-hex with TI page records and is decoded into (page, offset, bytes); 68k data is raw. Signatures in the data are bytes only: nothing is verified or produced.
- ROM dumps are judged by size (256 KiB, 512 KiB, 1, 2, 4 MiB) and the first bytes; a 2 or 4 MiB image that more than one model fits is `ambiguous` and `--model` overrides the choice.
- A checksum mismatch is a flag in the parse result; `--strict` (and the `parse_strict` functions) turn it into an error.

```sh
cargo test -p relift-ticalc-formats -p relift-ticalc-tools
relift-ticalc info prog.8xp
relift-ticalc info --json app.8xk
relift-ticalc info --model ti84pce dump.rom
relift-ticalc kinds
```

Facts come from the TI Link Protocol Guide and WikiTI. Tests build their input with `synth`; no TI file, OS, boot code or certificate is used or shipped.
