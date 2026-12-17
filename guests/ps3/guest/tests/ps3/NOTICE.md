# `hello_spu_simd.elf` provenance and notices

This fixture is a compiled PS3DK `hello-spu-simd` sample, not a relift-authored sample. The external PPU and SPU source files are not vendored; relift provides `build.sh` and the `rl_out.c` output adapter. The recipe compiles the upstream files without editing them; its command-line definitions redirect the sample's PPU entry and output to the adapter.

## Pinned sample and SDK sources

- [PS3DK v0.32.0](https://github.com/FirebirdTA01/PS3DK/releases/tag/v0.32.0), tag commit [`0d141aa2987ba3b9383a65ea5078747451355e09`](https://github.com/FirebirdTA01/PS3DK/tree/0d141aa2987ba3b9383a65ea5078747451355e09). Use the [source release archive](https://github.com/FirebirdTA01/PS3DK/releases/download/v0.32.0/ps3-sdk-src-v0.32.0.tar.xz), SHA-256 `753216e2f6cf34aa1c37df77c9c1fe197730ef0c26f2f786c225a30bfdad0481`, for both the sample and `sdk/include-spu` headers. The archive checksum matches the published release digest. The two inputs below also match the files at the tag commit byte-for-byte. PS3DK's [upstream license](licenses/PS3DK.txt) covers its samples: MIT, copyright (c) 2026 PS3DK toolchain contributors.

  | Path in the archive (after its top-level directory) | SHA-256 |
  | --- | --- |
  | `samples/spu/hello-spu-simd/source/main.c` | `79ef2e3f1696d04b4519500a9a8a305b6d96aeb3d1beaa989498d4cb258c6a71` |
  | `samples/spu/hello-spu-simd/spu/source/main.cpp` | `53ee955a487c0dd07e711e811a4454cdc190f4f3ccfe37d8987ea26f1099d66e` |

- The installed SDK started from [PSL1GHT `f649a08fd536a9e27c08c7db2d93a2d7ee4c3bbe`](https://github.com/ps3dev/PSL1GHT/tree/f649a08fd536a9e27c08c7db2d93a2d7ee4c3bbe), with the PS3DK v0.32.0 `patches/psl1ght/series` and the runtime/CRT override in that release's `scripts/build-psl1ght.sh` and `scripts/build-runtime-lv2.sh`. This is not a stock PSL1GHT install. See the [upstream PSL1GHT license](licenses/PSL1GHT.txt), copyright (c) 2011 PSL1GHT Development Team.

## Runtime notices

The build used PPU and SPU GCC 16.1.0 and installed Newlib 4.4.0 target libraries. The driver and recipe select runtime archives in addition to the sample objects: SPU `libsputhread`, `libsimdmath`, `libm`; PPU `librt`, `liblv2`, `libm`; and target startup/default libraries. An archive on the link line does not mean all its members were included. The embedded SPU symbol table confirms `spu_thread_exit` and Newlib routines; it has no matching definitions from the SDK's `libsimdmath.a`. The SDK SIMD headers include `simdmath` headers, so the separate [Sony SIMD math notice](licenses/PSL1GHT-simdmath.txt) is retained.

- PS3DK's `runtime/lv2` startup and `librt` sources carry the [BSD-2-Clause notice](licenses/PS3DK-LV2-BSD-2-Clause.txt), copyright (c) 2026 PS3 Custom Toolchain Contributors.
- Newlib's target libraries retain their per-file terms; see the upstream [Newlib 4.4.0 notices](licenses/Newlib-COPYING.NEWLIB.txt). PS3DK v0.32.0's toolchain scripts select `newlib-4.4.0` and apply `patches/{ppu,spu}/newlib-4.x`.
- The upstream GCC 16.1.0 [GPLv3](licenses/GCC-COPYING3.txt) and [GCC Runtime Library Exception](licenses/GCC-COPYING.RUNTIME.txt) texts apply to covered compiler runtime code. PS3DK's toolchain scripts and patches include the SPU backend forward port.

See PS3DK's [toolchain scripts](https://github.com/FirebirdTA01/PS3DK/tree/0d141aa2987ba3b9383a65ea5078747451355e09/scripts) and [upstream NOTICE](https://github.com/FirebirdTA01/PS3DK/blob/0d141aa2987ba3b9383a65ea5078747451355e09/NOTICE) for component sources and license scope. The sample's MIT license is not a blanket license for the linked ELF. These notes identify the build inputs and known notices; they are not an exhaustive object-level license audit. Console-packaging tools are not linked into this fixture.

## Regeneration

From this directory, with the release archive extracted at `SDK_SRC`, `PS3DEV` pointing to the installed cross toolchain and host tools, and `PS3DK` pointing to the patched SDK install described above:

```sh
PS3DEV="$PS3DEV" PS3DK="$PS3DK" \
  SAMPLES="$SDK_SRC/samples/spu" INC_SPU="$SDK_SRC/sdk/include-spu" \
  OUT="$OUT" ELF_ONLY=1 sh build.sh
cp "$OUT/hello_spu_simd.stripped.elf" hello_spu_simd.elf
```

`ELF_ONLY=1` skips console packaging. The tracked ELF's SHA-256 is `a31af78dda22e73f261c63fda5d645b73514be5f4ad2fa885337f88a0ede583d`.
