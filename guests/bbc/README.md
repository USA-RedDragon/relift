# guests/bbc

The BBC Micro (Model B, B+, Master 128) format crates. They read disc, tape and sideways ROM images and nothing else; the guest itself is not here yet.

| Crate | Folder | Does |
|---|---|---|
| `relift-bbc-formats` | `formats` | SSD and DSD disc images with the Acorn DFS catalogue and Watford DFS's second catalogue, UEF tape images (plain or gzip) and the cassette filing system files in them, sideways ROM headers |
| `relift-bbc-tools` | `tools` | `relift-bbcimg`: `info` prints an image as text or JSON, `cat` lists its files, `extract` writes one out |

A disc's kind comes from `--kind` or the extension; without either, an image longer than one 80-track side is a DSD, and a shorter one that also reads as a DSD is marked `ambiguous`. A tape's files are the cassette filing system blocks in its 0x0100 and 8-bit 0x0104 data chunks, each block's CRCs checked. A sideways ROM must carry its `(C)` string where byte 7 points, as the MOS requires.

Acorn's MOS, BASIC and filing system ROMs are never shipped: the user imports them like a game file.

```sh
cargo test -p relift-bbc-formats -p relift-bbc-tools
relift-bbcimg info game.ssd
relift-bbcimg info --json tape.uef
relift-bbcimg cat game.dsd
relift-bbcimg extract game.ssd '$.!BOOT' boot.txt
```

Tests build their input with `synth`; no game data or Acorn ROM is used.
