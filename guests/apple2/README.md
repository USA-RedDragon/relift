# guests/apple2

The Apple II format crates. They read disk and ROM images and nothing else; the guest itself is not here yet.

| Crate | Folder | Does |
|---|---|---|
| `relift-apple2-formats` | `formats` | `.dsk`, `.do`, `.po`, `.d13`, `.nib`, WOZ 1 and 2 and 2IMG readers into one bit-level track model; sector order detection; 6-and-2 and 5-and-3 nibblizing and denibblizing; DOS 3.3 and ProDOS catalogs; ROM size and reset vector checks |
| `relift-apple2-tools` | `tools` | `relift-apple2disk`: `info`, `catalog`, `tracks` and `rom` print text or JSON |

A 16-sector `.dsk` is probed in both orders: a DOS 3.3 VTOC at track 17 and its catalog chain against a ProDOS volume directory header in block 2. The evidence is listed, and `ambiguous` says when it does not decide; `--order dos|prodos` overrides it. Sector images are nibblized to tracks of about 51,000 bits with volume 254, so the Disk II reads every format the same way. ROM files are classified by size and reset vector only; they are supplied by the user and nothing of them is embedded.

```sh
cargo test -p relift-apple2-formats -p relift-apple2-tools
relift-apple2disk info disk.dsk
relift-apple2disk catalog --json disk.po
relift-apple2disk tracks disk.woz
relift-apple2disk rom main.rom
```

Tests build their input with `synth`; no disk or ROM data is used.
