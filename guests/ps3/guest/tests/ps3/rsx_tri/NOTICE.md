# `rsx_tri.elf` provenance and notices

`rsx_tri.c`, `tri.vcg`, `flat.fcg`, `tint.fcg` and `build.sh` are relift's own test program, MIT like the rest of the repository. The program uses PSL1GHT's `rsx` and `gcm_sys` headers and libraries: it clears a 1280x720 linear X8R8G8B8 surface, draws a triangle from a vertex array (float positions, unsigned normalized byte colours) with a vertex program and a fragment program compiled by PSL1GHT's `rsx-cgc`, then a quad from a 16-bit index array with a second fragment program whose constant the PPU writes into the microcode copy in RSX local memory, and flips. It reads no game data. It writes three pixels the PPU reads back to `/dev_hdd0/tmp/rsx_tri.txt`; the test also checks every pixel of the presented frame that is not within a pixel of an edge.

## Build inputs

- [PSL1GHT](https://github.com/ps3dev/PSL1GHT) at commit `a443fc58b95e2d2f853333a8d5adfc56132c0190`, built with the ps3dev toolchain (PPU GCC 13.2.0, Newlib), and its `rsx-cgc` for the programs. See the [upstream PSL1GHT license](../licenses/PSL1GHT.txt), copyright (c) 2011 PSL1GHT Development Team.
- The link selects PSL1GHT's `librsx`, `libgcm_sys`, `libsysutil`, `librt`, `liblv2` and `libm` and the toolchain's startup and default libraries. `librsx` is guest code and is lifted with the program. Newlib's target libraries keep their per-file terms ([Newlib notices](../licenses/Newlib-COPYING.NEWLIB.txt)); GCC's runtime code is under the [GPLv3](../licenses/GCC-COPYING3.txt) with the [GCC Runtime Library Exception](../licenses/GCC-COPYING.RUNTIME.txt).

These notes name the build inputs and their known notices; they are not an object-level license audit.

## Regeneration

From this directory, with `PS3DEV` the installed ps3dev toolchain and `PS3DK` its PSL1GHT install (often the same folder):

```sh
PS3DEV="$PS3DEV" PS3DK="$PS3DK" OUT="$OUT" ELF_ONLY=1 sh build.sh
cp "$OUT/rsx_tri.elf" rsx_tri.elf
```

`ELF_ONLY=1` skips the SELF. The tracked ELF's SHA-256 is `77c5b6b02ca062c496da6fd729cb73e9ef9126cca1d5e38eb0254499525870f1`.
