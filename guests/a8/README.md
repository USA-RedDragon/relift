# guests/a8

The Atari 8-bit computer (400, 800, XL, XE, XEGS) format crates. They read disk, tape, program and cartridge images and nothing else; the guest itself (6502C, ANTIC, GTIA, POKEY, PIA, the OS entry points, runtime) is not here yet. Plan: `.work/design/564-atari8-plan.md`.

| Crate | Folder | Does |
|---|---|---|
| `relift-a8-formats` | `formats` | ATR (header, 128/256/512-byte sectors, packed or padded boot sectors, densities, boot header) and XFD; DOS 2.0/2.5 VTOC, directory and file chains; ATX (track records, sector lists with FDC status and angular position, weak and extended chunks, duplicate sectors); XEX segments with RUNAD and INITAD; CAS chunks, SIO records with checksums and the boot file; CAR header, checksum and the numbered type table; raw ROM size guess; kind detection |
| `relift-a8-tools` | `tools` | `relift-a8img`: `info` prints an image as text or JSON; `kinds` lists the formats |

The layouts follow public format descriptions (the SIO2PC ATR notes, the A8CAS CAS page, the VAPI/ATX notes, the Atari800 project's cartridge type list), read for facts only; no emulator code is used. A raw ROM has no header: 8 KiB and 16 KiB images are taken as the standard cartridges and marked ambiguous, and `--cart-type` overrides the guess.

```sh
cargo test -p relift-a8-formats -p relift-a8-tools
relift-a8img info disk.atr
relift-a8img info --json program.xex
relift-a8img info --cart-type 15 cart.rom
relift-a8img kinds
```

Tests build their input with `synth`; no program, tape, disk or cartridge of anyone else is used.

## AltirraOS and Altirra BASIC

The guest's default OS ROM is AltirraOS, Avery Lee's replacement for Atari's OS, with Altirra BASIC as the default BASIC; neither holds a byte of Atari's firmware. relift has no high-level OS: the OS ROM, AltirraOS built here or the user's own Atari OS ROM imported like a game file, is lifted ahead of time with the program, like any other code.

The sources are vendored, not fetched: `tools/altirraos` holds `Kernel/source/main.xasm`, `ATBasic/source/atbasic.s` and the 57 files they include, at their paths under `src/` of the Altirra 4.40 source archive (`https://www.virtualdub.org/downloads/Altirra-4.40-src.7z`, SHA-256 `77ff8057e92c17127cc1f5b70084f11ac13d56d6c896d2439b52574deec961ca`), byte for byte with their CRLF line ends, listed with digests in `SHA256SUMS`. This follows the C-BIOS and ColecoJam BIOS beside the MSX guest: a permissive replacement firmware lives in the tree with its `NOTICE`, pinned in the runtime notice collection, so a build needs no network and the license screen can show it. Each of these files carries the FSF all-permissive notice and its own copyright line; the two font images and the generated drive bitmap carry none and are covered by the files that include them (`NOTICE` says which). The rest of Altirra is GPL-2 and is not in relift; the upstream makefiles were read only for the MADS command lines.

`relift-a8img check-os` checks every vendored file against its digest and the notice and refuses an unlisted file. `relift-a8img build-os` assembles three images with MADS, using the upstream makefiles' flags, and checks their sizes:

| Image | Size | Loads at |
|---|---|---|
| `altirraos-xl.rom` | 16384 | `$C000` (XL/XE/XEGS) |
| `altirraos-800.rom` | 10240 | `$D800` (400/800) |
| `atbasic.rom` | 8192 | `$A000` |

They go to `$XDG_CACHE_HOME/relift/a8/altirraos-4.40` (or `--out`) and are never committed; the command prints each path and SHA-256. MADS is found from `--mads`, then `RELIFT_MADS`, then `mads` on `PATH`; relift never installs it. Without it `build-os` exits 1 with a message naming MADS and these three ways to point at it.

```sh
relift-a8img check-os
RELIFT_MADS=/path/to/mads relift-a8img build-os --json
RELIFT_MADS=/path/to/mads cargo test -p relift-a8-tools --test altirraos -- --ignored
```

The image test needs MADS and is marked ignored, so a run without MADS reports it as ignored, not passed. With MADS 2.1.9 it checks each image's size and SHA-256:

| Image | SHA-256 (MADS 2.1.9) |
|---|---|
| `altirraos-xl.rom` | `b037d8741ee489f7cf92486e2d483b565323abad6c01b25b7ca0cfb97abe07fc` |
| `altirraos-800.rom` | `0c8cf40f8101a5330d0618993f1d17c9b937fad4f6a58450ad6f378919fa3eb2` |
| `atbasic.rom` | `19fd64377895eb5d4414319855322dd3f860c21fdc1df9adc0e98ab72c540913` |
