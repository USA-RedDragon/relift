# Hatari WD1772 oracle

Hatari (GPL-2.0, https://github.com/hatari/hatari, tag v2.6.1, tarball
SHA-256 75f09c8deddb511b8c1574b84c507743097db9abc6edbb078f942efa8677547e) is
the second, MAME-independent oracle for runtime/chips/wd's WD1772. Its
src/fdc.c is a timing model of the Atari ST's WD1772 and DMA chip whose
constants come from measurements on a 520 STF by its author (type I command
preparation of 90 us, an index pulse 3.71 ms wide, gap sizes of a TOS
format) and from the copy protections it is tested with. It is built and run
unmodified: its own `--trace fdc` log is the dump, so no patch is needed.
relift links nothing of it and copies none of its code.

`gen_prg.py` writes a TOS-less 68000 program (Hatari's `--tos none` test
mode; a debugger breakpoint at its entry sets the supervisor bit, since the
test ROM starts programs in user mode) that turns the motor on through the
YM2149, then for each step writes the FDC through the DMA chip, waits for
INTRQ on MFP GPIP bit 5 and reads the status, and a 9-sector .ST disk.
`gen_disk.py hatari` (check/oracle/mame/wd) writes the same disk as RLFLOPPY
cells in Hatari's track layout (gap 1 of 60 bytes, gap 3 of 40). `to_replay.py`
turns the trace into the log format of check/oracle/mame/wd/relift-replay.c
(ST CPU at 8,021,247 Hz, 60 Hz frames of 133,604 cycles in TOS-less mode).

```
sh check/oracle/hatari/run.sh "$cache"     # needs cmake, SDL2, zlib, python3
REPLAY_INDEX_NS=<index printed> REPLAY_EXACT_REV=1 REPLAY_DMA=1 \
    relift-replay wd1772 8000000 "$cache/run/hatari.rlfloppy" ss40 "$cache/run/hatari.log"
```

## Results (relift at the commit adding this section)

INTRQ of each of the 18 commands, relift against Hatari (Hatari's time is
its CPU cycle of the event, so exact to 125 ns):

| Commands | Hatari | relift | Difference |
|---|---|---|---|
| step in, step out, step with update (5, rate 3 ms) | 3,084.8 us each | 3,024.0 us each | relift 60.7 us earlier on every one |
| seek 0 to 5, restore, seek 0 to 2, seek with verify | 15,051.5 / 24,029.7 / 24,031.7 / 4,082.7 us | 27.4, 5.6, 7.6, 58.5 us earlier | type I preparation |
| restore with spin-up, seek with verify after spin-down | 6 index pulses | 78.5 ms and 112 ms earlier | index phase after motor start (Hatari's drive starts its rotation at 0 at motor on) |
| read sector, read address, force interrupt (8) | | 109 to 112 ms off or later than Hatari's next access | sector placement on the track and index phase |

The type I difference is Hatari's FDC_DELAY_CYCLE_TYPE_I_PREPARE: 90 us,
which its src/fdc.c says was measured by its author (Nicolas Pomarède) on a
520 STF for type I commands, so that a command with no effect does not end
at once. It is a property of the WD1772 (the ST's glue and DMA chip are not
in the path of a type I command), so relift's WD177x follows it where it was
measured: a seek with nothing to do (track = data, no verify) now ends 90 us
after the command was written (MAME: 6 us). For stepping commands the
measurement does not say when the step pulse comes; with the 90 us added
before the first step relift's step commands came 5.2 us later than
Hatari's, but restore at track 0 and seek 0 to 2 came 58 to 60 us later, so
the step timing stays MAME's and the data sheet's (step rate per step) and
the 60.7 us difference on step commands stays a partial. The rest are not
controller differences: Hatari places sectors by byte count from its own
index time rather than from flux, and both its index phase and its sector
positions differ from the RLFLOPPY render, so type II and III command times
are not comparable to the ns.

Status reads: 8 of 17 differ. Five are the busy bit of a type II or III
command still running in relift when Hatari's had ended, two the index bit
(index phase). One is a controller difference: after a seek with verify and
the h flag (1Ch) with the motor already on, Hatari reports spin-up complete
(bit 5) and MAME and relift do not; the WD177x-00 data sheet defines bit 5
as the end of the 6-revolution spin-up sequence, which h skips, so relift
keeps MAME's reading, unproven either way.
