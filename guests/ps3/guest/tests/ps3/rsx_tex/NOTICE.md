# `rsx_tex.elf` provenance and notices

`rsx_tex.c`, `quad.vcg`, `tex.fcg`, `proj.fcg` and `build.sh` are relift's own test program, MIT like the rest of the repository. The program uses PSL1GHT's `rsx` and `gcm_sys` headers and libraries: it clears a 1280x720 linear X8R8G8B8 surface and draws four quads with a vertex program and two fragment programs compiled by PSL1GHT's `rsx-cgc`, each textured with nearest filtering from RSX local memory: a swizzled 4x4 A8R8G8B8 texture, a linear 8x2 A8R8G8B8 texture with a 64-byte pitch through texture unit 3 and a projective lookup, a DXT1 8x8 texture of four solid blocks and a swizzled 4x2 R5G6B5 texture; then it flips. It reads no game data. It writes five pixels the PPU reads back to `/dev_hdd0/tmp/rsx_tex.txt`; the test also checks every pixel of the presented frame and the count of each colour.

## Build inputs

- [PSL1GHT](https://github.com/ps3dev/PSL1GHT) at commit `a443fc58b95e2d2f853333a8d5adfc56132c0190`, built with the ps3dev toolchain (PPU GCC 13.2.0, Newlib), and its `rsx-cgc` for the programs. See the [upstream PSL1GHT license](../licenses/PSL1GHT.txt), copyright (c) 2011 PSL1GHT Development Team.
- The link selects PSL1GHT's `librsx`, `libgcm_sys`, `libsysutil`, `librt`, `liblv2` and `libm` and the toolchain's startup and default libraries. `librsx` is guest code and is lifted with the program. Newlib's target libraries keep their per-file terms ([Newlib notices](../licenses/Newlib-COPYING.NEWLIB.txt)); GCC's runtime code is under the [GPLv3](../licenses/GCC-COPYING3.txt) with the [GCC Runtime Library Exception](../licenses/GCC-COPYING.RUNTIME.txt).

These notes name the build inputs and their known notices; they are not an object-level license audit.

## Regeneration

From this directory, with `PS3DEV` the installed ps3dev toolchain and `PS3DK` its PSL1GHT install (often the same folder):

```sh
PS3DEV="$PS3DEV" PS3DK="$PS3DK" OUT="$OUT" ELF_ONLY=1 sh build.sh
cp "$OUT/rsx_tex.elf" rsx_tex.elf
```

`ELF_ONLY=1` skips the SELF. The tracked ELF's SHA-256 is `a5e5fdbb5e4b91c135fb090086f224f0e89cc56dc6645ee7e4471d010dbb61ef`.
