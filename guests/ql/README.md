# guests/ql

The Sinclair QL format crates. They read microdrive, floppy, ROM and job images and nothing else; the guest itself is not here yet.

| Crate | Folder | Does |
|---|---|---|
| `relift-ql-formats` | `formats` | QLay microdrive images (sector, block and data checksums, the map, the directory, files), QDOS level-2 floppies (`QL5A`, `QL5B`: the group map and the logical-to-physical sector translation), the 64-byte QDOS file header with its `XTcc` trailer and ZIP extra field ($FB4A), job headers, ROM headers with their SuperBASIC procedure and function tables, system ROM vectors |
| `relift-ql-tools` | `tools` | `relift-qlimg`: `info` prints an image as text or JSON, `files` lists a medium's files, `extract` writes one out (a job with an `XTcc` trailer for its data space), `build` makes a formatted microdrive or floppy from host files |

An image's kind comes from `--kind` or the extension (`.mdv`, `.img`, `.dsk`, `.flp`); without either, a 174,930-byte image is a microdrive, a `QL5A`/`QL5B` id a floppy, `$4AFB0001` a ROM and `$4AFB` at byte 6 a job. A microdrive's files come from its map sector; a sector whose block or data checksum fails is left out, and a map entry naming it is an error.

Sinclair's QDOS ROMs and the IPC's 8049 ROM are never shipped: the user imports a system ROM like a game file. Minerva is GPL-2.0, so it is not bundled either.

```sh
cargo test -p relift-ql-formats -p relift-ql-tools
relift-qlimg info game.mdv
relift-qlimg info --json disk.img
relift-qlimg files game.mdv
relift-qlimg extract game.mdv boot boot.bas
relift-qlimg build --medium mdv --name DEMO demo.mdv boot prog
```

Tests build their input with `synth`; no game data or Sinclair ROM is used.
