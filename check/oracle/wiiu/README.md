# Wii U oracles

Two reference emulators run the same RPX headless; their Cafe OS logs are the oracle for what a program
prints and does, the way `check/oracle/nba` is for the GBA.

| Oracle | What | How it runs |
|---|---|---|
| Cemu 2.6 | the official Linux AppImage (sha256 `0c20c4aeb800bb13d9bab9474ef45a6f8fcde6402cad9b32ac2a1bbd03186313`, matching the release page) | extracted, under a private Xvfb, logflag `OSReport`/`OSConsole` on, `log.txt` copied out |
| decaf-emu | the `release` tag (`e6c528a2`), built from git with gcc, `-DDECAF_VULKAN=OFF -DDECAF_QT=OFF -DDECAF_FFMPEG=OFF`, CMake policy minimum 3.5 | `decaf-cli play --no-jit` (the interpreter), `--log-stdout`; no window at all |

Both live in `ext/<name>/` of the lane (fresh folders, nothing installed, own HOME so no config of the user's is
touched). `cemu-run.sh` and `decaf-run.sh` here take `RPX OUTLOG`; `run.sh EXT NAME.rpx OUTDIR` runs both;
`compare.sh NAME DIR [both|cemu|decaf]` extracts the OSReport text of each (`extract.py`) and fails when they
differ. `tests/fixture/expected/NAME.txt` of `guests/wiiu/guest` is that text.

Known differences between the oracles (each checked against the ISA or wut's header, never taken on trust):
- Cemu does not execute `lswx`/`stswx` (registers and memory stay as they were for every nonzero count);
  decaf-emu does. `strx` is therefore decided by decaf-emu plus an independent computation of Book I 3.3.5.
- decaf-emu's `OSReport` prints `0.00` for a `%f` argument (it reads the variadic floats wrongly); Cemu and the
  host's C library print `3.14`. `log` is decided by Cemu plus the native build.
- decaf-emu stops (abort) on `OSDynLoad_Acquire` of a module that does not exist; `dynload_err` is Cemu only.
- decaf-emu aborts at process exit (`std::system_error` in ATEXIT teardown) after the program's output: the
  output is complete by then.

Frames: `cemu-frame.sh RPX OUTDIR [seconds] [shots]` presses Cemu's screenshot key (F12, with `save_screenshot` on),
which saves the TV texture at its own size, not the window, so `OUTDIR/tv-cemu-N.png` compares pixel for pixel with
relift's `RELIFT_WIIU_DUMP=DIR` frames (`DIR/tv-NNNN.png`). The window shot the old `SHOT=` of `cemu-run.sh` takes has
the menu bar and is scaled; use it for a look only. Cemu answers GX2GetSystemTVScanMode with 1080p, so a WHB program
renders 1920x1080 there; `tests/fixture/clear.c` sets 720p itself. `expected/clear-cemu-tv.png` is the first such
capture of `clear.rpx`.
