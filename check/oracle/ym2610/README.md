# YM2610 oracle

`ym2610-step.cpp` drives ymfm's YM2610 (BSD-3-Clause, the copy in the pinned ares tree) at its minimum
fidelity (one FM clock per sample, SSG resampled 2:9) from a register-write script and prints every
sample. It is MIT and builds to a separate binary that never links with relift (`build.sh`).

Script lines, clocks in master clocks (8 MHz), never decreasing:

- `<clock> w <port> <byte>`: write port 0..3 (address, data, address high, data high)
- `<clock> r <port>`: read port 0..3
- `<clock> end`

Sample k is complete at clock 144k. A timer that expires on the same clock fires after that sample.
An event at clock t is applied after every sample and timer due by t. Output: `<left> <right> <ssg>`
per sample, `r <byte>` per read, `i <0|1>` per IRQ line change. Both ADPCM ROMs return
`((address * 2654435761) >> 13) & 255`.

`ym2610-compare.py --ymfm ym2610-step --relift neogeo_ym2610_script` runs random scripts per unit
(fm, ssg, adpcm-a, adpcm-b, timers, mixed) through both and reports the lines compared and the
mismatches. Build relift's side with `make -C runtime BUILD=<dir> <dir>/neogeo_ym2610_script`.
