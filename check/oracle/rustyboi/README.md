# Game Boy oracle (rustyboi)

relift's Game Boy and Game Boy Color devices (`runtime/guests/gb`) are C11
ports of the device behavior of rustyboi
(https://github.com/USA-RedDragon/rustyboi, MIT). This crate keeps
rustyboi-core, at the commit `Cargo.toml` pins, as their test oracle: a
static library, `librelift_gb_oracle.a`, with the C ABI of `rbo.h`. Test
programs link it; relift itself never does.

## Build

    check/oracle/rustyboi/build.sh [cache dir]

Needs cargo (the toolchain of `rust-toolchain.toml`); cargo fetches
rustyboi-core from GitHub the first time. The library lands in
`<cache>/lib/librelift_gb_oracle.a` (default cache
`~/.cache/relift/gb-oracle`).

## What it offers

One handle is one machine in the post-boot state (`rbo_new`, the model
codes and creation flags of `rlgbd_new_with`). It runs either on
rustyboi's own CPU (`rbo_step_native`) or on an external CPU that calls
the instruction boundary (`rbo_begin`), issues the body's accesses
(`rbo_read`, `rbo_write`, `rbo_internal`, `rbo_idu`) and ends the
instruction (`rbo_end`), with the control instructions left to
`rbo_control`. `rbo_state` reports the device state the comparisons read:
the position, the timer's internal counter, the EI delay, the I/O page,
work, video and object memory, and the colour palettes.

## The comparison

`runtime/guests/gb/devtests/devcmp.c` (`make -C runtime gb-devcmp
GBORACLE_LIB=... GBCMP_ROMS=...`) runs a ROM on two oracle machines, one
on rustyboi's CPU and one on the test SM83 of `devtests/sm83.c`, and
requires equal registers and dots after every instruction and equal device
state and frames at every frame. `scripts/ci/gb-cdev.sh` runs it over the
test ROM corpus, with `--skew` as the self-check that a one-M-cycle error
is caught.
