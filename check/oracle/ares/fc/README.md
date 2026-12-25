# Famicom, NES and Famicom Disk System oracle (fc-oracle)

`fc-oracle` is a headless build of the ares Famicom core that runs a
cartridge (or a Famicom Disk System disk with a user-supplied BIOS) for a
number of frames with scripted input and writes trace files: the executed
instructions, every frame's picture, per-frame RAM, nametable RAM, OAM,
palette and cartridge RAM hashes, the audio samples' hash, and optionally an
instruction-by-instruction log. The NES guest's exactness runs compare
relift's builds against it frame by frame.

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

The harness (`main.cpp`, `fc.cpp`, `oracle.hpp`, `platform.hpp`, `stubs/`,
`CMakeLists.txt`, `build.sh`, `make-rom.py`) is MIT. The disk image layout
in `fc.cpp` (gaps, block marks, CRC-16, 0x12000 bytes a side) follows ares's
FDS loader, which is ISC. The binary is a separate process that nothing in
relift links. No game data is here; ROMs and BIOS images are passed on the
command line.

## Build

    check/oracle/ares/fc/build.sh [cache dir] [build dir]

Needs curl, sha256sum, tar, patch, cmake (3.20 or newer), ninja, zlib and
clang (`CC`/`CXX` override it; `JOBS` sets parallelism, default 4). The
script downloads the GitHub archive of ares commit
`0b928930af4cc59ed99e942996f0d3c815379388`, checks its SHA-256, unpacks it to
`<cache>/src` (default cache `~/.cache/relift/fc-oracle`), applies
`patches/*.patch` in name order, builds the fc core with the harness, and
copies the binary to `<cache>/bin/fc-oracle`. It is the same archive as the
other ares oracles; an archive already in `<cache>` is reused.

The patches:

- `0001-fc-oracle-hooks.patch`: a hook struct (every hook null unless the
  harness sets one): CPU instruction (pc, before each instruction), interrupt
  (reset, NMI, IRQ, with the pc they interrupt), CPU write (after the write,
  so the board state is the new one), PPU frame (picture as palette indices)
  and per-line hooks, and a CPU cycle counter; PRG ROM offset, mapper
  register and bank state queries and PRG RAM and CHR RAM access on the
  NROM, SxROM (MMC1), UxROM, CNROM, AxROM and TxROM (MMC3) boards. CPU
  and PPU state is public in ares and needs no change.

## Running

    fc-oracle --rom FILE --id NAME --out DIR [--system fc|nes|nes-pal]
              [--board ARES_BOARD] [--fds-bios FILE] [--frames N]
              [--input SCRIPT] [--rand-from FRAME] [--seed N]
              [--rand-block N] [--raw-dump FROM:TO] [--shot N] [--quiet]

