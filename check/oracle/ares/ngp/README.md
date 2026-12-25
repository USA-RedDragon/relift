# Neo Geo Pocket frame and audio oracle (ngp-oracle)

`ngp-oracle` is a headless build of the ares Neo Geo Pocket and Neo Geo
Pocket Color core that runs a cartridge for a number of frames under a
scripted input and writes per-frame picture, work RAM and audio hashes.
`parity.py` builds each cartridge with relift, runs both, and reports where
they first differ. It is a local check, not CI: the cartridges it is run on
are not redistributable.

## Licenses

ares is ISC licensed. Its source is fetched at a pinned commit, never
vendored; `patches/` holds the hooks the oracle needs, which are ares-derived
and ISC:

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

The harness (`main.cpp`, `parity.py`, `CMakeLists.txt`, `build.sh`) is MIT.
The binary is a separate process that nothing in relift links. No game data
and no BIOS image is here.

## No SNK BIOS: relift's BIOS in C on ares

ares cannot start a Neo Geo Pocket without the SNK BIOS: `CPU::power` reads
the reset vector from the BIOS image, and the cartridge chip selects stay
disabled until the BIOS programs them. ares has no HLE path. relift never
uses or ships the BIOS, so the oracle departs from a stock ares run:

- the BIOS image is 64 KiB holding only relift's two tables: the system call
  table at 0xFFFE00 (call n at 0xFF1000 + 16n) and the interrupt vector table
  at 0xFFFF00 (vector k at 0xFF2000 + 16k);
- after power the harness writes relift's boot state
  (`runtime/guests/ngp/run/bios.c`, `rl_ngp_bios_boot`): system work at
  0x6F80, user vectors at 0x6FB8, the I/O and K2GE registers, the
  compatibility palette, XSP 0x6C00, IFF 7, the clock, the INT4 line high,
  CS0 at 0x200000 and CS1 at 0x800000, and PC at the header's entry;
- a hook before every instruction runs relift's system calls and vector
  forwarding (the same semantics as `bios.c`) when PC is in the BIOS area.

So the comparison starts at the first instruction of the cartridge, with
both sides in the same state, and checks the machine, the video chip, the
TLCS-900/H code and discovery, not the BIOS. VECT_SYSFONTSET draws relift's
own system font (`runtime/guests/ngp/run/sysfont.c`, built into the oracle)
in the colour codes of RA3, as `bios.c` does; calls the BIOS in C leaves out
(link calls report no link) do the same on both sides.

## Build

    check/oracle/ares/ngp/build.sh [cache dir] [build dir]

Needs curl, sha256sum, tar, patch, cmake (3.20 or newer), ninja, zlib and
clang (`CC`/`CXX`, `JOBS`). `ARES_TARBALL` names an already downloaded
archive of ares commit `0b928930af4cc59ed99e942996f0d3c815379388` (checked
by SHA-256). The binary goes to `<cache>/bin/ngp-oracle` (default cache
`~/.cache/relift/ngp-oracle`).

`patches/0001-ngp-oracle-hooks.patch` adds a hook struct, every hook null in
a normal build: before each TLCS-900/H instruction, at each PSG output
sample, at each CPU I/O write, at each Z80 write to the T6W28, at each pixel
the K2GE outputs, and a bus speed override.

## Running

    ngp-oracle --rom FILE --out DIR [--frames N] [--input SCRIPT|@FILE]
               [--model ngp|ngpc] [--language N] [--dump FROM:TO]
               [--no-bus-wait] [--bus-speed N]

The input script is relift's (`<frame>[+<frames>]:p1.<control>`, comma
separated), read at the same frame edge. `DIR` gets `frames.tsv` (frame,
picture FNV-1a over 0x00RRGGBB as `ngp_kge_rgb` gives, work RAM
0x4000-0x7FFF hash, samples, `audio_cpu` hash, `audio_mix` hash),
`pictures.rgb` (every frame, 160x152 RGB), `audio-cpu.s16` and
`audio-mix.s16` (stereo 16-bit at 192 kHz), `meta.json` (system calls,
forwarded interrupts, T6W28 writes from each CPU) and, with
`ORACLE_TRACE=N`, `trace.tsv` (the first N instructions: frame, clock, PC,
XWA, XBC, XDE, XHL, XSP, F, IFF).

`--dump FROM:TO` also writes, for each of those frames, `fNNNNNN.png` and
`ramNNNNNN.bin` (work RAM 0x4000-0x7FFF). The relift side writes the same
columns with `--frame-log FILE`, `--audio-log FILE`, `--picture-log FILE`,
`--ram-log FILE` (the work RAM of every frame, 16 KiB each) and
`--sync-trace FILE N` (the first N sync points of the lifted code).

    python3 -I check/oracle/ares/ngp/parity.py --relift relift --work DIR \
        [--frames 300] [--input FILE | --no-input] [--no-bus-wait] CART...

prints per cartridge the first frame whose picture differs, how many frames
are equal, the first frame whose work RAM differs, the first audio sample
that differs, and the T6W28 writes of each CPU. `--no-bus-wait` runs ares
with relift's bus timing (no wait states, one clock a fetch), which tells a
timing difference from a logic one.

## Audio

The sound Z80 is not bound to lifted code yet, so a cartridge's Z80 sound
program does not run in relift. `audio_cpu` is therefore a second T6W28 and
DAC in the harness fed only by the TLCS-900/H's writes (I/O 0xA0-0xA3 and
the 0xB8 switch), clocked with ares's PSG; relift's samples are compared
with it, never with ares's mixed output. Music a Z80 driver plays is not
checked at all: `z80_psg_writes` in `meta.json` counts it.
