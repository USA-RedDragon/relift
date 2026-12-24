# `threads.elf` provenance and notices

`threads.c` and `build.sh` are relift's own test program, MIT like the rest of the repository. The program uses PSL1GHT's headers and libraries: PPU threads, mutexes, lightweight mutexes and condition variables, condition variables, semaphores, an event queue with a local port, and the system time. It reads no game data. It writes only totals and ordered results to `/dev_hdd0/tmp/threads.txt`, never an interleaving, so `expected.txt` is the same on every run.

## Build inputs

- [PSL1GHT](https://github.com/ps3dev/PSL1GHT) at commit `a443fc58b95e2d2f853333a8d5adfc56132c0190`, built with the ps3dev toolchain (PPU GCC 13.2.0, Newlib). See the [upstream PSL1GHT license](../licenses/PSL1GHT.txt), copyright (c) 2011 PSL1GHT Development Team.
- The link selects PSL1GHT's `librt`, `liblv2` and `libm` and the toolchain's startup and default libraries. Newlib's target libraries keep their per-file terms ([Newlib notices](../licenses/Newlib-COPYING.NEWLIB.txt)); GCC's runtime code is under the [GPLv3](../licenses/GCC-COPYING3.txt) with the [GCC Runtime Library Exception](../licenses/GCC-COPYING.RUNTIME.txt).

These notes name the build inputs and their known notices; they are not an object-level license audit.

## Regeneration

From this directory, with `PS3DEV` the installed ps3dev toolchain and `PS3DK` its PSL1GHT install (often the same folder):

```sh
PS3DEV="$PS3DEV" PS3DK="$PS3DK" OUT="$OUT" ELF_ONLY=1 sh build.sh
cp "$OUT/threads.elf" threads.elf
```

`ELF_ONLY=1` skips the SELF. The tracked ELF's SHA-256 is `0228bb826d0de1e8b48766a23d38b2bad8f7052525c9cbae6cb6bf7bd6d5a5f7`.
