# guests/zx

The ZX Spectrum and Amstrad CPC format crates. One guest holds all seven machines (`zx48 zx128 zxp2 zxp3 cpc464 cpc664 cpc6128`) because they share the Z80, the AY-3-891x, the TZX/CDT tape stream, the CPCEMU disk images and the uPD765A controller. The guest itself (CPU wiring, ULA, gate array, runtime) is not here yet.

| Crate | Folder | Does |
|---|---|---|
| `relift-zx-formats` | `formats` | Machine table, TAP and TZX/CDT pulse expansion, `.z80` and Spectrum and CPC `.sna` snapshots in one neutral state, DSK/EDSK disks with AMSDOS and +3DOS headers, ROM identification by hash, detection from content |
| `relift-zx-tools` | `tools` | `relift-zxfile`: `info` prints the kind, machine and details of a file as text or JSON |

The container framing of TAP, TZX, `.z80`, Spectrum `.sna` and DSK comes from the `format198x` crates (MIT OR Apache-2.0). The pulse expansion of tape blocks, the neutral state, the directory and header reading of disks and the CPC `.sna` reader are written here. ROMs are never shipped: a ROM you supply is identified by size and SHA-256 against a table of hashes.

```sh
cargo test -p relift-zx-formats -p relift-zx-tools
relift-zxfile info game.tap
relift-zxfile info --json game.z80
relift-zxfile info disk.dsk
```

Tests build their input with `synth`; no game or ROM data is used.
