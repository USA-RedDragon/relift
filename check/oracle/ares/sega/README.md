# Sega 8-bit, ColecoVision, MSX1, Mega Drive and 32X oracle (sega-oracle)

`sega-oracle` is a headless build of the ares Master System II, Game Gear,
SG-1000, ColecoVision, MSX (NTSC), Mega Drive and Mega 32X cores that runs a cartridge for a number of frames with
scripted input and writes trace files: the executed instructions, every
frame's picture, per-frame RAM, VRAM and CRAM hashes, and optionally an
instruction-by-instruction log. The Sega 8-bit guest's exactness runs
compare relift's builds against it frame by frame.

## Licenses

ares is ISC licensed. Its source is fetched at a pinned commit, never
vendored; `patches/` holds the changes relift's oracle needs, which are
ares-derived and ISC:

    Copyright (c) 2004-2025 ares team, Near et al

    Permission to use, copy, modify, and/or distribute this software for any
    purpose with or without fee is hereby granted, provided that the above
    copyright notice and this permission notice appear in all copies.

    THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
    WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
    MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
    ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
    WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
    ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
    OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.

The harness (`main.cpp`, `ms.cpp`, `sg.cpp`, `cv.cpp`, `msx.cpp`, `md.cpp`, `oracle.hpp`, `platform.hpp`, `tms.hpp`,
`stubs/`) is MIT. The binary is a separate process that nothing in relift
links. No game data is here; ROMs are passed on the command line.

## Build

    check/oracle/ares/sega/build.sh [cache dir] [build dir]

Needs curl, sha256sum, tar, patch, cmake (3.20 or newer), ninja, zlib and
clang (`CC`/`CXX` override it; `JOBS` sets parallelism, default 4). The
script downloads the GitHub archive of ares commit
`0b928930af4cc59ed99e942996f0d3c815379388`, checks its SHA-256, unpacks it to
`<cache>/src` (default cache `~/.cache/relift/sega-oracle`), applies
`patches/*.patch` in name order, builds the ms, sg, cv, msx and md cores with the harness,
runs a TMS9918A sprite-coincidence check, and copies the binary to
`<cache>/bin/sega-oracle`.

The patches:

- `0001-sega-oracle-hooks.patch`: a hook struct (every hook null unless
  the harness sets one): instruction, CPU boundary (before interrupt
  acceptance and again before the instruction), interrupt, memory write,
  port, VDP frame and drawn-line hooks; ROM offset queries on the Sega,
  Codemasters and Korean boards; and access to private CPU and VDP state.
- `0002-z80-halt-refresh.patch`: a halted Z80 runs NOPs of 4 T-states that
  increment R, as the chip does; stock ares waits 1 T-state per halted step
  and leaves R alone.

- `0003-coleco-msx-oracle-hooks.patch`: the same hooks on the cv and msx
  cores (CPU boundary, interrupt, port and memory write hooks, frame hook),
  ROM offset queries on the ColecoVision boards (`coleco`, `megacart`,
  `xin1`) and the MSX boards (`Linear`, `ASC8`, `ASC16`, `Konami`,
  `KonamiSCC`), and access to private CPU state.

- `0004-md-32x-oracle-hooks.patch`: instruction hooks on the 68000, the
  Mega Drive Z80 and both SH-2s, interrupt hooks on all of them, hooks on
  work RAM and Z80 RAM writes, cartridge ROM reads, bus request and reset
  writes and VDP DMA, ROM offset queries on the standard and 32X boards,
  and access to the Z80 state. It also initializes the standard board's
  save RAM and EEPROM state, which upstream leaves indeterminate.
- `0007-tms9918-transparent-sprite-collision.patch`: transparent sprites
  count for overlap without changing the displayed pixel, per the Texas
  Instruments TMS9918A/9928A/9929A manual, §2.3.2. The MSX C-BIOS reads this
  flag during startup, so the unpatched oracle differs in RAM even when
  the picture matches.