The image is iNES or NES 2.0 (a trainer is refused) or a `.fds` disk image
with or without the 16-byte `FDS\x1a` header. The iNES mapper is mapped to
the ares board as ares's own loader does, for mappers 0 (NROM), 1 (SxROM,
MMC1B2), 2 (UOROM), 3 (CNROM), 4 (TLROM, MMC3B, submapper 0) and 7 (AOROM);
`--board` names any other ares board (its exec rows then carry the `unk`
region, as its ROM offsets are not queried). RAM sizes follow the header (NES
2.0 fields, or 8 KiB of PRG RAM on mappers 1 and 4 and 8 KiB of CHR RAM
with no CHR ROM, as ares's loader does); all RAM starts as zeros. `--system`
is `fc` (NTSC-J Famicom), `nes` (NTSC-U) or `nes-pal`; `auto` picks `nes-pal`
for a NES 2.0 header with PAL timing, `nes` otherwise and `fc` for a disk.
There is no FDS BIOS in this repository and none is downloaded: a `.fds`
image needs `--fds-bios FILE`, an 8192-byte BIOS, and the run refuses with a
message without it. The disk in the drive is disk 1, side A. Controller 1 is
a gamepad; script buttons are `up down left right a b select start` and
`reset`. `default-input.txt` is the input script of the corpus runs, used with
`--rand-from 1000 --seed 1 --rand-block 6`. `ORACLE_ILOG=N` also writes the
first N instructions to `insn.tsv`.

`DIR/NAME/` gets:

| File | Content |
|---|---|
| `exec.tsv` | every executed instruction: pc, region (`rom`, `ram`, `sram`, `bios`, `fdsram`, `open`, `unk`), offset, first frame, count, first four bytes; one row more per further byte form of code in RAM, cartridge RAM or the open bus. `rom` offsets are file offsets (iNES header included), `ram` is the 2 KiB RAM (address & 0x7FF), `sram` the cartridge PRG RAM (address & 0x1FFF), `fdsram` the FDS 32 KiB RAM at 0x6000 (offset = address - 0x6000), `bios` the BIOS (address - 0xE000) |
| `ramcode.tsv` | the rows of `exec.tsv` that ran from RAM, with the pc of the last store into that byte |
| `frames.tsv` | per frame the CRC-32 of the picture ares delivered (RGBA, 283 columns, 240 lines), its size, and the number of pictures delivered (one: the run waits for the video thread). `shots/*.png` come from `--shot N` (every Nth frame and the last) |
| `frames_raw.tsv` | per frame the CRC-32 of the picture as the PPU drew it (the 9-bit palette indices ares colours, 16 bits a pixel, 283 by 240) at the end of the frame; `--raw-dump FROM:TO` writes those frames to `raw/fNNNNNN.bin` |
| `state.tsv` | per frame after the frame event: pc, s, a, x, y, p, FNV-32 hashes of RAM, nametable RAM, OAM, palette, cartridge CHR RAM and cartridge PRG RAM (0 if the board has none), PPU line and dot, CPU cycles since power on |
| `ramhash.tsv` | per frame the RAM hash at the first instruction boundary at or after the start of vertical blank (line 241) |
| `audio.tsv` | per frame the sample count and an FNV-64 hash of every audio sample (the APU's output after ares's filters) in call order |
| `input.tsv` | the button mask of each frame: bits 0-7 up, down, left, right, a, b, select, start; bit 8 reset |
| `irq.tsv`, `irq_summary.tsv` | reset, NMI and IRQ entries: frame, PPU line, cpu, kind, vector, interrupted pc |
| `mapper.tsv` | every write to a mapper register with the board's bank state after it |
| `insn.tsv` | with `ORACLE_ILOG`: `I` cycle, pc, a, x, y, s, p; `Q` interrupt entry; `W` write (cycle, address, value) |
| `meta.json` | run facts: ROM size and SHA-256, board, sizes, counts |

Every file is deterministic for a ROM, input script and seed: `meta.json`
holds no timings.

## Checking

`make-rom.py OUTDIR` writes four small test programs of relift's own (NROM,
UxROM, MMC1 and MMC3 with a scanline IRQ: they set the palette, fill the
nametable, read the pad, run code from RAM and switch banks every frame) and
a synthetic FDS BIOS and disk that only smoke-test the disk path. The images
are not committed.

    W=$(mktemp -d)
    python3 -I check/oracle/ares/fc/make-rom.py "$W/roms"
    fc-oracle --rom "$W/roms/uxrom.nes" --id a --out "$W/run1" --frames 600 --input check/oracle/ares/fc/default-input.txt --rand-from 300 --seed 1 --quiet
    fc-oracle --rom "$W/roms/uxrom.nes" --id a --out "$W/run2" --frames 600 --input check/oracle/ares/fc/default-input.txt --rand-from 300 --seed 1 --quiet
    (cd "$W/run1/a" && sha256sum *.tsv *.json) | diff - <(cd "$W/run2/a" && sha256sum *.tsv *.json)
