# PS1 SPU oracle (Mednafen)

`spu-compare.py` runs a PS-EXE on Mednafen's PlayStation core and on relift's
PS1 runtime and requires the two 44100 Hz SPU sample streams to be identical.
Mednafen is GPL-2.0-or-later: its source is fetched by hash, never vendored,
and the binary is a separate process that nothing in relift links.
`spu-compare.py` and `build.sh` are MIT; `patches/0001-spu-dump.patch` is a
patch to Mednafen and GPL-2.0-or-later like it.

## Build

    check/oracle/mednafen/build.sh [cache dir]

Downloads Mednafen 1.32.1 from mednafen.github.io (default cache
`~/.cache/relift/ps1-oracle`), checks its SHA-256 (the project publishes no
signature or hash; the pin is the one recorded in `build.sh`), applies the
patches, and builds only the PlayStation module. Needs a C++ compiler, make,
pkg-config, SDL2, zlib, FLAC and ALSA development files.

The patch makes the core write each 44100 Hz stereo frame of the SPU's
output, as 16-bit little-endian pairs, to the file named by `RELIFT_SPU_DUMP`.
It writes the frame before Mednafen scales its output to 75% for its
resampler: `-soundrecord` at `sound.rate 44100` records the SPU stream
unresampled but scaled, and needs an audio device. `patches/0002-sio-trace.patch`
writes a line per SIO0 byte (sent, received, cycles from the byte's start to
the /ACK) to the file named by `RELIFT_SIO_TRACE`, for `sio-compare.py`.
`patches/0003-mdec-trace.patch` writes each MDEC command word, word read and
DMA1 offset to the file named by `RELIFT_MDEC_TRACE`, for `mdec-compare.py`.

## BIOS

Mednafen needs a PlayStation BIOS to start a PS-EXE. `spu-compare.py` reads
its path from `RELIFT_PS1_ORACLE_BIOS` and passes it to Mednafen only; relift
never reads it. No BIOS is in the repository, in CI or in any fixture. Without
the variable the script prints a note and exits 2 (nothing compared).

## Frame log

Set `RELIFT_FRAME_LOG` for Mednafen (`0005-frame-log.patch`) or
`RELIFT_PS1_FRAME_LOG` for the relift harness to the path of a new log. Each
rendered frame produces a line:

```text
frame cycles widthxheight mean_luma fnv1a
```

Frames start at one. `cycles` is cumulative guest CPU time at the end of the
Mednafen frame or at the scheduled vblank edge in relift. Mean luminance uses
integer `(299*R + 587*G + 114*B)/1000` per pixel; the eight hexadecimal digits
are the 32-bit FNV-1a checksum of the RGB bytes in row order. Mednafen may skip
rendering; skipped frames advance both counters but have no line. The log and
picture dump use the same display geometry in each emulator. BIOS startup
may shift the relationship between counters.

For two captures that begin at the same guest state, compare frame indexes,
cycles, and picture summaries with:

```sh
python3 -I check/oracle/mednafen/frame-compare.py mednafen.log relift.log
```

The command returns 1 on differences and 2 on invalid or unreadable logs.

## Running

    make relift-ps1's lift tests leave the harnesses:
    cargo test -p relift-ps1 --test lift the_spu_exes
    RELIFT_PS1_ORACLE_BIOS=<bios> python3 -I check/oracle/mednafen/spu-compare.py \
        --mednafen <cache>/bin/mednafen \
        --relift target/tmp/ps1run-spu1/ps1run \
        --exe cpus/mips/tests/ps1exe/spu1.exe

`spu.exe` keys voices 0, 1 and 3; `spu1.exe` to `spu4.exe` key one voice each
(`cpus/mips/tests/ps1exe/spu.c`). The streams are aligned on their first
nonzero frame (Mednafen boots the BIOS first; relift starts the EXE at once)
and the next 44100 frames compared. Exit 0 when all match, 1 on a mismatch
(the first ten are printed), 2 when no BIOS is set.

The SPU behaviors psx-spx does not settle and that relift takes from this
comparison are labeled `inferred:` in `runtime/guests/ps1/spu_voice.c` and
listed in GAPS.md; none has a hardware capture behind it.

# Virtual Boy VSU oracle (Mednafen)

`build.sh` also builds Mednafen's Virtual Boy module (it needs no BIOS).
`patches/0006-vsu-dump.patch` (GPL-2.0-or-later like Mednafen) writes, when
`RELIFT_VSU_DUMP` names a file, the VSU's channel sum (the sum over all six
channels of sample times amplitude, before Mednafen's mixer and resampler) as
16-bit little-endian left and right pairs, one pair per 120 VSU clocks (480
CPU clocks), from power on, and, when `RELIFT_VSU_WRITES` names a file, a line
`clock address value` for each VSU write (VSU clocks from power on). It only
adds output: with the variables unset, the emulation and its `-soundrecord`
output are unchanged. `vsu-replay.c` (MIT) plays such a write log into
relift's VSU at the same clocks, so `vsu-compare.py`'s `replay` mode measures
the two VSU models alone.

relift's program writes the same sums to the file `RELIFT_VB_VSU_RAW` names.
`cargo test -p relift-vb --test run the_vsu_cases_lift_and_play` leaves
`vb-vsu-cases/` (the synthetic cartridge `vsu.vb`, `cases.tsv` and
`prog-path`, the path of the program it built) under the test's temporary
directory; then

    python3 -I check/oracle/mednafen/vsu-compare.py --mednafen <cache>/bin/mednafen \
        --relift "$(cat <dir>/prog-path)" --dir <dir> --mode both

finds each case (a burst of sound after a silence) in both streams and
reports, per case (`replay`, Mednafen's writes played into relift's VSU at
the same clocks, compared sample for sample with no alignment; then `native`,
relift's whole program, whose CPU reaches each write a few clocks off), the samples compared, how many are equal, the first
difference and the largest absolute difference (`native`, the dump), and the
correlation, least-squares gain, largest error and RMS error of Mednafen's
`-soundrecord` at 41667 Hz against relift's sums (`resampled`: Mednafen
filters and resamples its output, so it cannot be equal). `--med-raw` and
`--med-wav` take earlier Mednafen captures instead of running Mednafen. `control_wave1` plays the first case with
one frequency bit changed on both sides and is scored against Mednafen's
`wave1`: it must come out clearly worse, which shows the comparison can tell
streams apart. Exit 0 when every case but the control is equal in the native
mode and the control is worse.
