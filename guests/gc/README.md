# The GameCube guest

- `formats/`: the DOL format (`relift-gc-formats`).
- `guest/`: the Gekko frontend, the HLE boot of a DOL, the interpreter's
  bus, the build-time boot trace and the lift of a DOL into C
  (`relift-gc`).
- `../../runtime/guests/gc`: the machine and the run layer.

Design: `.work/design/gc-wii-guests.md`.

## Test programs

`formats/tests/prog/` holds the test DOLs, their sources and the output
Dolphin gives for each (`build.sh` rebuilds them with devkitPPC and
libogc): `uart.dol`, `ps.dol`, `sup.dol` (freestanding), `hello.dol`
and `pingpong.dol` (libogc).

- `cargo test -p relift-gc` runs every one on the IR interpreter
  (`tests/spike.rs`) and uart, ps and sup as emitted C (`tests/emitted.rs`).
- The libogc hello as emitted C is a manual test (about 20 minutes, over
  CI's 15-minute limit while every instruction ends in a sync point):

  ```sh
  RELIFT_GC_EMITTED=hello ~/.cache/relift/build-slot.sh \
      cargo test --release -p relift-gc --test emitted
  ```

  `pingpong` (libogc threads) runs the same way. With `RELIFT_GC_STATS=1`
  the built program (`target/gc-emitted/run/<name>/prog`) prints its
  interrupts, thread switches at interrupts and returns that went through
  dispatch, per guest second.