## Running

    sega-oracle --rom FILE --id NAME --out DIR [--system ms|gg|sg|cv|msx]
                [--mapper sega|codemasters|korea] [--bios [FILE]] [--frames N]
                [--input SCRIPT] [--rand-from FRAME] [--seed N]
                [--rand-block N] [--raw-dump FROM:TO] [--shot N] [--quiet]

`--mapper` takes the mapper relift's formats crate chose (`relift-smsrom
info --json`; its `none` is `sega`). `--bios` runs the image as the Master
System BIOS with no cartridge. `default-input.txt` is the input script of
the corpus runs, used with `--rand-from 1000 --seed 1 --rand-block 6`.
`ORACLE_ILOG=N` also writes the first N instructions to `insn.tsv`.

`DIR/NAME/` gets:

| File | Content |
|---|---|
| `exec.tsv` | every executed instruction: pc, region (`rom`, `ram`, `sram`, `open`), file or RAM offset, first frame, count, first four bytes; one row more per further byte form of code in RAM, cartridge RAM or the open bus |
| `frames_raw.tsv` | per frame the CRC-32 of the picture as the VDP drew it (palette indices, 16 bits a pixel; lines not drawn are 0) |
| `state.tsv` | per frame after the frame event: registers, RAM, VRAM and CRAM hashes, V and H counters |
| `ramhash.tsv` | per frame the work RAM hash at the first instruction boundary at or after the start of line 240 (192 on the SG-1000), at the CPU T-state relift's runtime maps that line to; relift's `--ram-log` samples the same instant |
| `input.tsv` | the button mask of each frame (relift's `--input` reads it) |
| `insn.tsv` | with `ORACLE_ILOG`: `I` T-state, pc and registers per instruction, `Q` interrupt acceptance, `O`/`N` port writes and reads |
| `mapper.tsv`, `irq.tsv`, `irq_summary.tsv`, `ramcode.tsv`, `meta.json` | bank register writes, interrupts, writers of RAM code, run facts |

Fetches from the open bus (the memory control port has unmapped the memory
there) read 0xFF, the bus pull-up of the Master System II and Game Gear.
A run of DD or FD prefixes followed by DD, FD or ED is one instruction in
ares and one 4 T-state instruction per prefix on the chip, so each prefix
byte gets its own `exec.tsv` row.

## Reference

At relift 695496f6 with this oracle, all 1,269 cartridges of a local
collection (12 SG-1000, 717 Master System including 13 BIOS images run with
`--bios`, 540 Game Gear) matched relift's dev-path builds on every frame of
3,000: picture, VRAM, CRAM and `ramhash.tsv`; the SG-1000 instruction logs
matched for 300 frames. This is a local check, not CI: it needs the ROMs and
runs for hours.

## ColecoVision and MSX1

    sega-oracle --system cv  --bios BIOS.bin [--rom CART] --id NAME --out DIR [--mapper coleco|megacart|xin1]
    sega-oracle --system msx --bios MAIN.rom [--rom CART] --id NAME --out DIR [--mapper linear|ascii8|ascii16|konami|konami-scc]

`--bios FILE` is required for both: an 8192-byte ColecoVision BIOS, or an
MSX main ROM of at most 32 KiB (a logo or sub ROM is not loaded; C-BIOS MSX1
runs without it). `--rom` is optional, so a run without a cartridge shows
the BIOS's own no-cartridge screen. The default ColecoVision board is
`coleco`, or `megacart` above 32 KiB. The default MSX board is `linear`
up to 32 KiB, `konami` above; other boards (`ascii16r`, `linear-page2`,
`mirrored`) are also accepted. The ColecoVision ROM is one 32 KiB window at
0x8000; MSX cartridges sit in slot 1. The files are those of the Sega runs;
what differs:

- `exec.tsv` regions: `rom` (cartridge file offset), `bios` (BIOS offset),
  `ram` (0x6000 on ColecoVision, the whole 64 KiB on MSX, offset = address
  on MSX), `open` (nothing drives the bus; reads 0xFF), `unk` (a mapper
  register window or expansion RAM). ColecoVision RAM is 1 KiB mirrored
  through 0x6000-0x7FFF, so its `ram` offset is address & 0x3FF.
- `ramhash.tsv` and `state.tsv` hash the 1 KiB (ColecoVision) or 64 KiB
  (MSX) RAM; `ramhash.tsv` is taken at the first instruction boundary at or
  after the start of line 192, with the same CPU T-state mapping as the SG-1000
  (CPU 3579545 Hz). The state hash column of the VDP holds the register
  state (mode, enables, table addresses) and, on MSX, the slot selection.
- `frames_raw.tsv`: the 256x192 picture as TMS9918A palette indices.
- `input.tsv`: ColecoVision, a 64-bit hex mask per frame: bits 0-5 are port 1
  up, down, left, right, fire (left button), fire2 (right button), bits 8-13
  port 2, bits 16-27 the port 1 keypad 1-9, `*`, 0, `#`, bits 28-39 port 2.
  MSX: a 16-bit mask of port 1 (bits 0-5) and port 2 (bits 8-13), then the
  keys held that frame (`k:a`, `k:return`, `k:space`, ...; the names of the
  Japanese layout rows, such as `k:left`, `k:f1`, `k:kp5`), or `-`.
