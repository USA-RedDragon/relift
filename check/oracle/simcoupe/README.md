# SimCoupe ASIC oracle

SimCoupe (Simon Owen, GPL-2.0, https://github.com/simonowen/simcoupe at
1f966036543991c05022ce4f95cfbfbb0014b187, tarball SHA-256
1844321635db1e4bf2524093b0a62f8c681ce2d27a98a5ca1092038604a77cb8) is the
oracle for the SAM Coupe ASIC (runtime/guests/samcoupe): its memory and I/O
contention, interrupt timing and HPEN/LPEN follow Dave Laundon's
measurements on a real machine (SimCoupe ChangeLog). It is GPL: relift links
nothing of it and copies none of its code. `patches/` is a dump-only GPL
patch, kept here as check/oracle/mednafen/patches is: with RELIFT_PROG set,
five frames after power-on it pages RAM in (LMPR 20h, HMPR 02h), loads the
raw Z80 program at 8000h, jumps to it with interrupts off, restarts its
event queue at a frame interrupt, and then writes every memory access and
I/O wait (T-state, address, wait states), OUT, IN (with value), memory
write, beeper edge, event and the end of each of RELIFT_FRAMES frames to RELIFT_TRACE,
and each frame (one SAM colour number per pixel, 640 x 288) to
RELIFT_FRAMEDUMP; message boxes go to stderr. No ROM is needed: run.sh
gives SimCoupe a 32K stub ROM of DI; JR $.

```
sh check/oracle/simcoupe/build.sh "$cache"   # needs cmake, SDL2, git (CMake fetches its pinned deps)
sh check/oracle/simcoupe/run.sh "$cache"     # programs from sam-progs.py, 48 frames each
```

`relift-replay` (MIT, relift-replay.c) replays a trace through relift's
device layer on relift's clock (SimCoupe T-state + 93,568 mod a frame:
SimCoupe's frame starts at its frame interrupt, 68 lines and 128 T-states
before the first screen pixel) and counts differences in every memory wait,
every I/O wait, every IN value (by port) and every pixel of frames 16-47
(the first 16 are drawn while the program still fills the screen).
`gen-cases.py` pins a sample of SimCoupe's values (all OUTs, the screen the
program wrote, 400 INs and about 800 wait states per program) in
runtime/guests/samcoupe/tests/asic_oracle_cases.h, replayed by
`make -C runtime test-samcoupe` (asic_oracle_test.c).

The programs (sam-progs.py, hand-assembled): a filled screen in each mode
1-4, with and without flashing attributes; mode 3 and 4 with HMPR's mode-3
CLUT bits; screen off in modes 1 and 4; port probes (status, HPEN, LPEN,
keyboard, a screen read and write, a ROM-page read) in modes 1-4, mode 4
with screen off, and with line interrupts at 0, 100 and 191; and two raster
programs that rewrite the border and CLUT entry 5 in a tight loop; and a
beeper program toggling port FE bit 4 at varying intervals.

## Results (2026-12-25)

Before (relift's first ASIC model, against the same traces): memory waits
differed at nearly every access (e.g. mode4 151,215 of 151,215 in 4 frames),
I/O waits at every access, the status port at 426-2,394 reads per probe
program (frame interrupt at line 192, 120 T-states long), HPEN, LPEN and
port FE at most reads, and 170,720-221,184 of 614,400 pixels per program in 4 frames
(mode 3 pixel order, flash, border with the screen off).

After, 22 programs x 48 frames:

| counter | compared | differing |
|---|---|---|
| memory wait states | 19,133,608 | 0 |
| I/O wait states | 359,615 | 0 |
| IN F9 (status, keyboard high bits) | 35,000 | 0 |
| IN F8 (LPEN incl. bit 0) | 35,000 | 0 |
| IN 1F8 (HPEN) | 35,000 | 0 |
| IN FE (keyboard, EAR, SOFF) | 38,000 | 0 |
| beeper edges (time and level) | 3,000 | 0 |
| pixels, 19 static-screen programs | 93,388,800 | 0 |
| pixels, raster_mode4 | 4,915,200 | 1,707,648 |
| pixels, raster_mode1 | 4,915,200 | 1,715,840 |
| pixels, beeper (mode 4, screen never filled, border toggling) | 4,915,200 | 1,572,864 |

The raster and beeper programs' pixels differ because rl_sam_render draws a whole frame from
the registers and memory at its end; SimCoupe draws each 8-pixel cell at
the time the beam reaches it. Mid-frame border, CLUT, mode and screen-off
changes are therefore not modelled (docs/coverage/samcoupe/notes.tsv).
SimCoupe itself is not a hardware recording; no SAM hardware capture was
available.
