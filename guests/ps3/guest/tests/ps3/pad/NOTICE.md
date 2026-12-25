# `pad.elf` provenance and notices

`pad.c` and `build.sh` are relift's own test program, MIT like the rest of the repository. The program uses PSL1GHT's `io/pad.h` header and `libio` stubs: it initialises cellPad, writes what `ioPadGetInfo`, `ioPadGetInfo2` and `ioPadGetCapabilityInfo` report, turns press mode on, then reads port 0 once a frame and writes each change of its buttons, the cross and L2 pressures and the left stick's direction to `/dev_hdd0/tmp/pad.txt` until Start is released. It reads no game data. The host test drives it with a `RELIFT_INPUT_SCRIPT` and compares the file with `expected.txt` exactly.

## Build inputs

- [PSL1GHT](https://github.com/ps3dev/PSL1GHT) at commit `a443fc58b95e2d2f853333a8d5adfc56132c0190`, built with the ps3dev toolchain (PPU GCC 13.2.0, Newlib). See the [upstream PSL1GHT license](../licenses/PSL1GHT.txt), copyright (c) 2011 PSL1GHT Development Team.
- The link selects PSL1GHT's `libio`, `librt`, `liblv2` and `libm` and the toolchain's startup and default libraries. Newlib's target libraries keep their per-file terms ([Newlib notices](../licenses/Newlib-COPYING.NEWLIB.txt)); GCC's runtime code is under the [GPLv3](../licenses/GCC-COPYING3.txt) with the [GCC Runtime Library Exception](../licenses/GCC-COPYING.RUNTIME.txt).

These notes name the build inputs and their known notices; they are not an object-level license audit.

## Regeneration

From this directory, with `PS3DEV` the installed ps3dev toolchain and `PS3DK` its PSL1GHT install (often the same folder):

```sh
PS3DEV="$PS3DEV" PS3DK="$PS3DK" OUT="$OUT" ELF_ONLY=1 sh build.sh
cp "$OUT/pad.elf" pad.elf
```

`ELF_ONLY=1` skips the SELF. The tracked ELF's SHA-256 is `6aed8a7f12b7f7e00dba9466dab37f94f6a758938b326f2fdbe612255f67636d`.