- Input script names: `up down left right fire fire2` (`a` and `b` also
  press fire and fire2), `p2.` before any of them for port 2, ColecoVision
  keypad `k0`..`k9 kstar kpound` (`p2.k1`), `reset`, MSX keys `k:NAME`.
  `--rand-from` presses random directions and fires on port 1.
- `mapper.tsv`: ColecoVision `megacart` and `xin1` bank switches (reads of
  0xFFC0-0xFFFF) and MSX mapper register writes, with the bank state.
- `meta.json` lists the BIOS file name and SHA-256.
- `insn.tsv` with `ORACLE_ILOG` has the same columns as on the Sega side.

A run without a cartridge on the MSX writes `[unimplemented]` lines to
standard error for ports 0xAA and 0xAB, which C-BIOS uses; ares ignores them.

### Checked

With ColecoJam (MIT, built from source) and C-BIOS 0.29a MSX1: both BIOSes
boot without a cartridge to their own screens; a 55AA-header ColecoVision
cartridge and an AB-header MSX cartridge run; two runs of each are
byte-identical in every trace file; the Sega, Game Gear and SG-1000 traces
of a synthetic ROM match the pre-0003 binary file for file.

## Mega Drive and 32X

    sega-oracle --system md  --rom FILE --id NAME --out DIR [--frames N] [--input SCRIPT] [--shot N]
    sega-oracle --system 32x --rom FILE --fw DIR --id NAME --out DIR [...]

`--system` is detected from a `SEGA 32X` or `SEGA` header at 0x100 (or a
`.32x`, `.md`, `.gen`, `.smd` name). The region is chosen from the header
as ares' loader does (NTSC-U when allowed, then NTSC-J, then PAL). There is
no TMSS or boot ROM and no save RAM or EEPROM; a header that declares save
RAM gets a warning. Controller 1 is a three button pad; script buttons are
`up down left right a b c start`. `default-input-md.txt` is the input
script of the corpus runs, used with `--rand-from 1000 --seed 1
--rand-block 6`.

The 32X needs the user's own firmware images in `--fw DIR` (`vector.rom`,
`sh2.boot.mrom`, `sh2.boot.srom`); relift neither ships nor downloads them.
The 32X core builds and runs, but it has only been smoke-tested with
synthetic firmware and a header-patched Mega Drive ROM: no real 32X
software has run yet, so treat its traces as unverified.

The Mega Drive writes `frames.tsv`, `irq.tsv`, `irq_summary.tsv`,
`exec.tsv`, `ramcode.tsv` and `meta.json` as above, and none of
`frames_raw.tsv`, `state.tsv`, `ramhash.tsv`, `input.tsv`, `mapper.tsv`.
What differs:

