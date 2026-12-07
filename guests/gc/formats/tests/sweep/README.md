# GX conformance sweep

`source/sweep.c`: a devkitPPC homebrew drawing one 32x32 cell per GX mode
(TEV inputs/ops/compare, konst, swaps, alpha compare, Z, blend, logic ops,
fog, texture formats/wrap/filter/mip, texgen, lighting, vertex formats,
primitives) over fixed inputs; `gentex.py` writes the seeded texture data
(`source/texdata.c`, generate before `make`; build with `-fno-jump-tables`).
Run it under relift (RELIFT_GC_DUMP) and Dolphin's software renderer
(`dolphin-frames.sh`; its header lists the Dolphin settings that make the dump the
640x480 XFB and pin the clock, and it fails when Dolphin ran a hardware backend instead;
`dolphin-refs.sh` makes each reference twice and keeps it only when both runs agree), Both run Dolphin with core dumps off and stop it with SIGTERM (`test-dolphin-scripts.sh` checks this with a
stand-in Dolphin), then `compare.py RELIFT_DIR DOLPHIN_DIR cases.txt OUT`.
`exampare.py` compares the devkitPro GX examples (`examples-2026-12-07.tsv`: all 17 at a9f11bd16 with
RELIFT_GC_RTC, against Dolphin's OpenGL backend, see dolphin-frames.sh; columns name, relift copy, Dolphin dump, mean, share over 8, share over 32). `result-2026-12-07.tsv`
is the result at a9f11bd16 against OpenGL-backend 640x480 dumps with the pinned clock (801 of 914 cells match at max
diff 1; 720 at b5166109c).
