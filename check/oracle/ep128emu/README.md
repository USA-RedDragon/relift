# ep128emu oracle (Enterprise DAVE and NICK)

`dave-step` runs the DAVE sound generator and interrupt timers of ep128emu
(Istvan Varga, GPL-2.0-or-later, https://github.com/istvan-v/ep128emu) on
the scripts of `check/oracle/mame/ep-scripts.py` and prints the same lines
as MAME's `ep-step`, so `check/oracle/mame/ep-compare.py` compares it with
relift's `relift-step`. MAME's DAVE does not model the polynomial counters,
filters, ring modulators or the timer dividers' phase; ep128emu does, and
its author's notes on DAVE (ep128.hu/Ep_Konyv/Exos.htm#242a) describe the
same behaviour. `nick-step` runs ep128emu's NICK slot by slot (57 slots a
scanline, slot k at T-state ceil(k * 256 / 57)) over the same scripts'
video RAM and port writes and prints each line's 736 colour bytes and its
palette. The source is fetched as the GitHub tarball of commit
`9054a7bcb7defb27e23390196c07152f387b3a37` (SHA-256 in `build.sh`) and
built unmodified; there are no patches. Only `src/dave.cpp`, `nick.cpp`,
`memory.cpp`, `bplist.cpp` and the file helpers they link (`fileio`,
`system`, `decompm2`, `compress`, `comprlib`) are built; no FLTK, SDL or
PortAudio is needed. `dave-step.cpp` and `nick-step.cpp` link ep128emu and
are GPL-2.0-or-later like it; `build.sh` and `gen-cases.py`
are MIT. Nothing in relift links the program and no ep128emu code is in
relift.

    check/oracle/ep128emu/build.sh [cache dir]
    check/oracle/mame/ep-run.sh [mame cache]            # writes the scripts
    for s in <mame cache>/ep-run/scripts/*.txt; do
        n=$(basename "$s" .txt)
        case $n in nick_*) step=nick-step ;; *) step=dave-step ;; esac
        <cache>/bin/$step < "$s" > <mame cache>/ep-run/out/$n.ep128emu
        python3 check/oracle/mame/ep-compare.py <mame cache>/ep-run/out/$n.ep128emu <mame cache>/ep-run/out/$n.relift
    done

DAVE runs one cycle per 16 T-states (ep128emu's `runOneCycle` is called
twice, its 500 kHz rate halved); a port access at a tick's T-state comes
after that tick on both sides. INT1 and INT2 are held low.

`gen-cases.py` pins the results: it hashes ep128emu's levels and IRQ line
at every tick and the values read, for the cases in
`runtime/guests/enterprise/tests/oracle_cases.h`, which `oracle_test.c`
replays against relift in `make -C runtime test-enterprise`:

    python3 check/oracle/ep128emu/gen-cases.py <mame cache>/ep-run/scripts <mame cache>/ep-run/out \
        runtime/guests/enterprise/tests/oracle_cases.h int_1khz:12000 int_50hz:90000 int_1hz:4100000 \
        int_tone0:6000 int_tone1:9000 tone_pure tone_period_change tone_sync tone_volume dac_mode \
        tone_max_period dist_poly4 dist_poly5 dist_poly7 dist_poly17_swapped dist_poly9_swapped \
        noise_17 noise_15 noise_11 noise_9 noise_7 noise_clk_tone0 noise_clk_tone2 noise_lowpass \
        noise_highpass noise_ring hp_tone0 ring_tone0 hp_tone1 ring_tone1 hp_tone2 ring_tone2 \
        fuzz_sound_a:600000 fuzz_sound_b:150000 fuzz_effects:400000 fuzz_timers:4500000 \
        nick_fuzz_a:61 nick_fuzz_b:67 nick_fuzz_c:71

## Results (relift at the commit adding this README)

| Tests | Ticks | Level changes | IRQ edges | B4 reads | Differing |
|---|---|---|---|---|---|
| tone_* (4), dac_mode, tone_sync | 81,198 | 41,374 | 0 | 0 | 0 |
| dist_poly4/5/7, dist_poly17/9_swapped | 93,742 | 11,964 | 0 | 0 | 0 |
| noise_* (10) | 187,473 | 11,708 | 0 | 0 | 0 |
| hp_tone0-2, ring_tone0-2 | 37,492 | 6,479 | 0 | 0 | 0 |
| int_1khz, int_50hz, int_1hz, int_tone0/1, int_switch | 794,614 | 0 | 1,377 | 7,637 | 0 |
| fuzz_sound_a/b, fuzz_effects, fuzz_timers | 935,398 | 107,689 | 3,141 | 5,096 | 0 |

| nick_* (14: every mode, colour depth, ALT bit, margins, VRES, VINT, LPT reload, 3 random tables) | - | 6,669,632 pixels | - | - | 95,832 |

Every IRQ edge is at the same T-state. Of the differing pixels, 21,344
are the first line of each VSYNC block (29 lines; ep128emu draws it in the
border colour, relift blanks it) and 74,488 are nick_margins' 160 lines
with margins outside slots 8-54 or below the left margin (relift follows
the Nick guide: border). The palettes are equal (256 of 256). The one difference between the
sources is INT1: ep128emu and Varga's notes latch Nick's VINT when it ends,
the Nick Programmers Guide (and MAME) when the VINT line starts; relift
follows the guide (docs/coverage/enterprise/notes.tsv).