| File | Content |
|---|---|
| `exec.tsv`, `ramcode.tsv` | the first column names the processor: `m68k`, `z80` (the sound Z80), and on the 32X `sh2m`, `sh2s`. Regions: `rom` (cartridge file offset; for the Z80 through its bank register), `ram` (68000 work RAM, offset = address & 0xFFFF), `z80ram` (8 KiB), `sdram` (32X, 256 KiB), `bios` (SH-2 boot ROM), `sram` (cartridge RAM or open bus), `unk` |
| `frames.tsv` | per frame the CRC-32 of the ares screen buffer, its width and height, and the number of pictures delivered (one, as the run waits for the video thread). `shots/*.png` are scaled to 320 columns |
| `audio.tsv` | per frame the sample count and an FNV-64 hash of every output sample of every audio stream (YM2612 and SN76489 mix, 32X PWM) in call order |
| `irq.tsv` | accepted interrupts: `m68k` `vblank`, `hblank`, `external`; `z80` `irq`, `nmi`; SH-2 interrupts; with the VDP line, the vector and the pc |
| `z80load.tsv` | every byte the 68000 wrote into Z80 RAM: frame, 68000 pc, Z80 address, value |
| `z80rel.tsv`, `z80ram_at_release/` | at each bus release and reset release, the hash of the Z80's 8 KiB of RAM and a dump for every distinct content (the first 2000 events and every change are listed) |
| `vdp.tsv` | with `--vdp-log`: every VDP port access, one row each: `r` or `w`, the VDP's master clock, the port (address bits 0-4), the value; `d` for a 68000-to-VDP DMA source read (clock, 68000 address, word), `a` for an interrupt acknowledge (clock, level); and per frame `f`, the clock, the CRC-32 of the active picture as little-endian words (backdrop << 11, mode << 9, CRAM colour; 0 for interlaced frames), width, height. With `--raw-dump FROM:TO` the active words of those frames go to `raw/vdpNNNNNN.bin`. `runtime/guests/genesis/tests/tool/vdp_replay.c` replays it into relift's VDP (`--dump N FILE` writes relift's words of frame N) |
| `ym.tsv`, `ym.pcm` | with `--ym-log` (patch 0006): every YM2612 port write as `samples port value` (the samples the chip had made), `samples r` for a restart, and every sample the chip made as little-endian int16 left, right. `check/oracle/ares/ym2612-compare.py --log DIR` replays them into relift's YM2612 |
| `dma.tsv` | every VDP DMA: frame, line, type (`load`, `fill`, `copy`), source, ROM offset of the source (`-1` if none), destination kind (`vram`, `cram`, `vsram`), destination address, length in words, increment |
| `meta.json` | adds the counts of these files |

`m68k-step` (built by `build-step.sh`) runs one instruction of ares' 68000
per SingleStepTests/680x0 test and reports the final registers, RAM,
prefetch, bus transactions and cycle count; `--check` compares them with
the file.

### Checked

With four MIT-licensed homebrew ROMs (none in the repository): two runs of
1,500 frames with the corpus input script are byte-identical in every trace
file, apart from the timings in `meta.json`. About 70 frames a second on
one core. The 32X path ran 600 frames twice, byte-identical, with synthetic
firmware; both SH-2s fetched from their boot ROMs.

## VDP replay

`--vdp-log` (Mega Drive) writes `vdp.tsv`: every VDP port access at the VDP's
master clock, the 68000-to-VDP DMA source reads, the interrupt acknowledges
and the CRC of each frame's active picture (patch 0005).
`runtime/guests/genesis/tests/tool/vdp_replay.c` (`make -C runtime
BUILD=... <BUILD>/genesis_vdp_replay`) replays the log into relift's VDP and
compares every port read, every DMA source address and every frame CRC.
`md-vdp-roms.py OUTDIR` writes four small test programs of relift's own that
drive the VDP (DMA, fill, copy, H32/H40, V30 PAL, shadow/highlight, window,
per-line and column scroll, H interrupts, display blanking). The ROMs and logs
are not committed:

```sh
python3 -I check/oracle/ares/sega/md-vdp-roms.py "$W/roms"
sega-oracle --rom "$W/roms/vdp-a.md" --id a --out "$W/runs" --system md --frames 600 --vdp-log --quiet
"$BUILD/genesis_vdp_replay" "$W/runs/a/vdp.tsv"     # add --pal for vdp-d.md
```
