# relift-ps3: the PlayStation 3 guest (end to end so far)

`tests/ps3/hello_spu_simd.elf` is the SDK sample `hello-spu-simd` (a PPU program that
starts an SPU thread; the SPU fills a results block by DMA and the PPU
prints it), built by `tests/ps3/build.sh` with the PS3 toolchain (GCC 16.1.0) from the
sample's own PPU and SPU sources, plus `rl_out.c`, which sends the sample's
`printf` to `/dev_hdd0/tmp/hello_spu_simd.txt` so a console run leaves a file
to copy. `tests/ps3.rs` lifts it instruction by instruction (Cell PPE profile,
SPU model) and runs it on the IR interpreter under a small LV2.

To regenerate the tracked ELF, use the `hello-spu-simd` sources and SPU
headers from PS3DK v0.32.0 with the installed PS3 toolchain and PSL1GHT
specified in `tests/ps3/build.sh`. Set `ELF_ONLY=1` and copy
`$OUT/hello_spu_simd.stripped.elf` to `tests/ps3/hello_spu_simd.elf`.
This skips console packaging. The embedded SPU ELF's `.note.spu_name`
records the output basename, not the build directory.

- `tests/ps3/imports.txt`: the 120 `sysPrxForUser` imports in stub order (the program
  reaches nine: lwmutex create/lock/unlock/trylock/destroy, `sys_process_exit`,
  `sys_ppu_thread_get_id`, `sys_spu_image_import`, `sys_spu_image_close`).
- `tests/ps3/expected.txt`: the text the sample's own headings announce (each section
  says what it expects), not yet a console recording. Where a console run's
  `hello_spu_simd.txt` exists it replaces this file.
- `tests/ps3/lv2-syscalls.md`: the LV2 syscall surface from psdevwiki with relift's
  status for each; the test checks its "modelled" rows against the shim.
