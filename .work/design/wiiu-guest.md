# Wii U guest

Status: design plus the first piece (`guests/wiiu/formats`, the RPX loader). Nothing else exists yet.
Facts here come from public hardware and format documentation and from our own homebrew test builds; no third-party
emulator source is read into the code.

## What a Wii U title is

- CPU: **Espresso**, three PowerPC 750CL-class cores (the Wii's Broadway lineage, 32-bit) at about 1.24 GHz,
  with paired singles, per-core L2 (core 1 larger), SMP-capable cache coherency, and no AltiVec.
- Executable: **RPX** (main program) and **RPL** (libraries), ELF32 big-endian with Cafe OS additions.
- OS: **Cafe OS** on the PPC side (coreinit, gx2, nn_*, sysapp, proc_ui, ...), with IOSU (an ARM
  microkernel on the Starbuck side) providing the services behind IPC: filesystem, network, accounts, ...
- GPU: **Latte**, R700-class (Radeon HD 4000 family design: TeraScale-1, VLIW5 shader units), with an eDRAM
  framebuffer, a GX2 command-processor interface and a legacy Wii-compat (Flipper) block that titles don't use.
- Inputs: relift reads decrypted input only (the rule of 2026-11-13). An `.rpx`/`.rpl` file as an extracted title
  provides it; encrypted NUS/WUP content and `.wua`-style archives are not read (a separate tool converts first,
  same stance as the Switch's NCA). Titles' `code/` folder holds the RPX plus RPLs; `content/` holds assets.

## CPU: how much of the PowerPC work carries over

Everything the lifter needs already exists on branch `ppc` (`cpus/ppc`, profiles Xenon, Gekko, Broadway), generated from
Sail with exact FPSCR and paired singles (`sail/paired.sail`, checked against console records).

| Piece | Reuse |
|---|---|
| Decode + lift of integer/branch/memory/FPU | Broadway profile as is |
| Paired singles (`psq_l/st`, `ps_*`, GQRs) | Broadway's, as is: Espresso keeps the 750CL's paired unit |
| `fres`/`frsqrte` tables, NI mode, FPSCR | Broadway's (same core family); to confirm on Espresso hardware, see Open |
| Guards (`FP_UNKNOWN`), preemption, cut-line rules | unchanged |
| SMP: `lwarx/stwcx.`, `sync/isync/eieio` | present; the runtime must give real atomics across three host threads |
| Differences | an `Espresso` profile: 3 cores (so `mfspr PIR`-style identity per core), the larger/different caches only matter for `dcbz`/cache-control semantics (`dcbz_l` and locked cache are not used by Cafe OS user code as far as we know), HID bits ignored in user mode |

Plan: add `Espresso` as a profile next to `Broadway` in `cpus/ppc` once `ppc` is rebased onto main (not this
branch's job; this branch takes `ppc` as a dependency when it lands). Until then the loader needs no CPU crate.

From `gc-wii` reuse (guests/gc, gpus/flipper, runtime/guests/gc): the PowerPC guest plumbing (big-endian guest memory
access in the runtime, byte-swapped load/store emission, the `rl_ctx` layout for 32 GPRs + 32 FPRs/paired + CR/XER/LR/
CTR/FPSCR/GQR), the analysis passes for PPC (function discovery via call targets and `.eh_frame`-less heuristics, jump
tables), and the GameCube/Wii device-free parts. Flipper's TEV shader generator does **not** carry over: Latte replaces it
with real programmable shaders (below). Wii U also has no DOL; the format crate is new.

Zero interpreted guest instructions (standing goal): all code in an RPX/RPL is lifted ahead of time. Cafe OS loads RPLs
for coreinit/gx2/etc. from the console's own system files; relift **replaces** those (like the Switch runtime replaces
Horizon): the OS libraries are written in the runtime, never lifted from a dump.

## RPX / RPL format

Observed from a wut homebrew RPX (`elf2rpl` output, fixture in `guests/wiiu/formats/tests/fixture`):

- ELF header: class 1, big-endian, OS/ABI `0xCA`, ABI version `0xFE`, `e_type = 0xFE01`, `e_machine = 20` (PowerPC),
  no program headers; the section table is the whole story. Entry is `0x02000000` for the code start.
- Section flag `0x08000000`: the section is **deflated**: a big-endian `u32` of the inflated size, then a zlib stream.
  Applies to nearly every section (text, data, rela, symtab, strtab, shstrtab, import/export). NOBITS (`.bss`) is stored empty.
- Address map (linker-defined): code `0x02000000`, data `0x10000000`, loader sections `0xC0000000`, heap/other areas
  assigned by the OS. `e_flags` 0.
- Special section types: `0x80000001` exports (`.fexports`/`.dexports`: count, a signature word, then `{addr, name offset}` pairs; the
  name offset's top bit marks TLS), `0x80000002` imports (`.fimport_<mod>`/`.dimport_<mod>`: count, signature, the
  module name at offset 8; the symbols are in `.symtab` with `st_shndx` = the import section, one per imported name),
  `0x80000003` the CRC table (one CRC32 per section over its **inflated** bytes, indexed by section number), `0x80000004` the
  file info (version `0xCAFE0402` in the SDKs seen, then reserved text/data/load sizes and alignments, the `r13`/`r2`
  small-data bases, stack size).
- Relocations: `SHT_RELA`, target in `sh_info`, `r_offset` = **address** of the word. Types seen: ADDR32, ADDR16_LO/HA,
  REL24, REL14, EMB_SDA21 (relative to the file-info SDA bases), GHS_REL16_* (in `.eh_frame`/`.rodata` tables), plus
  thread-local `DTPMOD32`/`DTPREL32` which the runtime resolves per thread. Undefined weak symbols
  (`__deregister_frame_info`) resolve to 0; a call to one becomes a no-op.
- Imports: functions are called through code that loads the resolved address (`lis`/`addi`/`lwz` + `mtctr`/`bctrl`)
  rather than a PLT, so the resolver's returned address is a **stub address** inside the runtime's import region.
  relift gives each import a stub that jumps to the runtime's own implementation.

`guests/wiiu/formats` (this commit) implements: parse + inflate + CRC check, symbols, imports, exports, file info,
and `Rpx::load` applying every relocation with a caller-supplied import resolver (returns a relocated `Image` of
segments and the deferred TLS relocations). Not yet: RPL dependency graph (`.fimport_*` from other RPLs rather than
the OS), `.rplcrcs` check against section *file* CRC variants some tools write, address-space layout (`0xC0000000`
loader area, the OS's data area), TLS setup, and a lifted-code entry path.

## OS layer: Cafe OS

relift replaces Cafe OS user-space as a runtime library, per the settled rule for Horizon on the Switch.

- **coreinit** (the base): threads and scheduling (3 cores, per-core run queues, affinity masks; reuse
  `ksched.c`-style per-core run tokens), mutexes/condvars/semaphores/events/message queues/alarms, the memory allocators
  (default heaps, `MEM1`/`MEM2`, expanded/frame/unit heaps), time (`OSGetTime`), cache calls (no-ops with coherent host
  memory), `OSReport`/logging, dynamic loading (`OSDynLoad_Acquire`/`FindExport` over the import tables), filesystem
  (`FS*` against a host directory), exception/context calls, the ISR-less parts only.
- **gx2** (graphics) is the large one: `GX2Init`, context state, draw calls, textures/render targets, shader objects
  (GFD blobs hold the R700 microcode, the vertex/fetch/pixel programs), the swap/vsync/`GX2SwapScanBuffers` timeline.
  This is the GPU path below.
- **proc_ui / sysapp / coreinit foreground**: the foreground/background lifecycle (HOME menu, release/acquire foreground).
  `WHBProc*`/`ProcUI*` calls become runtime state-machine stubs; HOME-menu and quit are runtime features.
- **vpad / padscore / kpad / nsyskbd**: GamePad (a second display, touch, gyro, a camera-less screen), Wii Remote and
  Pro Controller input: maps to relift's input layer, with the GamePad screen as a second surface (the Vulkan
  presenter needs two windows or a split view: a design call for the settings UI mockups).
- **nn::** services (account, act, boss, friends, save, ... ): replaced per game as needed, never pass through; the IOSU IPC
  boundary (`IOS_Open/Ioctl/Ioctlv`) is where the real console crosses to ARM, and the runtime replaces **at the
  library call** (nn_*, FS*, curl/socket), not at IPC, so no IOSU code runs.
- **Audio**: `AX` (a DSP-mixing API: voices, buffers, effects) → a mixer in the runtime; `AXVPB` structures stay guest-visible.
- **Video/AVM, h264, camera, mic**: later, game by game.

What this needs from the shared runtime (not yet present, or Switch-only today):
1. A 32-bit **big-endian guest memory** model over the existing runtime/core (already needed by `gc-wii`; shared).
2. Guest threads on **three cores** with per-core affinity and the scheduling rules (shared with the Switch's ksched).
3. **Import stub regions** with a per-module registry (`coreinit.OSReport` → C function); today's guests use syscalls/SVCs
   instead, so this is new for a library-call ABI. The Windows guest's import handling is the nearest existing design.
4. A **dynamic loader** registry for `OSDynLoad_*` and RPL-to-RPL imports.
5. TLS (DTPMOD/DTPREL) over the PowerPC SysV/EABI small-data model (`r2`/`r13`).
6. A second display surface (GamePad) in the presenter.

## GPU: Latte (R700-class) to Vulkan

- The guest gives the OS **GX2** command streams and state; the GX2 library writes **PM4** packets for the real
  command processor. relift replaces GX2 at the API level (draw/state calls become the GPU module's own commands) and
  does not emulate the PM4 stream, same stance as the Switch (nvn/vk-forwarding).
- Shaders: GFD files embed R7xx **VLIW5/CF-clause microcode** (vertex, geometry, pixel, plus fetch shaders). These
  are translated ahead of time or at the first use to SPIR-V by a `gpus/r700` crate: the ISA is public (AMD R700
  ISA documentation). The same exactness rule as the Switch: bit-exact float semantics by default (R700 flushes
  denormals, has `RECIP_IEEE` vs `RECIP_FF`, `MULADD` vs `MULADD_IEEE`, a clamp bit on results), with a per-game
  native-math setting for speed, settled UI needs an approved mock first.
- Fixed function around the shaders: the eDRAM framebuffer (no read-back needed in most titles), colour/depth buffer formats and
  tilings (the AMD tiling modes, de-tiled on texture upload, a GPU compute pass for speed), alpha test/blend/stencil,
  the rasterizer's quad/rect primitives (`RECTS`, `QUADS`, `LINELOOP`, `LINESTRIP`), geometry-shader/stream-out
  (`GX2SetStreamOut`/ring buffers), the 8 cube/array texture layouts.
- **Shared with Xenon (Xbox 360)**: Xenos is an R600-derived (R500-lineage) unified-shader GPU with VLIW-style ALU +
  fetch clauses and a similar "tile a render target in eDRAM" model. Overlap worth designing once in `gpus/`:
  (a) a **clause-based VLIW decoder framework** (ALU clause, texture-fetch clause, vertex-fetch, export slots, predicate
  stack), (b) the **AMD surface tiling/detiling** routines (different generations, same family of address functions),
  (c) the texture format table (`DXT*`/`BC*`, `R5G6B5`, `A2B10G10R10`, ...), (d) the eDRAM/resolve model, (e) the same
  exactness knobs. Not shared: the ISAs differ in encoding (Xenos shader microcode vs R7xx), the Xbox's memexport,
  and the PM4 variant. So: one shared layer (`gpus/amdcommon`, name provisional) plus `gpus/r700` and `gpus/xenos`.
- Vulkan target: the Switch work already provides the presenter, swapchain at 60 Hz vsync timeline, pipeline cache,
  and shader-compile UI (the approved designs). The Wii U screen sizes: TV 1280x720/1920x1080 and a 854x480 GamePad.

## Order of work

1. (done here) design note + RPX loader with tests on a free-toolchain homebrew fixture.
2. Wire `Espresso` profile after `ppc` lands (decode a whole homebrew `.text` with 0 unknown words as a check).
3. Memory map + big-endian runtime memory; lift the homebrew `hello` and run `main` with coreinit stubs
   (`OSReport`, `OSScreen*`, `WHBProc*`) on the host.
4. GX2 API replacement for a clear-screen then a triangle with a GFD shader (needs `gpus/r700` ISA decode).
5. GamePad second surface; audio; filesystem; more games.

## Done since (lane wiiu-r15)

- The Espresso is `Profile::Broadway`; `guests/wiiu/guest/tests/isa.rs` checks decode against binutils' 750CL
  table (gaps: `lswx`, `stswx` need Sail; the rest of the differences are supervisor or optional).
- `guests/wiiu/guest` lifts an RPX (`program.rs`), `runtime/guests/wiiu` loads it, binds each import to a host
  function and runs it; `tests/run.rs` runs the wut homebrew `log.rpx` headless and matches its OSReport output
  against the same source built for the host.
- The Cafe OS surface and its status: `wiiu-cafeos-coverage.md`.

## Open

- Whether Espresso differs from Broadway in `fres`/`frsqrte`, paired-single rounding or NI behaviour: no source says;
  until a hardware record exists, reuse Broadway's and put any divergence behind a guard like Xenon's `FP_UNKNOWN`.
- Which sections some titles keep compressed with non-zlib schemes (none seen in this fixture).
- How the HOME-menu/foreground lifecycle should look in relift's own UI (needs a mock before building).
