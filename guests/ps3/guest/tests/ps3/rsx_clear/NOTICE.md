# `rsx_clear.elf` provenance and notices

`rsx_clear.c` and `build.sh` are relift's own test program, MIT like the rest of the repository. The program uses PSL1GHT's `rsx` and `gcm_sys` headers and libraries: `rsxInit` (cellGcmSys `_cellGcmInitBody`), the video-out functions of cellSysutil, two display buffers in RSX local memory, and three frames each cleared to a known colour (the third through a FIFO call into a subroutine that returns) and flipped. Many NOPs then make the command buffer wrap through the firmware's buffer-full callback, and a reference value and a backend label are written by the RSX. It reads no game data. It writes what the PPU reads back to `/dev_hdd0/tmp/rsx_clear.txt`; the test also checks every pixel of the three presented frames.

## Build inputs

- [PSL1GHT](https://github.com/ps3dev/PSL1GHT) at commit `a443fc58b95e2d2f853333a8d5adfc56132c0190`, built with the ps3dev toolchain (PPU GCC 13.2.0, Newlib). See the [upstream PSL1GHT license](../licenses/PSL1GHT.txt), copyright (c) 2011 PSL1GHT Development Team.
- The link selects PSL1GHT's `librsx`, `libgcm_sys`, `libsysutil`, `librt`, `liblv2` and `libm` and the toolchain's startup and default libraries. `librsx` (the command-buffer writer) is guest code and is lifted with the program. Newlib's target libraries keep their per-file terms ([Newlib notices](../licenses/Newlib-COPYING.NEWLIB.txt)); GCC's runtime code is under the [GPLv3](../licenses/GCC-COPYING3.txt) with the [GCC Runtime Library Exception](../licenses/GCC-COPYING.RUNTIME.txt).

These notes name the build inputs and their known notices; they are not an object-level license audit.

## Regeneration

From this directory, with `PS3DEV` the installed ps3dev toolchain and `PS3DK` its PSL1GHT install (often the same folder):

```sh
PS3DEV="$PS3DEV" PS3DK="$PS3DK" OUT="$OUT" ELF_ONLY=1 sh build.sh
cp "$OUT/rsx_clear.elf" rsx_clear.elf
```

`ELF_ONLY=1` skips the SELF. The tracked ELF's SHA-256 is `b3369e3e194cf32878c7089e65ba3023cbc55880999f4b7d47041ba19b864297`.
