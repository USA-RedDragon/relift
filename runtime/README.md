# relift C runtime

The C half of relift: lifted code links against it. It has three layers,
mirroring the Rust folders (`core/`, `cpus/`, `guests/`):

| Directory | Layer | What it holds |
|---|---|---|
| `core/` | core | Knows no guest OS and no guest CPU. Guest memory reservation and the exact map at the guest page size, with the host page policy of abi.md section 2; its own permission flags (`RL_VM_R`, `RL_VM_W`, `RL_VM_X`) and an opaque per-block guest tag; the SIGSEGV/SIGBUS handler reporting guest addresses; host threads that carry the CPU layer's context; the clock at the guest's tick rate; the device scheduler for guests that drive devices through registers (`core/include/relift/sched.h`: CPU cycle clocks, devices caught up on access, timed events, interrupt lines, `rl_sync` and `rl_io_read`/`rl_io_write`, and an ordered mode in which CPUs agree on the order of their shared accesses, `rl_sched_order`), which runs every guest CPU on a fiber of one host thread (`core/fiber.h`; the stack switch is host-arch assembly in `core/fiber_x86_64_sysv.S`, `core/fiber_x86_64_win.S` and `core/fiber_aarch64.S`; abi.md section 14); unit registration and the dispatch table; logging, configuration and the unknown-call reporter; bundled code mods chosen at start (`core/include/relift/mods.h`: slot swaps and data patches); host input snapshots (`core/include/relift/input.h`) and host windows (`core/include/relift/window.h`: a window backend, its events, and `rl_window_main`, which runs the program on a second host thread while the first runs the backend's event loop). `core/include/relift/abi_core.h` is the CPU-neutral half of the lifted-code contract. |
| `cpus/arm64/` | CPU | The ARM64 lifted-code ABI, `cpus/arm64/include/relift/arm64/abi.h` (it owns `rl_ctx`), and its runtime entries: FPCR, WFE, CNTPCT, `rl_undefined`, `rl_resume`, the dispatch miss entry, register summaries for crash reports, and the CPU descriptor the core allocates contexts from. Not tied to a guest OS. |
| `cpus/sm83/` | CPU | The SM83 (Game Boy CPU) lifted-code ABI, `cpus/sm83/include/relift/sm83/abi.h` (it owns `rl_ctx`: registers, the flag byte, IME and the EI delay, the `rl_time` clock), and its runtime entries: `rl_undefined`, `rl_trap`, EI/DI/RETI/HALT, the interrupt entry and return hooks (`rl_sm83_attach`), the thread entry `rl_sm83_run`, register summaries for crash reports and the CPU descriptor. It reads the machine's interrupt request and enable state through a callback table, so it names no console. |
| `guests/switch/` | guest | The Horizon kernel (handle table, events, threads, memory, shared and transfer memory, mutexes, condition variables, the address arbiter), `rl_svc`, IPC (HIPC, CMIF with domains, TIPC), `sm:` and the service registry; the NPDM-driven layout; the guest descriptor and the translation between Horizon's permission bits and the core's. |
| `cpus/arm32/` | CPU | The ARMv4T (ARM7TDMI) lifted-code ABI, `cpus/arm32/include/relift/arm32/abi.h` (it owns `rl_ctx`: r0 to r14, the CPSR in parts, the SPSRs and banked registers in relift-cpu-arm32's slot order, the `rl_time` clock, the code fetch wait table and the return address stack of lifted calls), and its runtime entries: the CPSR and mode bank swaps, exception entry and return, the I bit's interrupt mask over scheduler lines (`rl_arm32_set_lines`), the run loop with redirects, nested guest calls, register summaries for crash reports and the CPU descriptor; and the ARM946E-S system control coprocessor of the ARMv5TE profile (`cp15.h`: the registers lifted MCR and MRC reach by key, the TCM areas and the protection regions, what each write changed). It names no console. |
| `guests/gb/` | guest | The Game Boy and Game Boy Color memory map over the core alone (the SM83 layer sits above it, and `guests/gb/exact` joins them): cartridge ROM and RAM behind the memory bank controllers (none, MBC1 with multicart wiring, MBC2, MBC3 with its clock, MBC5 with rumble), video RAM and work RAM banks, echo RAM, OAM, high RAM, battery saves to a host file, and the I/O registers routed to scheduler device slots (`rl_gb_attach`; a slot without a device gets a register-file stub). `postboot.c` holds the registers and I/O defaults each hardware revision hands a cartridge. `gbdev.c` binds the picture, sound, timer, serial, joypad and DMA devices of rustyboi-core to the seven slots, in the exact per-instruction-boundary mode, through the Rust static library in `guests/gb/devices` (`rl_gb_set_bus` hands it the memory too; it is built apart from the C runtime, see `make gbdev-lockstep`). |
| `cpus/mips/` | CPU | The VR4300 (Nintendo 64 CPU) lifted-code ABI, `cpus/mips/include/relift/mips/abi.h` (it owns `rl_ctx`: the general registers, HI and LO, the FPU registers, FCR31 and the CP0 registers in relift-cpu-mips's slot order (`RL_MIPS_SLOTS`, checked by `cpus/mips/tests/ctx_layout.rs`), the `rl_time` clock, the 32-entry TLB and the return address stack of lifted calls), and its runtime entries: exception entry with the VR4300 vectors and ERET, interrupts over the IP bits, Count and Compare from the cycle clock, Random, the TLB instructions and address translation per segment and mode, the FPU slow path (a soft float with the four rounding modes and the VR4300 rules for unimplemented operations, flush to zero and the enables; rules ported from ares, provenance in `fpu.c`), the fast path's FCR31 intrinsics, the CACHE hook, the guard slow paths, the run loop with redirects and the CPU descriptor. It names no console. `mips_fpu_cases` runs COP1 instructions through the slow path for `relift-check --oracle ares lift --c-slow-path`. `cpus/mips/README.md` notes what an R3000A (PlayStation CPU) layer would add. |
| `guests/gba/` | guest | The Game Boy Advance machine (`gba.h`): the memory map with its mirrors, 8-bit write rules and open bus; per-region wait states from WAITCNT and the memory control register with Game Pak bursts and the prefetch buffer; the interrupt controller with its one- and two-cycle delays; HALTCNT (through the BIOS); four timers; four DMA channels; and the display timing (VCOUNT, DISPSTAT, VBlank, HBlank and VCOUNT match), all as devices and events on the scheduler. The ARMv4T layer reports its bus traffic through `rl_gba_load` and `rl_gba_store` (`run/`). The picture unit (`ppu/`: backgrounds, sprites, windows, blending, ported from ares and compared with the NanoBoyAdvance oracle on generated scenes, `check/gba-ppu`) runs as the machine's picture slot device and presents each frame through the window layer. The sound and serial units are register stubs unless a device is supplied. The keypad reads the `p1` port of `rl_gba_ports` (KEYINPUT, KEYCNT and its interrupt). The cartridge backup is SRAM, Flash 64 or 128 KiB (Atmel, Panasonic, Macronix, SST and Sanyo command sets, optional busy time) or EEPROM 512 B or 8 KiB on the DMA3 bit stream, found from the ROM's library string (`rl_gba_save_detect`) and kept as a raw `.sav` that other emulators and flash carts read, written atomically (`rl_gba_save_write`, `rl_gba_save_path` with the `save.dir` setting). Provenance: `NOTICE`. The high-level BIOS (`bios/`, no BIOS image) covers the SWIs 0x00-0x1F and 0x25-0x27 except the sound driver calls, with the results, side registers, written memory and stack frames of the console's BIOS. It also has the IRQ stub at 0x18, the post-boot state and the BIOS region's read values, with approximate cycle costs fitted to console records. Its memory goes through `rl_gba_bus` (`rl_gba_bios_bus` for the machine). `run/` calls `rl_gba_swi` at a SWI and `rl_gba_bios_irq_entry`/`_return` at IRQ entry and at 0x138. Provenance per function: `bios/NOTICE`. |
| `guests/n64/` | guest | The Nintendo 64 machine (`n64.h`): the physical memory map (RDRAM, the RCP registers, the cartridge domains, PIF RAM); MI's interrupt mask and pending bits on scheduler line 2 (the CPU's IP2); the RI and RDRAM registers; PI with both domains' timing, DMA in both directions in ares' block shape and duration, its status and interrupt; the SP registers with DMA to DMEM and IMEM and the semaphore (the RSP does not run yet: a start halts it at once and is counted); VI with its line counter, field and leap pattern, the interrupt at `VI_V_INTR` and a raw scan-out of RGBA5551 or RGBA8888 framebuffers; AI and SI as register stubs (SI DMA moves PIF RAM and raises its interrupt); the high-level boot per boot variant (`rl_n64_boot`: the first MiB at the entry point, the header in DMEM, PI timing from the header, the RI registers and the RDRAM size word at `0x80000318`, `0x800003F0` for 6105; no boot code runs); and the code binding (`code.c`): every lifted run's dispatch slots hold the run layer's entry check until its bytes in RDRAM hash to the run's hash, a DMA into RDRAM or an instruction cache invalidation puts the check back, an entry no run matches is missed code. Provenance: `NOTICE`. |
| `guests/n64/run/` | guest | The program lifted Nintendo 64 code runs in (`librelift_n64_run.a`; a game links it through `relift build`): the machine under the VR4300 layer, device accesses through the machine, the timer event at Compare, the CP0 sync point, the cache hook, the post-boot registers, and `n64main.c`, the program: window or headless, PNG framebuffer dumps, the framebuffer hash and a register and RDRAM report at `--frames N`, `--dump` of RDRAM, `--stats`. |
| `guests/gba/run/` | guest | The program lifted Game Boy Advance code runs in (`librelift_gba_run.a`; a game links it through `relift build`): the machine under the ARMv4T layer, data accesses through the bus, SWI through the HLE BIOS, IRQs through the BIOS stub, the post-boot state, and `gbamain.c`, the program: window or headless, PNG frame dumps, the frame hash and a register and memory report at `--frames N`, and the backup file. |
| `guests/sms/` | guest | The Sega Master System and Game Gear machine, as catch-up devices ported from ares. The machine (`sms.h`): the memory map, the Sega (with cartridge RAM), Codemasters and Korean mappers, the memory control port, the I/O ports, the gamepad with its direction latches, the Game Gear's ports, start button and Master System mode, the pause NMI, the TH latch of the H counter, the FM unit and its audio control port on a Japanese Master System, and the timeline: CPU T-states map to VDP counts with ares' integer clock steps, so a port access sees exactly the VDP work ares has done by then, and the next interrupt or frame edge is known in T-states. The SN76489 sound chip (`psg.h`): three tones, noise with a 16-bit shift register, the Game Gear stereo port, one sample per 16 CPU clocks made by catch-up and drained by the caller, save and restore, checked sample for sample against ares (`check/oracle/ares/psg-compare.py`). The VDP (`vdp.h`): the control and data ports, VRAM and CRAM (6-bit, or 12-bit through the Game Gear's latch), the V and H counters, the line and frame interrupts with the position of the next one, mode 4 at 192, 224 and 240 lines, the TMS9918 graphics modes 1 and 2, sprites, and the picture as VDP colours. The SG-1000's TMS9918A (`tms9918.h`): the ports, the frame interrupt at line 192, graphics 1 and 2, text and multicolor modes, four sprites per line, the fixed palette, run by the machine as an SG-1000: a linear cartridge, 1 KiB of RAM, the TMS9918A and pad ports. The YM2413 FM unit (`ym2413.h`): nine voices or six and the rhythm sounds, one sample per 72 CPU clocks by catch-up, its tables precomputed so every host gets the same samples, checked sample for sample against ares (`check/oracle/ares/ym2413-compare.py`). The mix (`audio.h`): the PSG and the FM unit, muted as the audio control port says, resampled to the host rate by an integer box filter and DC-blocked, the same frames on every host. Provenance: `NOTICE`. |
| `guests/sms/run/` | guest | The program lifted Master System and Game Gear code runs in (`librelift_sms_run.a`): the machine under the Z80 layer with every bus and port access through it (`relift/sms/run.h`), the instruction boundary at every sync point with the NMI and INT entries, HALT as NOP cycles up to the next event, dispatch by the bank each slot shows and by the bytes in work RAM, a shadow stack of host frames that sends a return elsewhere, or into a remapped slot or rewritten RAM, back to the run loop, and the stop report at the first instruction with no lifted body (there is no interpreter). `smsmain.c` is the program: window or headless, the input script, frame CRCs, per-frame state hashes, raw and PNG frames, the sound to the host output (frames paced on its queue) or a WAV, and an instruction log in the form of the ares oracle's. |
| `guests/nds/` | guest | The Nintendo DS machine (`nds.h`) over the core and the ARM32 layer: the ARM9 and ARM7 memory maps with their mirrors, the shared work RAM halves that WRAMCNT gives each CPU (WRAMSTAT on the ARM7), the ARM7's own work RAM, the ARM9's TCMs placed by its CP15 registers (`cpus/arm32/cp15.h`, ITCM over DTCM, load mode), palette, video RAM and OAM as plain storage, both BIOS regions as stubs with no image, the GBA slot's open bus, the I/O registers of each CPU (the interrupt controller with IME, IE and IF acknowledged by writing 1; IPCSYNC with its remote IRQ; the two 16-word IPC FIFOs with their error and enable bits and edge-triggered send-empty and receive-not-empty IRQs; four timers per CPU counting bus cycles with prescalers, count-up and overflow IRQs; the ARM9's division unit (32/32, 64/32 and 64/64 with GBATEK's division by zero and overflow results) and square root unit with their busy times; EXMEMCNT, VRAMCNT, POSTFLG, HALTCNT; register files for the rest) and GBATEK's access costs per CPU, region, width and sequence, with main RAM serving one CPU at a time. One tick is half a bus cycle (ARM9 cycle 1, ARM7 cycle 2). Provenance: `NOTICE`. Both CPUs run on fibers of one host thread in the scheduler's ordered mode (`order.c`): every shared access (I/O, shared work RAM, main RAM, the GBA slot, the ARM7's video RAM window) waits until the other CPU is past it in the order (tick, then the CPU EXMEMCNT bit 15 favors), HALT takes a CPU out of the order until IE & IF wakes it, and interrupts arrive at block boundaries (`rl_nds_irq_poll`). |
| `guests/gb/exact/` | guest | The exact mode lifted Game Boy code runs in (`librelift_gb_exact.a`; a game links it through `relift build`). The device library owns the bus and the instruction boundary: `rl_gb_sync` closes each lifted instruction and opens the next, a shadow stack of the host frames sends a return elsewhere or a bank switch under a direct transfer back to the run loop, and code with no lifted function runs on the library's CPU (`rl_sm83_set_miss`). `gbmain.c` is the program: window or headless, the joypad through the port tables, sound through the audio layer (`--wav` records it), battery saves, PNG frame dumps, corpus case grading (`--case`) and the lockstep check (`--check`); `--help` lists its options. |
| `host/` | host | Optional backends for the core's interfaces: SDL3 audio output and libopus decoding (`core/include/relift/audio.h`), built only with `AUDIO=real`; SDL3 windows, Vulkan surfaces and input (`core/include/relift/window.h`, `input.h`), built only with `VIDEO=sdl3`; VP9 decoding through libvpx (`core/include/relift/video.h`, `host/vp9_libvpx.c`), which `relift build` compiles from the pinned libvpx source it fetches into its cache, with the generic (plain C) configuration in `host/vpx/`; AV1 decoding through dav1d (`host/av1_dav1d.c`), compiled the same way from the pinned dav1d source, with its configuration and license notice in `host/dav1d/`. SDL3 runs the same code on Linux, macOS and Windows; Linux (X11 and Wayland) and macOS have been run. |
| `gpuapi/` | gpuapi | GPU-API forwarding shared by guests: Vulkan (guest-neutral, `vk/`), OpenGL, GLX and EGL for an i386 guest, generated by `relift-vkgen` from the pinned Khronos registries, with the i386 core and the hand-written pieces (see its README). |
| `guests/switch/vk/` | guest | The Switch side of Vulkan forwarding: the console driver's reported values (`vk_switch.c`), its queue family, `VK_NN_vi_surface` and the nn::vi window. |
| `charter/` | | The check that core names no guest and no CPU (`make charter`) |
| `tools/gdb/` | | `relift_frames.py`, a gdb frame filter that shows lifted functions by their guest names, the `relift-fibers` and `relift-fiber-bt` commands for parked guest CPUs, and their test (`make gdb-test`) |

Each layer sees only its own headers and those of the layers below it; core
sees no CPU or guest header. The contract is explained in `../docs/abi.md`.

## Build and test

relift drives real builds. For work on the runtime itself:

```sh
make -C runtime -j2 test                     # clang, host target, into runtime/build/host
make -C runtime -j2 CC="zig cc" AR="zig ar" TARGET=aarch64-macos BUILD=build/mac
make -C runtime charter                      # python3, standard library only
make -C runtime -j2 AUDIO=real BUILD=build/audio test   # also builds host/ (pkg-config: sdl3 opus)
make -C runtime -j2 VIDEO=sdl3 BUILD=build/video test   # also builds the SDL3 window backend (pkg-config: sdl3)
make -C runtime gdb-test                     # skips when gdb is missing
make -C runtime sched-bench                  # device scheduler microbenchmark
make -C runtime -j2 CC="zig cc" AR="zig ar" TARGET=x86_64-windows-gnu BUILD=build/win portable
```

`relift build` links `gpuapi/vk` and `guests/switch/vk` into every Switch game. It also links `host/window_sdl3.c` when it finds SDL3: `RELIFT_SDL3_DIR` (a directory with `include/` and `lib/`), else `<cache>/sdk/sdl3/<arch>-<os>/` (where the pinned prebuilt is unpacked), else `pkg-config sdl3`. Without SDL3 it prints one line and builds headless. On macOS it links MoltenVK directly (`-DRL_VULKAN_LINKED`, no Vulkan loader): `RELIFT_MOLTENVK_DIR` (a directory with `lib/libMoltenVK.dylib`), else `<cache>/sdk/moltenvk/<arch>-<os>/`, else Homebrew's `molten-vk`; `make` does the same with `MOLTENVK_DIR`.

Android builds need API level 30 or newer (`memfd_create`; the build stops with a message below that) and no `-lpthread`, which bionic does not have:

```sh
NDK=$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin
make -C runtime -j2 CC=$NDK/aarch64-linux-android30-clang AR=$NDK/llvm-ar BUILD=build/android all
```

`runtime/tools/cross/gbcross.py --target <windows-x64|windows-arm64|android-arm64|android-x64|macos-x64|macos-arm64|ios-arm64|ios-sim-arm64> --relift BIN --work DIR [--run]` cross-builds the runtime and a generated Game Boy test program for one target (zig 0.17.1 or llvm-mingw for Windows, the NDK found through `ANDROID_NDK_HOME`, `ANDROID_NDK_ROOT` or the SDK's `ndk-bundle` and newest `ndk/<version>` for Android, Xcode for Apple targets), runs `release_guard.py` on the result (no hot-load, no `dlopen` or `LoadLibrary` outside `hostlib.c`, no executable memory, no writable and executable segment) and with `--run` runs the program (wine, adb or locally). A missing tool stops the run and names what to install. The `Cross` workflow runs it for Windows x86-64, Android arm64, macOS x86-64 and iOS.

`portable` builds only `crash_test`, `fiber_tests` and `sched_bench`,
which link the host-portable part of the core (crash handler, fibers,
scheduler), so they build for Windows (x86-64 and arm64), where the rest
of the core is not ported yet; copy the `.exe` files over and run them.

The build makes one archive per layer (`librelift_core.a`,
`librelift_arm64.a`, `librelift_sm83.a`, `librelift_switch.a`, `librelift_switch_vk.a`, `librelift_arm32.a`, `librelift_mips.a`, `librelift_gb.a`, `librelift_gba.a`, `librelift_gb_exact.a`, `librelift_gba_run.a`, `librelift_n64.a`, `librelift_n64_run.a`, `librelift_sms.a`, `librelift_nds.a`), the whole runtime as
`librelift_rt.a` and `librelift_rt.so` (or `.dylib`) built with
`RL_BUILDING_RUNTIME`, and one test binary per layer, each linking only its
layer and the ones below:

- `core_tests`: the core alone, against a fake guest and CPU (8 KiB pages,
  a 32-bit address space, a 40.5 MHz clock, big-endian data, a 2-byte code
  granule);
- `arm64_tests`: the A64 layer over the core, with a test guest that is no OS;
- `sm83_tests`: the SM83 layer over the core and the device scheduler, with a synthetic interrupt controller and timer;
- `switch_tests`: the Switch guest, driven through `rl_ctx` and `rl_svc` the
  way lifted code does;
- `arm32_tests`: the ARMv4T layer over the core with hand-written lifted
  functions: banks, exceptions, the I bit's mask, frames and redirects; and
  the CP15 registers with an SDK-style start-up sequence;
- `mips_tests`: the VR4300 layer over the core with hand-written lifted
  functions: the slot layout, exception entry, vectors and ERET, interrupt
  masking, Count and Compare, Random, the TLB and translation, the guard slow
  paths, frames and redirects; and the FPU slow path on special values,
  known answers recorded on ares, rounding modes, enables and flush, with the
  soft float against the host on random operands;
- `sms_tests`: the SN76489: registers, tone and noise, catch-up timing, stereo,
  buffer, save states, and a fixed script against the ares hash; the VDP:
  ports, CRAM, the counters, both interrupts and their predicted positions,
  the frame edge and a mode 4 tile; the machine: the three mappers, cartridge
  RAM, the memory control port, the controller ports, the Game Gear start
  button, the pause NMI, the TH latch, the FM ports and the timeline, and the SG-1000 map and ports; the mix: a second of clocks is a second of frames in any pieces, a
  tone's pitch, FM unmuted and muted; the TMS9918A: the control port, the frame interrupt and its
  prediction, graphics 1 and text pixels, a sprite; the YM2413: reset, timing, key on and a
  fixed script against the ares hash. `sms_ym2413_script` runs a script for
  the comparison with ares. `sms_psg_script`
  runs a script for the comparison with ares.
- `gba_run_tests`: the ARMv4T layer on the GBA machine: bus costs, the
  prefetch flag, IRQ entry and return, VBlankIntrWait;
- `n64_tests`: the N64 machine over the core: the memory map, MI, PI DMA and
  its duration, SP DMA, VI's lines and interrupt, the scan-out and the
  boot, on synthetic ROMs;
- `n64_run_tests`: the VR4300 layer on the N64 machine with hand-written
  lifted functions: the boot registers, binding by hash at the first entry,
  changed bytes as missed code, the cache invalidation and a VI interrupt at
  a sync point;
- `gb_tests`: the Game Boy memory map over the core, with synthetic cartridges,
  a fake time source for the clock and probe devices on the scheduler;
- `gba_tests`: the GBA machine and its BIOS. The tests cover the memory map and
  devices; 365 bus timing records from the console (`tests/console_timing.h`,
  `tests/test_bus_console.c`)
  replayed as bus activity; and timers, interrupts, DMA and display timing
  compared tick by tick against the NanoBoyAdvance oracle (`check/oracle/nba`;
  skipped without the binary), as are the keypad and the SRAM, Flash and EEPROM
  command streams. The picture unit runs hand-built scenes and a generated scene set (`check/gba-ppu`) against the oracle's frame hash. The BIOS is checked against the console's
  results for Div, DivArm, Sqrt, ArcTan and ArcTan2 (`tests/vectors_math.h`)
  and hand-built inputs for the others;
- `nds_tests`: the Nintendo DS machine over the core and the ARM32 layer:
  both memory maps, the shared work RAM banks, the TCMs from CP15, the BIOS
  stubs, the system registers, the interrupt controllers, IPCSYNC and the
  IPC FIFOs, the timers, the division and square root unit, the cost table
  and main RAM contention; and the two CPUs on
  their fibers in the scheduler's ordered mode with hand-written lifted-style
  cores (`test_q3.c`, the q3 scenarios of spike 20-nds: FIFO ping-pong, a
  shared work RAM hand-over, a racy main RAM flag, an IPCSYNC IRQ to a
  halted or busy ARM7 and main RAM contention), each matched against a
  per-instruction lockstep run of the same machine;
- `gb_lockstep` (`make GBDEV_LIB=<librelift_gb_devices.a> gbdev-lockstep GBDEV_ROMS=...`):
  runs ROMs through the slot devices with C instruction bodies and through
  rustyboi's own CPU, comparing registers and dots after every instruction
  and the frame and device state every frame; it needs the Rust library and
  ROMs, so it is not part of `make test`;
- `switch_vk_tests`: the Vulkan forwarding layer through guest structs, thunks and a host Vulkan driver (skipped without one unless `RELIFT_VK_REQUIRE` is set);
- `crash_test`: the crash handler alone (`core/crash.c` and its host-OS
  part), with hand-written lifted functions in a function map that make a
  wild guest store, run an illegal instruction or crash in host code; it
  runs each case as a child and checks the report, including a fault on a
  fiber (the report names the guest CPU) and a fiber's stack overflow
  (guard page on POSIX, STATUS_STACK_OVERFLOW on Windows). It links only
  the crash handler and the fibers, so it also builds on Windows
  (`make portable`);
- `fiber_tests`: the fibers and the scheduler on them, also on Windows:
  registers across switches, a ring of fibers, `longjmp` inside a fiber,
  the Windows TEB stack fields, the FP mode check at a hand-over, and two
  guest CPUs handing the run back and forth repeatably.

`<binary> [substring...]` runs the tests whose names contain a substring;
each test runs in its own process (a fork, or on Apple hosts a new process,
since a forked child cannot reach Metal's shader compiler). `RELIFT_TEST_NOFORK=1`
runs them in one process for a debugger.

## Guest names in gdb

Lifted functions carry C identifiers that are Itanium names inside the
`guest` namespace (`_ZN5guest4main3fooEv`), which lldb, perf and
`addr2line -C` show as `guest::main::foo()`. gdb does not demangle the name
of a function from a C compilation unit, so `bt` shows the raw identifier
unless the frame filter is loaded:

```text
(gdb) source runtime/tools/gdb/relift_frames.py
(gdb) bt
#0  guest::main::foo() () at frames.c:16
(gdb) relift-guest-name _ZN5guest4main3fooEv
guest::main::foo()
(gdb) relift-fibers
#0  guest CPU 0    running      stack 0x7ffff5e00000-0x7ffff6e00000
#1  guest CPU 1    parked       stack 0x7ffff4c00000-0x7ffff5c00000
(gdb) relift-fiber-bt 1
```

`bt` shows only the running fiber. `relift-fibers` lists every live fiber
(each guest CPU of the device scheduler has one) and `relift-fiber-bt N`
backtraces a parked one from the registers its switch saved (x86-64
System V and AArch64 hosts).

## The charter

`charter/check.py` fails when anything under `core/` includes a header of
`cpus/` or `guests/`, or spells a word of its denylist (Horizon, svc, NPDM,
`nn::`, the console's name, Horizon kernel and IPC names, ARM64 system
registers and instruction names, guest register reads, a fixed 4 KiB page,
the 19.2 MHz counter, the 36 and 39-bit widths). `charter/allow.txt` lists the
allowed (file, rule) pairs with a reason each, for host words such as the
arm64 host pc in the fault handler and the fiber switch for 64-bit Arm
hosts (`core/fiber_aarch64.S`, host registers only); an entry that no longer matches fails the
check. Presence controls keep an empty walk or a broken rule from passing: the
include rule must reject includes in `guests/switch` and `cpus/arm64`, every
rule must match its own sample, and the denylist must hit files there.

## Shader table compile check

`relift shaders <build or table dir> --check-compile` makes every program of a Switch 2 shader table on this machine's Vulkan device, outside any game, through the launch warm-up's own path (`nvn_warm_check` in `guests/switch/nvn/nvn_warm.c`: the same module patching, layouts, specialization constants and library state), and names each program the driver crashes on, hangs on or refuses. The runtime's tool is `runtime/guests/switch/nvn/tools/compile_check.c` (`make -C runtime compile-check`, built into `$BUILD/relift_compile_check`; the subcommand builds it on first use under its work folder).

It runs over chunks of the table in child processes, so a driver crash takes down a child, not the run. Each child keeps a shared state file; when one dies or makes no progress for `--timeout` seconds, the programs it had started are the suspects and each is made alone in a fresh child, which names the one that kills it. Output lines read `crash|hang|refused: program <key> (table index N, <stage>) <reason>; spirv <path>`; the SPIR-V of every named program is written to `<work>/spv/<key>.spv` and the list to `<work>/report.txt`. It also says whether the table's `device.json` (or `--device FILE`) equals this device's. Exit status: 0 all made, 1 some not, 2 usage error.

`relift_compile_check TABLE_DIR --one KEY` makes the one program whose key starts with KEY, in this process, and prints its compile time and peak resident memory (VmHWM); the library of a fragment program is made with `VK_KHR_pipeline_executable_properties` statistics captured and logged (instruction count, MOV and spill counts: STP and LDP, scratch loads and stores), so it measures what one shader costs a driver. On a phone: push the binary, libadrenotools.so, libhook_impl.so and libmain_hook.so to one folder, set `LD_LIBRARY_PATH` to it, `RELIFT_GPU_DRIVER=<package>`, `RELIFT_GPU_DRIVERS=<folder of packages>` and `HOME`.

Options: `--device FILE`, `--work DIR` (default `compile-check-work`), `--children N` (`relift shaders`) or `--jobs N` (the tool) children at once (default 4), `--threads N` compile threads per child (default 1; the warm-up runs one per processor, so a crash that needs concurrent compiles needs this), `--chunk N` programs per child (default 64), `--timeout S` (default 180). Compute programs the warm-up makes only with a workgroup size a game gives are not made. `relift_compile_check --self-test` plants a table with a module that is not SPIR-V and a program that crashes and one that hangs (`RELIFT_COMPILE_CHECK_FAULT=<index>:crash|hang`) and checks all are named, then the recorded half below with a planted keys file; exit 77 without Vulkan.

`--recorded FILE` makes the pipelines a game's launches recorded instead of the table's programs: `FILE` is a `pipeline-keys.bin` from a pipeline cache folder (`<cache>/<driver uuid>/pipeline-keys.bin`), and each record goes through the warm-up's own path for records (`nvn_warm_check_recorded`, `make_recorded`), with the stages, fixed state and specialization constants the game used and the stage the record names. A table check looks every program up by its translation's own entry point, so it cannot see a record the driver refuses: Ocarina's launches recorded 45 task and mesh programs as vertex programs, which the driver refused at every launch (VkResult -13) while the table check passed. Lines read `refused: record N (<kind>; program <key>, translated as <stage>) <reason>`; the run says whether the records were made on this device and driver (a launch reads only such a file) or another. Records whose programs are missing from the table are reported as refused with that reason.

## Settings

Run-time settings are typed keys declared with `rl_settings_declare`
(`core/include/relift/settings.h`): bool, int and float with a range and a
step, enum, string and key binding. The runtime declares `video`, `language`,
`video.frame_cap`, `video.gpu_driver`, `gpu.math`, `gpu.clock_floor`, `gpu.clock_hold`, `gpu.compress_textures`, `video.auto_resolution`, `picture.upscale_lod_bias`, `video.low_latency`, `audio.pad_volume`, `audio.pad_sync`, `audio.pad_output`, `audio.source_trace`, `input.rumble_strength`, `video.render_resolution`, `picture.aa`, `picture.aa_quality`, `picture.colour_vision`, `picture.grade`, `picture.filter`, `overlay.fps`, `overlay.fps_corner` and `overlay.fps_resolution` and `control.socket`; the Switch
layer declares `save.dir`, `vk.device`, `vk.keep_attachments`, `vk.decode_bc`,
`kernel.layout` and `system.console_mode`; the Game
Boy layer declares `video.gb_color_correction`; the Nintendo DS layer
declares `save.dir`, `save.type`, `video.nds_layout`, `video.nds_displays`,
`video.nds_integer_scale` and `video.nds_lcd_response`; a game adds its own from the
`[settings]` tables of relift.toml. Precedence, last wins:

1. the declared default;
2. `<user folder>/settings.json`, read only when the program names an app with
   `rl_settings_set_app` and no `--relift-settings` flag is given;
3. each `--relift-settings <file>` (a flat JSON object), in order;
4. each `--relift-set key=value`, in order, whatever its place among the files;
5. the key's environment variable, when it has one (`RELIFT_VIDEO`,
   `RELIFT_PICTURE_FILTER`, `RELIFT_UPSCALER`, `RELIFT_UPSCALE_QUALITY`, `RELIFT_DLSS_MODEL`, `RELIFT_PROFILE`, `RELIFT_TAA_SHARPNESS`, `RELIFT_SAVE`, `RELIFT_VK_DEVICE`, `RELIFT_VK_KEEP_ATTACHMENTS`,
   `RELIFT_GB_COLOR_CORRECTION`, `RELIFT_NDS_LAYOUT`, `RELIFT_NDS_DISPLAYS`,
   `RELIFT_NDS_INTEGER_SCALE`).

See [Vulkan vendor upscalers](VENDOR_UPSCALERS.md) for `picture.upscaler=xess`
or `fsr4`, the user-supplied libraries, GPU support and fallback reporting.

Unknown keys, values of the wrong type or outside the range, and unreadable
files warn and are skipped; they never stop a run. The user folder is
`$XDG_DATA_HOME/<app>` or `~/.local/share/<app>` on Linux, `~/Library/Application
Support/<app>` on macOS and `%APPDATA%\<app>` on Windows. Without `save.dir`, a
program that names an app keeps saves in `<user folder>/save`; otherwise
`./save`.

## Environment switches

| Variable | Effect |
|---|---|
| `RELIFT_NVN_MOVE_RECORDING=0` | Copy even large command recordings into new storage at EndRecording. By default dense recordings of 1024 through 16384 commands transfer their storage to the handle until its final replay reference drops. |
| `RELIFT_TRACE_OS=1` | The guest layer logs every guest OS call and service request with arguments, result and time (Switch: every svc and IPC command) |
| `RELIFT_STRICT=1` | Stop on an unknown guest OS call or service command instead of returning an error; fail a Vulkan device or call that goes past a host limit below the Switch's (see `gpuapi/vk/README.md`) |
| `RELIFT_AUDIO=null` | In an `AUDIO=real` build, play through the null output (drains in real time, no sound) |
| `RELIFT_LANGUAGE=<name or locale>` | The `language` setting: the language of the game's window title, a Switch language name (`French`) or a locale (`ja`, `fr_CA`). Unset: the host's language list. The title and the window icon come from the identity the program registers (`relift/appinfo.h`); a program that registers none keeps the title its code passes and has no icon |
| `RELIFT_VIDEO=headless\|sdl3\|offscreen` | The `video` setting (an environment variable beats the flags). Window backend. Unset: SDL3 when the runtime was built with `VIDEO=sdl3` and a display exists (`WAYLAND_DISPLAY` or `DISPLAY` on Linux, always on macOS and Windows), headless otherwise. `headless` (or `none`) opens no window. `offscreen` opens one window with a virtual display (see `RELIFT_OFFSCREEN_HZ`). `sdl3` skips the display check; it still falls back to headless when SDL cannot start, or when the runtime has no SDL3. A program without Vulkan symbols opens no backend whatever this says |
| `RELIFT_OVERLAY_FPS=off\|rate\|time\|graph` | The `overlay.fps` setting (live, every game): a card in a corner of the window (`overlay.fps_corner`: `top_right` default, `top_left`, `bottom_right`, `bottom_left`) drawn over the picture by the runtime (`core/fps.c`, laid over the menu or the on-screen controller in the window's one overlay), not in screenshots of the game. `rate`: the frames per second over the last 60 guest frames; `time`: adds the frame time's median and the slowest 1% (its 99th percentile); `graph`: adds the last 240 frame times with the cap's line (`video.frame_cap`, else 60) and the parts of the frame a guest layer reports (`rl_fps_part`; the Switch layer's GPU work and waiting while `gpu.profile` is on). `overlay.fps_resolution` adds the lines a guest layer reports with `rl_fps_render`: the size the 3D is drawn at, what upscales it and the size it gives (the Switch layer reports its upscaler stage). `relift/fps.h` |
| `RELIFT_PICTURE_GRADE=off\|warm\|cool` | The `picture.grade` setting: a colour grade pass (`core/shaders/grade.comp`, `relift/grade.h`) in the core picture pipeline, after anti-aliasing and before the colour vision correction, run for every game. `warm` and `cool` tint the window's picture; a game's mods supply their own looks with `rl_grade_ask` (exposure with a shoulder, levels, lift, gain, gamma, contrast, a film curve, saturation, vibrance, sharpening), which wins over the setting for as long as it is asked every 30 frames. Matches a C reference exactly on llvmpipe. Off (default): the picture is untouched |
| `RELIFT_PICTURE_FILTER=default\|integer\|nearest\|sharp_bilinear` | The `picture.filter` setting: how every window (the main one and those on other displays) scales and samples the picture, on the GPU. `default`: fill the window with the picture's shape kept, bars only for what is left over (whole multiples where a guest setting such as `video.nds_integer_scale` asks), sampled nearest at whole multiples, sharp bilinear above 2x when the scale is not whole, and bilinear below 2x (the rule is in [the usage guide](../docs/guides/usage.md#picture-scaling)); `integer`: whole multiples only, nearest; `nearest`: fill the window, nearest (uneven pixels); `sharp_bilinear`: fill the window from a nearest prescale by the largest whole multiple, then bilinear, so pixels stay even and only their edges blend |
| `RELIFT_PRESENT_MODE=auto\|fifo\|relaxed\|latest_ready\|mailbox\|immediate` | The `video.present_mode` setting: the present mode of every swapchain the core presenter and the Switch Vulkan layer make. `auto` (default): FIFO for the Switch layer, MAILBOX where the surface has it for the core presenter. A mode the surface lacks falls back to `auto`. `relaxed` and `latest_ready` show a late frame as it arrives, which a variable refresh display follows |
| `RELIFT_FRAME_CAP=<20 to 480>` | The `video.frame_cap` setting: the rate, in frames a second, of the display a guest paces its frames to. 60 (default) is the console's. The Switch layer runs its vi vsync timeline at this rate, which drives `GetDisplayVsyncEvent`, the swapchain present pacing and the NVN present intervals, so a game can present faster than 60. A game made for 60 then runs its game logic too fast: raise it only with a mod that follows the measured frame time (`rl_frame_seconds`, `relift/frame.h`). Hooks read the frame time lock-free |
| `RELIFT_FRAME_GENERATION_METHOD=auto\|fsr3\|dlssg\|adreno` | `video.frame_generation_method` chooses the algorithm independently of the multiplier. The menu keeps unavailable methods visible and explains what is missing. |
| `RELIFT_SHARPENING=off\|cas\|rcas`, `RELIFT_SHARPNESS=<0 to 100>` | `picture.sharpening` and `picture.sharpness` control a separate final sharpening pass. The TAA and FSR 1 stages also have their own RCAS passes. |
| `RELIFT_FRAME_GENERATION=off\|auto\|2x\|3x\|4x\|5x\|6x\|7x\|8x` | The `video.frame_generation` setting (Graphics page, changes at once): frames the window's presenter shows between two of the game's own (`core/framegen.c`). At each upscaler call that has motion (the game's motion vectors, or the camera's motion from depth, `upscale.h` place 1) the upscaler stage writes a motion field (`shaders/fg_field.comp`, the motion in the output's UV with the jitter taken out, and nearness). The presenter keeps the frame before and makes each frame at time t from it, the new frame and the new frame's field: every field texel moves to where it is at t and the nearest wins (`fg_splat.comp`, 32-bit atomics), then each pixel blends the frame before where its point was with the new frame where it will be; where they disagree the side whose own motion holds wins; a pixel equal in both frames stays as it is, so a still HUD drawn after the upscaler does not move (`fg_resolve.comp`). With source timing (`RELIFT_FRAME_PACING=0`), `2x` to `8x` show that many frames per game frame; `auto` one per refresh of the window's screen the game frame spans. The set's frames are due on the game's own timeline, a lead of n/(n+1) of the smoothed game frame time late, so the made frames are never due before the game frame they come from. On the host grid (see frame pacing below), sampling may instead fall entirely between inputs; the game keeps its own rate, and `game` in the log counts only directly presented originals. A game frame with no new field (menus, movies, loading screens, a game without an upscaler call), after a camera cut, a hitch (over 100 ms) or a size change gets no made frames. With it on, the log says every 5 s `frame generation: <presents>/s (<made>, <game>), ... present interval p50 p90 p99, % within 1 ms of due` |
| `RELIFT_NVN_MOTION_LOG=1`, `RELIFT_FG_FLOW=0` | Where frame generation's motion comes from when the game's frame has no upscaler call that gives it: the Switch 2 layer finds the scene's camera itself (`guests/switch/nvn/nvn_motion.c`, `core/camfind.c`). Each frame it notes the scene target (the largest colour target drawn with depth and its depth test on, so a HUD pass over a bound depth image does not count) and the vertex stage's uniform banks at least 3/4 of its draws share (per-object transforms change bank and drop out), keeps them and 64x36 depth samples, read back two frames later, taken over the largest viewport of the scene's draws (a game with dynamic resolution draws only part of its targets; each frame's own rectangle) when its draws leave the scene's targets (a game may clear or reuse the depth image before the present), with reversed depth when its draws test greater, and checks every perspective 4x4 that changed in those banks (row and column major, clip y up or down, depth 0..1 or -1..1) by reprojecting this frame's depth into the frame before: a candidate whose reprojected depth halves what a still camera misses and holds for over 85% of samples, or over 60% and 25 points above a still camera (a fast pan), on 3 moving frames is the camera (log line `motion: the scene's camera is vertex bank ...`), and each present then gets a motion field from depth and it; it stays while its own reprojection holds for over 60% (a nearly still frame is no evidence against it), and 3 checks where it does not drop it. Every 300 frames the log gives the replay thread's cost in ms a frame. `RELIFT_NVN_MOTION_LOG=1` logs every check; `=objects` also pairs each depth-tested draw with the frame before's (`core/drawpair.c`) and logs every 300 frames how many changed their own vertex inputs and which bank rows changed on frames whose camera did not (about 2 ms a frame). A game that gives neither gets optical flow between the presented frames (`core/shaders/fg_flow.comp`: 3... [truncated]
| `RELIFT_FRAME_PACING=0\|1` | The `video.frame_pacing` setting (Graphics page, changes at once). Unset: on a known fixed-rate display with a mismatched cadence, sample motion at host vblanks, up to seven interpolated pictures per input pair. Without interpolation choose a whole-refresh divider, which can omit source frames. This adds about one input frame of latency without retiming guest vsync. Explicit 0 keeps the original source timing; 1 also smooths early game frames. Immediate and relaxed bypass the host grid. Auto mode looks for variable refresh by comparing KHR present-wait completions with submit intervals during startup; this is a heuristic, not a monitor capability query. `display interval (KHR wait)` measures completion spacing, not hardware timestamps. Without feedback the grid has an estimated phase |
| `RELIFT_OFFSCREEN_HZ=<Hz>` | With `RELIFT_VIDEO=offscreen`: the refresh rate of the offscreen window's virtual display (default 120). The offscreen backend (`core/offscreen.c`) opens one window with no display whose surface and swapchain are relift's own (device images and a refresh clock), so the presenter, picture passes, frame generation and pacing run headless on any driver: FIFO shows each present at the next free refresh and blocks while one waits, mailbox shows the newest at each refresh, immediate at once. Every 5 s the log says `offscreen display at <Hz>: <pictures>/s shown, between them p50 p90 p99 ms, <n> refreshes showed no new picture` |
| `RELIFT_FULLSCREEN=1` | The `video.fullscreen` setting: opens the window fullscreen. A compositor applies variable refresh only to fullscreen windows |
| `RELIFT_NVN_TIMELINE=<file>` | Switch NVN timeline in monotonic ns. `P` marks presents, `R` replay, `S` submits, `G` GPU spans, `W` device waits and `K` guest kernel blocks. `V begin end tid stage module hash path coverage` measures foreground graphics library misses, not background compile times. Stage 0 is pre-raster, 1 fragment. Module, the stage key hash (`RELIFT_PIPE_KEYS=1`), and requested alpha-to-coverage are hex. `generic` reused a ready runtime-kind library, `ready` won a race to the exact one, `direct` looked up or made a non-specializing library, `demand` waited for the requested key, `warm` waited for a generic key. A lookup can hit the driver cache; a `V` row alone does not imply a compile. |
| `RELIFT_NVN_WAKE_STACKS=1` | With `RELIFT_NVN_TIMELINE`, `Q ns sender waiter cv mutex [host PCs...]` records guest thread IDs at SignalProcessWideKey (svc 0x1d), before reacquiring the mutex. The addresses and glibc host return PCs are hex. Save the process maps for symbolization. Unwinding while holding the kernel lock costs time; use for diagnosis only. `K` condvar rows keep the mutex address, then append `cv=` and `timeout` or `signal`; a contended signal can instead finish as a mutex wait. |
| `RELIFT_PRESENT_TRACE=<file>` | The `video.present_trace` setting: one line per presented frame, `<handed over> <queued> <shown>` in host clock nanoseconds, where the device has VK_KHR_present_wait |
| `RELIFT_VULKAN_LIBRARY=<path>` | Host Vulkan loader to use instead of the system one |
| `RELIFT_VK_MAP=placed\|import\|shadow` | Force how guest-mapped device memory reaches guest memory (see `gpuapi/vk/README.md`) |
| `RELIFT_GB_COLOR_CORRECTION=on\|off` | The `video.gb_color_correction` setting (Game Boy). On (default): the colours the way the console's LCD shows them. Off: the plain expansion of the 5-bit channels, which is what the reference images of the test ROMs use |
| `RELIFT_NDS_LAYOUT=auto\|stacked\|side_by_side\|large_top\|large_bottom\|top_only\|bottom_only` | The `video.nds_layout` setting (Nintendo DS): how the two screens share a window. `auto` (default): stacked in a tall window or with the on-screen controller, else stacked or side by side by fit; `stacked`: the top screen above the bottom one; `side_by_side`; `large_top` and `large_bottom`: that screen at twice the size, the other small; `top_only` and `bottom_only`. The pen is the pointer or finger over the bottom screen's image, wherever it draws |
| `RELIFT_NDS_DISPLAYS=auto\|swapped\|top_both\|bottom_both\|single` | The `video.nds_displays` setting (Nintendo DS). With a second display, `auto` shows the top screen on the first and the bottom screen on the second; `swapped` the reverse; `top_both` and `bottom_both` one screen on both; `single` only the first display |
| `RELIFT_NDS_INTEGER_SCALE=on\|off` | The `video.nds_integer_scale` setting (Nintendo DS). On: each picture grows by the largest whole multiple that fits its window. Off (default): it fills the window with its shape kept |
| `RELIFT_NDS_LCD_RESPONSE=on\|off` | The `video.nds_lcd_response` setting (Nintendo DS). On (default): a pixel that goes to another color for one frame and back is shown as the mean of the two, as the console's slow LCD shows the flicker transparency some games draw. Off: every frame is shown as drawn |
| `RELIFT_UPSCALER=auto\|game\|off\|nearest\|bilinear\|sharp_bilinear\|lanczos\|fsr1\|fsr2\|fsr3\|taa\|dlss\|fsr4\|xess\|nis\|sgsr\|sgsr2\|asr\|metalfx-spatial\|metalfx-temporal\|smaa_t2x` | The `picture.upscaler` setting: the upscaler stage (`core/include/relift/upscale.h`). Where a game asks its GPU driver for an upscaler inside its frame (DLSS on Switch 2), the choice runs there, before the game's UI and post effects: `game` is the game's own upscaler, translated; `auto` (default) is the game's own where this device meets its requirements, else a temporal upscaler picked by GPU class: on integrated and mobile GPUs (VkPhysicalDeviceType other than discrete, and Arm, Qualcomm, Apple and Intel integrated GPUs by vendor) `taa`, the best look for its cost (a third of FSR 2's GPU time); on discrete GPUs `dlss` where NVIDIA's DLSS runs (the console itself runs DLSS, so it is the closest match), else `fsr2`, which on this game's own frames looked better than `fsr3`; the log names the pick and why; `off` copies the picture at its render size; `nearest`, `bilinear`, `sharp_bilinear` (a nearest prescale by the largest whole multiple, then bilinear) and `lanczos` (3 lobes, clamped to the four nearest pixels against ringing) are written for relift. `fsr1` is AMD FidelityFX Super Resolution 1 (EASU, then RCAS sharpening; `third_party/fsr1`). `fsr2` is AMD FidelityFX Super Resolution 2 (`third_party/fsr2`), temporal: it runs where the game's call gives depth and motion vectors, and FSR 1 elsewhere, the window included; relift adds a transparency and composition mask (`core/changemask.c`) where depth shows a surface moved that the motion vectors miss, so objects a game moves without motion vectors do not trail. `fsr3` is the upscaler of AMD FidelityFX FSR 3.1 (`third_party/fsr3`), temporal in the same way. `taa` is relift's own plain temporal upscaler (`core/shaders/taa.comp`): this frame's jittered pixels around each display pixel, blended with the history the motion vectors reproject, clamped to the variance around it, then sharpened by AMD's RCAS at `picture.taa_sharpness`; bilinear where the call gives no depth and motion vectors. `dlss` is NVIDIA DLSS Super Resolution (DLAA at the game's sizes, preset K) through the NGX library of the NVIDIA driver (`libnvidia-ngx.so.1`, Linux only for now): relift ships no NVIDIA file, so it runs only where the user has put NVIDIA's DLSS library (`libnvidia-ngx-dlss.so.*`, from github.com/NVIDIA/DLSS under NVIDIA's license) in the folder of the running program (the log line names it), the one folder the driver's NGX looks in when relift calls it directly: not the working folder or NGX's models folder, and a program inside a read-only package (an AppImage) cannot take it; once started, NGX stays up until the program exits, since the driver's own shutdown entry point takes an argument NVIDIA's public declaration does not have; the log says which libraries it found where, or why not, and it runs `fsr2` otherwise. For every other guest, a choice other than `auto`, `game` and `off` upscales the window's picture `picture.upscale_scale` times (1 to 8, default 2) ahead of anti-aliasing. Every choice other than `game` changes the picture from the console's; `picture.upscaler` is the stage, while the window's own scaling to its size stays separate |
| `RELIFT_UPSCALE_QUALITY=game\|native\|quality\|balanced\|performance\|ultra_performance` | The `picture.upscale_quality` setting: the share of each side a game whose render size relift sets draws at before a temporal upscaler (`rl_upscale_share`, `relift/hwprofile.h`): `game` (default) keeps the game's own size, `native` 100% (DLAA), `quality` 67%, `balanced` 58%, `performance` 50%, `ultra_performance` 33% |
| `RELIFT_DLSS_MODEL=auto\|k\|m\|l\|default\|e\|f\|j` | The `picture.dlss_model` setting: the network DLSS runs. `auto` chooses a model for this GPU; `j`, `k`, `m`, `l` are transformer models, `e`, `f` CNN ones; `default` lets NVIDIA's DLSS file pick per quality |
| `RELIFT_PROFILE=on\|off` | The `profile` setting, the hardware profile (`core/hwprofile.c`, `relift/hwprofile.h`). On (default): when the core's Vulkan device is up, relift measures the GPU (vendor, device, its own or shared memory from Vulkan's heaps and device type, matrix units, mesh shaders, whether DLSS can run), the CPU (threads, cores, fast cores) and RAM, never a list of models and never the OS alone, and picks defaults for every game: a memory tier (1 to 5: GPU memory up to 4.5, 6.5, 11.5, 13 GB and above; 1 on shared memory; at most 2 under 12 GB of RAM), then `picture.upscaler=dlss` with `picture.upscale_quality` performance, balanced or quality at tiers 2, 3 and 4-5 where DLSS can run, else the built-in `auto`, and `picture.upscale_scale` 2, 3 or 4 by tier. They sit under every other source of a setting (files, flags, environment, the player's choices), so a setting the player changed stays theirs when the hardware changes. The log line `profile: first start\|the same hardware\|the hardware changed: <why> (<hardware>)` names them; `<relift user folder>/profile.json` keeps the facts and a fingerprint (`RELIFT_PROFILE_FILE=<path>` puts it elsewhere). `RELIFT_PROFILE_VRAM_MB=<n>` takes the GPU's memory as n MB, to see another card's choice. Off: relift's own defaults (the log says what the profile would choose) |
| `RELIFT_TAA_SHARPNESS=<0 to 1>` | The `picture.taa_sharpness` setting: how strongly AMD's RCAS (`third_party/fsr1`) sharpens what `picture.upscaler=taa` writes, from 0 (no sharpening pass) to 1 (its strongest); default 0.5 |
| `RELIFT_GPU_MATH=exact\|native` | The `gpu.math` setting (per game and per machine, like `video.gpu_driver`). `exact` (default): the shader tables give the console GPU's float results bit for bit. `native`: a Switch 2 game reads the tables translated with this GPU's own float math (`table-native.rlspv`, `table-native.rlspi`, `table-native.stamp` beside the exact ones; their stamp is the build's with `-native` after it): GLSL `Fma` for FFMA, plain multiplies and adds, the GLSL special functions for MUFU, and the GPU's denormal handling. Faster on GPUs that are not NVIDIA's; it changes the picture from the console's. Packages and phone builds carry both tables; a missing native table goes to the table maker a runtime registers with `rl_nvn_set_table_maker`, and without one the run stops with the reason |
| `RELIFT_RENDER_RESOLUTION=<lines>` | The `video.render_resolution` setting (core, per game and per machine like every setting): the height in lines the game draws at, one of the sizes the game itself offers, 0 (default) for the console's own size. A guest lists a game's sizes with `rl_render_sizes_register` (`relift/settings.h`), each with its line count and label (such as `1440 lines (console)`), from facts measured or read from the game's data; the settings screen shows the list, and no row for a game without one. Switch (`guests/switch/render_sizes.c`, per program id and console mode): Ocarina (Switch 2) docked offers 1440, 1152 and 960 lines through the graphics scaling code (am `IGraphicsScalingParametersFunctions` `GetGraphicsScalingParameters`: scale 0, 1, 2); Fire Emblem (Switch 2) offers 1440, 1080 and 720 docked and 1080 and 720 handheld through its gsv `QueryDisplayBufferMaxResolution` answer (mode 4, 2, 1). A value between two sizes takes the one below it. The log line `rendering N lines (call); this game offers ...` names the size the game gets |
| `__GL_SHADER_DISK_CACHE_PATH`, `__GL_SHADER_DISK_CACHE_APP_NAME`, `__GL_SHADER_DISK_CACHE_SIZE`, `MESA_SHADER_CACHE_DIR`, `MESA_SHADER_CACHE_MAX_SIZE` | On Linux, before loading SDL video or Vulkan, relift points NVIDIA and Mesa at `<relift user folder>/driver-cache/game-<id>` and supplies NVIDIA the same application key across executable names. The id is the guest's title id or cartridge code, otherwise the embedded title, app name or `shared`. The driver validates GPU and driver compatibility. Defaults are 8 GiB per game (NVIDIA bytes, Mesa `8G`); relift leaves cleanup enabled and does not override variables you set. At launch it discards oversized inactive game caches and evicts least recently used ones to leave 24 GiB total including 8 GiB for this game. Active games, old `nvidia-<stamp>` folders and paths outside this managed tree are not removed. The launch check also covers Mesa's single-file backend, which ignores the live size setting. Android sets only Mesa controls for Turnip within app storage; stock Adreno uses the platform driver and relift's separate Vulkan pipeline cache, keyed by `pipelineCacheUUID`. |
| `RELIFT_GPU_CLOCK_FLOOR=0\|1` | The `gpu.clock_floor` setting (default on, every host). Android only: the core's Vulkan device asks for `VK_QCOM_queue_perf_hint` and sets the highest clock hint on its queues where the driver has the extension and its feature; otherwise an ADPF performance hint session (`APerformanceHint`, Android 13 and later) hears each frame's work span (first guest submit to the frame handed to the presenter) against 16.7 ms. The log says which (`GPU clock floor: ...`). Every other host accepts it and does nothing (one debug line) |
| `RELIFT_GPU_COMPRESS_TEXTURES=0\|1` | The `gpu.compress_textures` setting (default 0, desktop, at start). On a GPU that cannot sample ASTC, a Switch 2 game's large ASTC textures (2D, up to 2048 x 2048, from 1 MiB as RGBA8 for blocks of 6x6 and up, 16 MiB for finer ones) are decoded by the GPU decoder and re-encoded as BC3 (`bc3.comp`, 8 bits a texel, a quarter of the RGBA8 memory) instead of kept as RGBA8. Lossy: off by default, since relift keeps the console's texels unless asked. A GPU that samples ASTC itself ignores it |
| `RELIFT_GPU_CLOCK_HOLD=auto\|off\|peak\|standard` | The `gpu.clock_hold` setting (default auto, desktop). Linux with an AMD GPU: an amdgpu context on the device's DRM render node (`VK_EXT_physical_device_drm`) asks the driver for a stable power state while the process runs (`core/gpu_hold.c`); the driver gives it back when the process ends. auto holds the peak on a handheld's own APU while `power_dpm_force_performance_level` is auto; peak and standard hold that state on any AMD GPU whatever its level; off leaves the clocks. The rules are unit-tested alone; the request itself has not been run |
| `RELIFT_PAD_VOLUME=<0..200>`, `RELIFT_PAD_SYNC=<-200..200>`, `RELIFT_PAD_OUTPUT=<name part>`, `RELIFT_AUDIO_SOURCE_TRACE=0\|1`, `RELIFT_RUMBLE_STRENGTH=<25..200>` | The controller's own sound and vibration (`core/pad_audio.c`, `relift/pad_audio.h`). A game declares kinds of sounds and a function that classes a wave (a mod: `RL_SOUND_CLASSES`); each kind's game setting picks `tv`, `controller` or `both`. The audio renderer keeps voices routed to the controller out of the game's output and mixes them (at their own volume) into a stereo stream for the sound card of the first pad the host finds (a name part in `audio.pad_output` picks one), through `audio.pad_volume` percent and `audio.pad_sync` milliseconds (above 0 the controller waits, below 0 the game's output waits). The game's vibration (HID vibration values: two bands, amplitude and frequency per side) plays on the pad's voice coils as two sines in the stream's channels 3 and 4 when the card has four channels, else on its motors scaled by `input.rumble_strength`. `audio.source_trace` logs `pad audio: voice N plays <id>: <class>` as each classed wave starts. A pad's speaker is switched on with SDL's raw effect packet on a PS5-type pad |
| `RELIFT_VK_DEVICE=<name part>` | The `vk.device` setting. Host physical device the core (presenter, picture pipeline, NVN) and forwarded Vulkan use, by a part of its name (default: the core takes the most capable device with a compute queue; forwarded Vulkan the first that has graphics and compute and can present) |
| `RELIFT_VK_KEEP_ATTACHMENTS=auto\|on\|off` | The `vk.keep_attachments` setting. Pass the guest's DONT_CARE attachment load and store ops as LOAD and STORE (default `auto`: on Apple GPUs only; see `gpuapi/vk/README.md`) |
| `RELIFT_VK_DECODE_BC=auto\|on\|off` | The `vk.decode_bc` setting. Create BC1 to BC7 images in an uncompressed host format and decode their uploads on the CPU (default `auto`: only for formats the host GPU cannot sample, such as Apple GPUs through MoltenVK; `on` for every BC format; see `gpuapi/vk/README.md`) |
| `RELIFT_GPU_PROFILE=1` | The `gpu.profile` setting: logs where each Switch 2 batch's GPU time goes, the time between batches and the presenter's GPU time. See "Profiling the GPU" below |
| `RELIFT_GPU_PROFILE_DRAWS=1` | Switch 2, debugging, with `gpu.profile`: a timestamp after every draw, so the ranking lists `draw <size> vs <program> fs <program>` with its GPU time and draws per present, and the by-kind line groups draws by target size. Valid where the pass runs in system memory (Turnip on the Adreno 740 does at 960x540: compare a pass's time with its draws' sum); the first draw of a pass also carries its load operations. Slows the game |
| `RELIFT_GPU_PROFILE_MEMORY=1` | The `gpu.profile_memory` setting, every guest with a GPU layer (the Switch and Switch 2 NVN layer fills it today), with `gpu.profile`: also logs which memory each timed pass and dispatch binds, where it lives, what it costs, the transfers and full-readback fallbacks, and per pool the GPU reads and writes against the CPU pages written. See "GPU memory report" below |
| `RELIFT_RENDERDOC_CAPTURE=<present>[:<frames>]` | The `renderdoc.capture` setting, for every guest. When the program runs under RenderDoc (its library loaded by renderdoccmd or qrenderdoc, or by its Vulkan layer with `ENABLE_VULKAN_RENDERDOC_CAPTURE=1` once the first Vulkan instance is made), start a frame capture before frame `<present>` (counting guest presents from 1; frame k ends at present k) and end it after `<frames>` frames (default 1). With `file` it captures the next present each time a file named `capture-next` appears in the capture folder (`touch <folder>/capture-next` from a shell or a script; the program removes it), so a capture can be taken at a moment found by watching. A present is counted where a guest hands a finished frame to the shared presenter (`rl_window_present_rgb`, the GPU present slots) and, for a Switch run with no window, in the graphics layer; it works without a window. Only Vulkan work is captured: a guest that draws on the CPU shows nothing but the presenter's own passes, and a run with no window and no Vulkan device has nothing to capture. See "Capturing with RenderDoc" below |
| `RELIFT_PRESENT_CAPTURE=<folder>[:<every>][:<from>-<to>]` | Debugging: the `present.capture` setting, for every guest. Writes the window's pictures exactly as they reach the screen (the swapchain image after relift's scaling, picture passes and overlays) as `<folder>/present-<frame>-d<draw>.png`, every `<every>`th draw, only for the frames handed to the window from `<from>` to before `<to>` when given (frames count presents, so overlay redraws cannot shift the range), with a log line per file naming the source (slot, host pixels or still), sizes, formats, placement, sampling and the overlay. Each capture waits for the GPU. Unlike `RELIFT_VK_CAPTURE`, which reads the guest's own image, this shows what the presenter made of it |
| `RELIFT_PRESENT_FLASH=<folder>[:<threshold>]` | Debugging: the `present.flash` setting, for every guest. Reads back every new frame the window shows, signs it for the frame jump detector (`core/framejump.h`) and, when one frame differs sharply from the frames on both sides while those two agree, writes the three as `<folder>/flash-<frame>/present-<n>.png` with `flash.json` (the differences; threshold in luminance steps, default 10; at most 8 per run). Each new frame waits for the GPU. The NVN layer's `RELIFT_NVN_FLASH` adds per-image thumbnails for Switch games. Code: `core/flashwatch.c` |
| `RELIFT_RENDERDOC_DIR=<folder>` | The `renderdoc.capture_dir` setting: where the captures are written, as `<folder>/<app>_capture.rdc`. Empty (default): the `captures` folder of the user data folder (`~/.local/share/<app>/captures` on Linux) |
| `RELIFT_DEBUG_GDB=<port>` | The `debug.gdb` setting: a GDB remote-protocol server on `127.0.0.1:<port>`. gdb or lldb attach with `target remote :<port>` and see the guest's threads (`info threads`, with each thread's state and the lifted function at its pc), its registers (A64: x0-x30, sp, pc, cpsr, v0-v31, fpsr, fpcr, tpidr, tpidrro) and its memory by guest address. Attaching or interrupting stops every guest thread at its next safe point (a system call, a runtime entry or a preemption check); `continue` runs it on, `detach` leaves it running. `monitor sym <address>` names the lifted function at a guest address. In the program everywhere but Windows and iOS, except player packages (an AppImage, a signed .app, an iOS app, an APK signed with the project's key), which relift builds with `RL_NO_DEBUG_STUB`; on a phone reach it with `adb forward tcp:<port> tcp:<port>`. 0 (default): off. See "Debugging guest code with gdb" below |
| `RELIFT_TRACE_FN=<globs>` | The `debug.trace_fn` setting, in a development build (`relift run --trace <glob>` sets it): the entry of every lifted function matching one of the comma separated globs is logged as a `trace` line with the function, its first three argument registers and, where the CPU keeps a frame chain, `from <caller>, <caller's caller>` (return addresses). A glob is tried against the host symbol, the guest name, `module+0x<offset>` and `fn_<8 hex digits>` of the offset, so a stripped game is traced by address (`fn_008[0-3]*`, `tenpex+0x824e*`) |
| `RELIFT_CONTROL=<path>` | The `control.socket` setting: starts the control bridge, a local socket (a Unix socket path; on Windows a pipe name) that tools read the values mods and guest layers publish (`relift_publish`, `relift/control.h`) from, once or subscribed every n presents with a watch list and changed-only events. Mode 0600, in a folder that is yours and closed to others, this user's clients only. Empty (default): off. See [the control bridge](../docs/reference/control.md) |
| `RELIFT_DEBUG_GDB_WAIT=1` | The `debug.gdb_wait` setting: with `debug.gdb`, the game starts only once a debugger attached and continued |
| `RELIFT_DEBUG_SNAPSHOT=<n>` | The `debug.snapshot` setting: the number of presents a diagnostic snapshot covers after its trigger (default 3). 0: no trigger works. Built in wherever the GDB server is (dev, lane and debug-key builds, never player packages). See "Diagnostic snapshot" below |
| `RELIFT_DEBUG_CHECK_MARKS=1` | The `debug.check_marks` setting: pages a layer tracks by write marks (the NVN layer's capture pages, `nvn_track_add_marks`) are also write protected, as before marks, and a write that faults on one and leaves no mark by the next collection but one is logged once per site as `write marks check: unmarked write by ... at <module>+<offset> (return ..., caller ...)`; the `captures per present` line counts the faults checked and the unmarked writes. Slower: every first write to such a page after each collection faults. Off: no cost |
| `RELIFT_DATA_VERIFY=hash` | Mobile apps: at start, check the game data against the app's `data-manifest.txt` (written by `relift build` for iOS and Android) by SHA-256 as well as by size. Without it only sizes are checked. A missing or short file stops the app with a message naming it (an Android app opens its game data import instead, where the player picks a folder or zip of the data); `relift push --target <t>` copies the data and checks it the same way |
| `RELIFT_KERNEL_LAYOUT=compact\|console` | The `kernel.layout` setting (Switch). `compact` (default): the regions the game's address space type has, packed at the lowest bases, so the host reserves tens of GiB instead of 512 GiB (docs/abi.md section 2); `console`: the console's exact region sizes, for comparing against it |
| `RELIFT_NET=off\|lan` | The `net.mode` setting (Switch). `off` (default): local wireless play finds no one nearby. `lan`: local wireless sessions run over the host network with the ldn_mitm LAN protocol (UDP and TCP port 11452), so other relift instances and consoles running ldn_mitm on the same network can join; the game's sockets then reach the members of the session it is in and no other address |
| `RELIFT_CONSOLE_MODE=handheld\|docked` | The `system.console_mode` setting (Switch and Switch 2, per game and per machine, like `video.gpu_driver`): the console's mode at start. `handheld` (default on every host, never chosen by platform): the game renders for the built-in screen, usually at a lower resolution and lighter on the GPU. `docked`: it renders for a TV, usually sharper and costlier. am (GetOperationMode, GetPerformanceMode, the default display resolution, the performance configuration), apm, vi:s GetDisplayMode, gsv's buffer resolution and the Switch 2 audio output all follow it. While the game runs, `rl_am_set_operation_mode` or the input script controls `console.docked` and `console.handheld` switch it, queuing OperationModeChanged and PerformanceModeChanged once, as docking a console does |
| `RELIFT_SYSTEM_LANGUAGE=<code>` | The `system.language` setting (Switch, per game and per machine), the console's language the game reads at start: set's GetLanguageCode and am's GetDesiredLanguage answer it. Codes as set's list: `ja`, `en-US` (default), `fr`, `de`, `it`, `es`, `zh-CN`, `ko`, `nl`, `pt`, `ru`, `zh-TW`, `en-GB`, `fr-CA`, `es-419`, `zh-Hans`, `zh-Hant`, `pt-BR`. A change takes effect at the next start |
| `RELIFT_NET_IF=<name or IPv4>` | The `net.interface` setting (Switch): the host interface local wireless play uses (default: the first one that is up with a non-loopback IPv4 address) |
| `RELIFT_USER_NAME=<name>` | The `user.name` setting (Switch): the player name the game shows, also to other players in local wireless play (up to 31 bytes; default `relift`) |
| `RELIFT_VK_CAPTURE=<dir>[:N]` | Debug: write every Nth presented guest swapchain image (default every one) as `<dir>/frame-<number>-<guest ms>ms.png`. Each capture waits for the GPU, so it slows the game; off when unset |
| `RELIFT_VK_CAPTURE_WINDOW=<from>-<to>` | Debug: with `RELIFT_VK_CAPTURE`, capture every present from number `from` up to (not including) `to` instead of every Nth. Where the guest layer knows when the game's scene draws (Switch NVN: the game's scene upscale pass, replaced or its own, or its DLSS call), the numbers count from the first present after the scene first drew, so a longer load (a cold pipeline cache) cannot put its black screen in the window; the log says which presents that is, and warns when no scene has drawn by present `to`. Files keep the present's own number |
| `RELIFT_UPSCALER_DUMP=<folder>:<first>[-<last>]` | Debug: the FSR 2 and FSR 3 upscalers write every image of their own (lock status, reconstructed previous depth, dilated motion vectors, reactive masks, luma history, accumulation, internal upscaled color, relift's transparency and composition mask) and the frame's constants after evaluations `first` to `last` (each upscaler counts its evaluations from 1; at most 16) into `<folder>` as raw files with a manifest; `runtime/tools/fsr_dump.py` makes PNGs of them and prints every image's values at a pixel |
| `tools/nvn_match_draws.py <trace dir> [--slot N]` | Debugging, not a setting: matches the draws of a two-frame `RELIFT_NVN_TRACE` (by program pair and order, since a game's uniform ring moves buffers every frame) and says which vertex uniforms changed; with `--slot N` it reads that slot as a 3x4 object matrix and counts the draws that moved an object |
| `tools/capture_watch.sh <pid> <capture dir> [max]` | Debugging, not a setting: kills a game run of `RELIFT_VK_CAPTURE` (its own process only) at capture `max`, when no capture appears within `FIRST` seconds (300) or when the newest one is unchanged for `FREEZE` seconds (60), so a hung run does not hold the GPU unnoticed |
| `RELIFT_NVN_TRACE=<dir>:<present>[:<frames>]` | Switch 2, debugging: write one frame of the NVN layer's draws and dispatches to `<dir>/frame-<n>/`, starting at the first present at or past `<present>` and covering `<frames>` frames (default 1). `trace.jsonl` has a line per draw, mesh draw (kind `mesh`, with its first task and task count as `first` and `count`) or dispatch: the programs, render targets, fixed-function and dynamic state, every bound uniform and storage buffer with its GPU and guest address, the pushed constants, and every texture and image it binds with its host image, format, size, view and swizzle, and for a texture the host sampler it was bound with (`sampler`: id, filters, wraps, LOD bias, LOD clamp, anisotropy). `bufs/` and `imgs/` hold the bytes the lines name, before and after the command (images: every level and layer, level 0 first, in the host image's format; volumes only level 0), each file named by a hash so a range that did not change is written once. Every traced command submits the batch before and after it, so the game runs slowly and only the traced frames pay. `RELIFT_NVN_TRACE_GBUFFER=1` starts it at the first frame after one that drew into four or more render targets at once, since the present a scene reaches varies between runs. `tools/nvn_trace.py` reads a trace |
| `RELIFT_NVN_MEM_SITES=1` | Switch 2, debugging output only (changes no behaviour): every 5 s, a `device memory by site` line with the device-local and other memory the NVN layer's device has allocated and the ten call sites holding the most, as `rlx+0x<offset>` of the program (name them with `addr2line -f -e <program> <offset>`), with the allocations each holds and has made. Memory nvidia-smi counts beyond it is the driver's own (pipelines, descriptor pools, command buffers) |
| `RELIFT_NVN_ASTC_CPU=1` | Switch 2, debugging aid, default off: decode ASTC textures on the CPU (`guests/switch/nvn/nvn_astc.c`) on hosts that cannot sample ASTC, as before. By default their blocks go to the GPU and a compute pass (`astc.comp`, `nvn_astc_gpu.c`) decodes them into the RGBA8 image, the same bytes as the CPU decoder (tested on a million random blocks over every footprint, UNORM and sRGB); images with depth slices still decode on the CPU |
| `RELIFT_NVN_TRACE_WATCH=<guest hex>:<size>` | Switch 2, debugging: watch a guest range. Each change is logged (`nvn-watch`, with the present and the command that first sees it) and, inside a traced frame, is a `watch` line naming the command after which it changed (`cpu` for a change between commands) |
| `RELIFT_NVN_GPU_TRACE=1` | Switch 2, debugging: bind the trace buffer of trace-mode translations (`relift shaders <build> [--math exact|native|both] --trace <key prefix>:<condition> --trace-dir <dir>`, run with `RELIFT_NVN_TABLES=<dir>` and `RELIFT_NVN_TABLE_STAMP=allow`). Select the same math mode at run time with `RELIFT_GPU_MATH`; `both` writes a separate trace table and stamp for each mode. After each dispatch of a traced compute program the layer logs (`gpu-trace`) every instruction whose register write met the condition (NaN, infinity, denormal, or any value of a watched register), with the value, the values it read, the invocation, and which came first in time; at the first dispatch with hits it also logs the present's NVN commands so far and the compute uniform bindings. At most 64 hits a dispatch are shown, in program order: `RELIFT_NVN_GPU_TRACE_LINES=<n>` changes the limit and `RELIFT_NVN_GPU_TRACE_PCS=<from>-<to>` (hex) shows only the instructions in that range. Compute, vertex, fragment, task and mesh programs; each stage records into its own region, so several stages trace in one draw (a vertex hit names its vertex and instance, a fragment hit its pixel). The condition `miss` records each global access whose address lies in no pool or storage slot, which goes to the device as a raw guest address (`miss address low` with the high word as its source); `--trace '*:miss'` traces every program. The condition `handle` records the handle word of each texture or surface read through a register handle and also sets the texture id's bit in a bitmap; after each traced draw or dispatch the layer takes the bitmap and logs a line per present (`gpu-trace handle ids present <n>`): the ids read, the ids no earlier present read with their host images' device memory and the part held as decoded ASTC (with its guest bytes), and the ids read in the run so far. `RELIFT_NVN_GPU_TRACE=ids` logs only those lines, not the per-draw reports |
| `RELIFT_NVN_CHECK_ADDRS=1` | Switch 2, debugging: before each draw and dispatch, a storage buffer slot of its programs whose range is not inside one current memory pool is logged once per program and slot (`nvn-check`), with the program, stage, slot and range |
| `RELIFT_NVN_FLASH_WHITE=<points>` | With `RELIFT_NVN_FLASH`, also capture when an edge-connected near-white region first reaches this many samples on the 64x36 grid (1–2304, default off; Y ≥ 220, Cb and Cr within 16 of neutral). A growing disc can last many frames without being a single-frame jump. Set `RELIFT_NVN_FLASH_BURST_FROM=<present>` to skip earlier scenes. |
| `RELIFT_NVN_FLASH=<dir>[:<threshold>]` | Switch 2, debugging: catch a single wrong frame between correct ones. Each present gets a 64x36 luminance signature; a present that differs from both neighbours by at least `<threshold>` luminance steps (mean absolute difference, default 10) while the neighbours agree saves `<dir>/flash-<n>/`: the presented pictures of presents n - 1 to n + 1, a thumbnail sheet of every image each of them wrote in order (render passes, texture clears, dispatches, copies, uploads, alias syncs, upscaler outputs) with a JSON line per thumbnail, and each present's trace lines (as `RELIFT_NVN_TRACE`'s, plus notes for images made and freed, uploads, copies, alias syncs and write-backs), kept in memory for the last 4 presents and written only on a trigger. Works headless too. `RELIFT_NVN_FLASH_AT=<n>[,<n>...]` saves the named presents and their neighbours regardless of signature once the following present arrives. Costs a copy and a synchronous readback per present. `tools/nvn_flash.py <dir>/flash-<n>` names the first image whose thumbnail jumped and the trace lines before it; `tools/flash_loop.sh` runs a game again and again until the trigger fires |
| `RELIFT_NVN_DIFF=<dir>[:<detectors>]` | Switch 2, debugging: differential capture of intermittent GPU corruption. Every compute dispatch of the last 2 frames is recorded into a device-local arena (`RELIFT_NVN_DIFF_MIB`, default 1536 per frame) by copies in the frame's own batches: the bytes of every bound range (storage buffers, user uniform banks, compute bases) and texture the frame had not touched yet, and after each dispatch every range and storage image it may write. `RELIFT_NVN_DIFF_KEYS=<hex prefix>[,...]` limits it to those programs. A trigger (core `trigger.h`) names a bad present: `zband` (thin runs of exact black over content the present before, the default detector), `jump` (a one-frame luminance outlier), `none`, plus `RELIFT_TRIGGER_AT=<present>[,...]`, `RELIFT_TRIGGER_FILE=<path>` (touch it) and the flash trigger. Scheduled and file triggers also work headless, without a presenter. The named frame goes to `<dir>/diff-<present>/` (at most `RELIFT_NVN_DIFF_MAX`, default 3). `tools/nvn_diff.py` replays its dispatches from their captured inputs on the GPU (krun, repeated) and on the SPIR-V interpreter, compares every output word for word with the game's, and names the first divergent dispatch with a verdict: sync (the game alone differs), race (the replays differ), translation (GPU and interpreter differ). `RELIFT_NVN_DIFF_EXACT=<hex prefix>[,...]` also copies every input of those programs just before and again just after them, and the tool names any input that changed between the earlier dispatches and the start, or during the dispatch (a writer outside the captured dispatches). For a translation or race verdict, `tools/spv_log.py` builds a value log of one invocation, and the tool runs it on the GPU and on the interpreter. The first value that differs is reported with its SPIR-V id and guest PC. Images that differ only by unorm rounding are reported as `within_rounding`, and texels that are exact zeros only in the game's output as `zero_only_in_first`... [truncated]
| `RELIFT_NVN_POOL_LOG=1` | Switch 2, debugging: one `nvn-pool` log line per memory pool made and finalized (object, memory, size, flags, backend, GPU address alignment, GPU address last), per texture the driver initializes or refuses (target, format, size, levels, flags, pool, offset, storage, the driver's storage size and alignment) and per texture id registered (texture, storage, format, size). Two runs with different `nvn.memory` compare with `grep nvn-pool log | sed 's/ gpu 0x.*//'` and diff: the first differing line is the first guest-visible difference |
| `RELIFT_NVN_CAPTURE_STATS=1` | Switch 2, measuring: how much a capture at each queue submit and CPU event signal would copy. Every pool the device uses in place has its pages write-tracked, and at each submit and signal the pages written since the last one are taken and counted. Every 5 s a `capture per present` line gives the bytes, the runs, the takes, the largest take, the time the takes cost (with the attribution to pools), the write faults and the pools written most. The tracking adds a write fault per 64 KiB group written between takes (Ocarina's house: ~455 per present, ~4 ms) |
| `RELIFT_NVN_READ_STATS=1` | Switch 2, measuring: every CPU read the NVN replay makes of guest memory (`nvn_rd`) is counted against the capture take of the work it replays. Every 5 s a `replay reads per present` line gives the reads and bytes, the reads that touch a page the guest wrote after their take (where reading live differs from reading as submitted, by page), of those the ones whose bytes at the take a kept capture holds and how many of them differ from the live bytes, the late ones (no kept capture has the page as at the take), the reads of untracked pages, the reads by inline replay, the MiB of pages tracked for captures and the most takes a counted read was behind the guest; a `replay reads per present by site` line gives the same per read site (file:line and what it reads), sites with the most newer reads first. Costs a page walk per read, and a copy and compare per newer read |
| `RELIFT_NVN_DRAIN_STATS=1` | Switch 2, measuring: every NVN proc that drains the replay worker (RELIFT_NVN_ASYNC_REPLAY) is counted, with or without the worker. Every 5 s a `draining procs per present` line gives each one's calls, the calls that found work pending and the time they waited: what a render thread with no drains must turn into jobs |
| `RELIFT_NVN_DRAIN_WHY=1` or `=<ms>` | Switch/Switch 2 (any guest on the NVN layer), measuring, off costs one load per wait: every wait made for the guest (worker drains, the previous-present drain, device idle) records the rule that forced it (`range` with the queued item's range, post number and command index, `remade`, `gpu-write`, `idle`, else `unconditional`), the wait, the guest thread (svcGetThreadId id, entry, host tid), the present, the render work queued ahead (items, estimated ms from each item kind's mean run time, top kinds) and the item the worker was running with how long it had run. The range rule needs the item to name its ranges (`nvn_async_post_ranges`); submits do not yet, so in a game today a drain with no other rule reads unconditional. Each present logs `drain-why present <n>: waits X ms:` with the top procs by total wait and their reasons; `=<ms>` also logs one `drain-why present <n>: <proc> waited ...` line per wait of at least that many ms |
| `RELIFT_NVN_POOL_USE=gpu` with `RELIFT_NVN_DRAIN_WHY` | Switch/Switch 2, measuring: span checks. Each memory pool initialize or finalize that waits for the render worker logs `span-check present <n>: <proc> [lo,hi) waited for N items ...: touched by K, first item i of N (seq, entry) cmd <NVN call> at <addr>; wide W (table, store, bindless)`: whether any item it waited for resolved a buffer or texture address inside the pool's span when it replayed. Each present logs `span-use present <n>: submits S, named S-W, wide W (...); A addresses resolved` (wide: a program reaching memory through the pool table, built-address stores or bindless handles, which no address list names). `=gpu` counts the GPU side only; `=1` adds the CPU write tracking (about 10x slower frames in Scarlet) |
| `RELIFT_NVN_EVENT_GET_FREE=1` | Switch 2, with `RELIFT_NVN_ASYNC_REPLAY=1`, default off: `nvnEventGetValue` reads the event's word as it stands instead of waiting for the replay worker to finish every queued submit. The worker writes the word when it replays the signal, after the device finished the work before it, so a game polling the event sees the device's progress. Ocarina's house: the drains it made (~60 ms per present) are gone, and the settled frame went from 82-86 to 73-77 ms |
| `RELIFT_NVN_COUNTER_NO_BARRIER=1` | Switch 2, exact, default off: a counter reset or report records its bottom-of-pipe timestamp without the full barrier before it (the counts and the query ends are the same) |
| `RELIFT_NVN_PLACE_VRAM=1` | Switch 2, measurement only, with `nvn.memory` placed: pools are placed in device-local memory the host maps (resizable BAR). Ocarina crashes at boot in placed mode on the RTX 3090 today |
| `RELIFT_NVN_OCC_CPU=1` | Switch 2, approximate, default off: samples-passed counters are written in stream order on the CPU with `RELIFT_NVN_OCC_VALUE` (default 4096, everything visible), with no occlusion queries, barriers or timestamps (Longshot's fixed value). Changes what a game's occlusion tests see |
| `RELIFT_NVN_FLUSH_FREE=1`, `RELIFT_NVN_CODE_NO_WAIT=1`, `RELIFT_NVN_WA_LOOSE=1` | Switch 2, measurement only, default off, not for play: the replay worker's flushes, program code reads behind batches that write anywhere, and CPU reads of ranges such batches did not note go without their waits, to bound what an exact form of each could save. CODE_NO_WAIT checks each such read afterwards and logs an error if the code changed |
| `RELIFT_NVN_VK_CALLS=1` | Switch 2, measuring: wraps the host Vulkan entry points that can enter the kernel driver (submits, fence and semaphore waits, memory allocate, map and bind, buffer and image creation, descriptor and query calls, present) and logs per present, every 5 seconds, the 15 that took the most host time: `vk calls per present (replay thread)` and `(all threads)`, each as calls and ms. Names the call behind a replay thread's time in the driver. Unset: the call table is untouched |
| `RELIFT_NVN_FRAME_ATTR=1` | Switch 2, measuring (dev, lane and debug-key builds): splits the render thread's time from one present to the next, exactly (the parts sum to the frame), into game (no job posted, or the NVN lock held by a game thread), GPU (fence and semaphore waits), display (present, acquire) and render busy, the busy part by Vulkan entry point (the VK_CALLS set plus the vkCmd* calls) and otherwise by relift phase (the posting entry point, replay command kinds, pump, submit). Logs `frame attribution arm N` every 5 s per A/B arm; `RELIFT_NVN_ATTR_CSV=<path>` adds one row per present (with vkCreateImageView, vkAllocateDescriptorSets, vkUpdateDescriptorSets and barrier ns) and `<path>.totals` with every part per arm. A count difference says nothing about frame time: read this first. Each wrapped call adds two clock reads (the log line gives their cost). `RELIFT_NVN_ATTR_SPIN=<phase>:<us>` spins in a phase (known-answer check). Unset: one load and branch per hook |
| `RELIFT_GPU_PROFILE_DUMP=<file>` | Switch 2, with `RELIFT_GPU_PROFILE`, measuring: while `<file>.on` exists, every batch's profile intervals (GPU start and end, label) and its host submit time go to `<file>`, to put GPU counters sampled by another tool on the profile's labels |
| `RELIFT_VM_REGION_CHANGES=1` | Measuring, default off (on from the first mirrored NVN pool, whose uploads need it): the guest address space also keeps, per 2 MiB region, the last map change that touched it, so a texture watch older than the last 64 map changes is changed only when a change touched its regions, not always. Under the replay worker Ocarina makes 11 to 20 map changes per present, and without it ~1,765 texture watches per present answered changed, for 337 MB of hashing and CPU ASTC re-uploads |
| `RELIFT_NVN_STATS=<file>` | Switch and Switch 2, debugging: at exit, write which NVN procs the game looked up and called (kind impl, zero, recorded, missing or driver) and, per command, how many were recorded and how each replay went (ok, ignored, partial, stopped, unhandled); lines with a gap are flagged `gap`. `tools/nvn_stats.py <game>=<file> ...` merges several games into one table of the gaps, ranked by how many games hit each |
| `RELIFT_INPUT_RECORD=<file>` | The `debug.input_record` setting: records every port control the guest reads, each frame, as an input script that `RELIFT_INPUT_SCRIPT=@<file>` plays back; programs' notes (`relift_record_note`) as `#<frame> <tag> <text>` lines, handed back on playback by `relift_record_expected`. See docs/reference/input.md |
| `RELIFT_INPUT_SCRIPT=<steps>` | Debugging only: hold port controls at guest frames so a run needs nobody at the controls. Comma separated `<frame>[+<frames>]:<port>.<control>[=<value>]`, for example `600:p1.plus,900+10:p1.a,1200+30:p1.lstick_y=-1`; a step holds the control at the value (default 1) for the frames (default 6) and replaces what its bindings read. Switch and Switch 2 count vi vsyncs since boot (1/60 s each, independent of how fast the host presents); GBA, DS and N64 count video frames. `<frame>:set:<key>=<value>` sets a setting at that frame, as a settings screen would while the game runs. `<frame>:mouse.x=<0..1>`, `mouse.y`, `mouse.left` (and right, middle, back, forward) and `mouse.wheel=<-1..1>` drive the pointer a game's menus read, with no window too. `key.<name>` holds a host keyboard key (names as in a `key:` binding). `@<path>` follows a file that a driver appends steps to. Switch also reads `console.docked` and `console.handheld` (switch the console mode) and `console.unfocused` (the game is out of focus while held, as when its window loses focus) and `console.close` (the window is closed, as its X or Leave game does: a program without LockExit ends, one with it is sent the exit request and ended after 15 s if it stays). See docs/reference/input.md |
| `RELIFT_TEXT_ENTRY_PANEL=auto\|always\|never` | The `text_entry.panel` setting: when the text entry panel is shown. `auto` (default) in a run with a window and no input script; `always` also with an input script (the run waits for the player); `never` answers from the settings at once |
| `RELIFT_TEXT_ENTRY_TEXT=<text>` | The `text_entry.text` setting: the answer to every text a game asks for (a name, for one; the Switch software keyboard), given without the text entry panel. Unset, a run with no window or with an input script answers with the game's own initial text, else the `text_entry.default` setting (default `Player`) |
| `RELIFT_LOG=debug\|info\|warn\|error` | Lowest log level printed |
| `RELIFT_HANG_AFTER=<s>` | The setting `debug.hang_after`. Switch guests: the hang report (see "Hang report" below) is written once, by itself, when a guest thread has waited for one mutex in svcArbitrateLock longer than this many seconds while no guest thread was woken for as long (nothing made progress). Default 60; 0 turns the watch off (SIGUSR2 still works) |
| `RELIFT_SCHED_QUEUES=first:last` | On each Switch scheduler reselection in this inclusive frame range, log the monotonic ns, each core's selection, holder and pin before balancing that core, then scheduled and suggested threads in priority order with affinity, active and held core, state, runnable flag, wait kind and migration decision. `fallback` means a selected source with a replacement, considered only if no unselected candidate exists. Use narrow ranges: logging holds the kernel lock. |
| `RELIFT_SCHED=free\|stats` | Debugging only. `free`: Switch guest threads run freely on host threads, ignoring priorities and cores (the old behavior, for comparisons). `stats`: log scheduler hand-overs, preemptions and the longest preemption delay once a second |
| `RELIFT_HOST_PAGE=16384` | Manage guest memory in 16 KiB host pages on a 4 KiB host, to test the Apple and Android policy |
| `RELIFT_SDMC=<dir>` | Host directory served as the SD card (`./sdmc`, created when missing) |
| `RELIFT_SAVE=<dir>` | The `save.dir` setting. Host directory that holds save data (`./save`): `<program id>/user-<uid>` for account saves, `device`, `bcat`, `temporary` and `cache-<index>` for the other kinds, each created on first open. A mount works on a copy; `Commit` swaps the copy in atomically, and a mount closed without `Commit` loses its writes |
| `RELIFT_ROMFS=<path>` | The program's data storage: a RomFS map (`romfs.map`, reading the files in place in a `.nup`), a plain RomFS image (`romfs.img`) or an extracted romfs tree (`relift run` sets it from the import) |
| `RELIFT_MODS=<list>` | Without launcher paths or this variable, load `mods/` beside the executable. Set an empty value to disable that fallback. Ordered run-time data mods, `:` separated (`;` on Windows), later wins: Atmosphere `contents/<title id>` folders (or a folder holding `contents/`) and Ryujinx mod folders (or a `mods` folder of them), each with `romfs/` and `cheats/<build id>.txt`. Romfs files layer in front of the base tree (conflicts warn, naming the winner); dmnt cheats run each guest frame (a buffer queued to vi or a Vulkan present). Cheats that write lifted code are reported as needing a rebuild |
| `RELIFT_CHEATS=<name>,<name>` | Cheats (names as in the cheat file, any case; `all` for every one) that start on although their file marks them `#!off`. A comment line right under a cheat's `[name]` line is its one-line description, shown in the mod JSON's `cheat_list`; a launcher turns a cheat on or off with `rl_hos_mods_cheat_set` (`{master}` cheats are always on). A cheat can also switch itself with a key combination and a static register (`C4` edge key condition, `C3` static register) |
| `RELIFT_DLC=<dir>` | Add-on content, `<16 hex digit add-on id>/<index>/` holding `romfs.map`, `romfs.img` or a `romfs/` tree (`relift run` sets it from the import) |
| `RELIFT_SYSDATA=<dir>` | The console's system data archives a game opens by data id (OpenDataStorageByDataId, ids 0100000000000800 to 0100000000000fff, such as NgWord2 0100000000000823, the name filter), `<16 hex digit data id>/` holding `romfs.map`, `romfs.img` or a `romfs/` tree, extracted decrypted from your own console. Default: `relift/sysdata` in the user data folder. A missing one stops the run, naming it |
| `RELIFT_NVN_SHADERS=<dir>` | Switch 2: the shader folder, where the runtime writes the host device's capabilities (`device.json`) for the next `relift build` and, with `RELIFT_NVN_RECORD` set, each GPU program the game sets (`programs/<key>.bin`, a development tool for finding what the build's scan of the game's files misses). Default `shaders/` beside the executable, which is the build folder's `shaders/` for the program `relift build` leaves there; a package's launcher and a mobile app point it at the user's data folder, and `relift run` at the build's. Also the table folder unless `RELIFT_NVN_TABLES` is set |
| `RELIFT_NVN_TABLES=<dir>` | Switch 2: where the translation tables (`table.rlspv`, `table.rlspi`) are read from, when not the shader folder: the `shaders/` of an AppImage, an app bundle or the pushed mobile data. No path of the build machine is compiled into the program |
| `RELIFT_NVN_TABLE_STAMP=allow` | Switch 2: the runtime logs the translator stamp in the table folder's `table.stamp` and stops with a named report when it differs from the stamp the build expects (the relift that built the program), or is missing. `allow` runs on anyway and logs a warning, for a deliberate A/B run of another translator's tables. `relift shaders` and `relift build` rewrite the stamp; `scripts/shader-stamp.sh` prints the stamp of a source tree. When staging that tree for a runtime-only Ninja relink, also stage `scripts/shader-stamp.sh --header` as `runtime/nvn_stamp.h` in the build directory (older projects need one `relift build` first). `allow` never bypasses the runtime shader ABI in `table.rlspi` (`RLSPI006` requires the all-samples `A2C_SPEC` value) |
| `RELIFT_UNPACED=1` | Switch 2: a measuring aid. Presents never wait for the vsync grid (the game's present interval), so a run shows the host's cost of a frame instead of the 60 Hz pace |
| `RELIFT_NVN_PACE=present` | Switch 2: a measuring aid. Each present waits for the vsync it is shown at, the older pacing. By default a present returns at once and the game waits only when it asks for a window texture and none is free (one is on screen and at most the window's textures minus two presents wait to be shown), as the console's window queue does; a present is shown at the first vsync after its GPU work finished, as the console's display latches a buffer only once its fence signaled |
| `RELIFT_NVN_CPU_MOVES=1` | Switch 2: a measuring and checking aid. Texture uploads from guest memory and write-backs to it run on the CPU (deswizzled through a staging buffer) instead of on the GPU through the imported pool |
| `RELIFT_PIPELINE_WARM=registered\|recorded\|all\|all-background\|off` | Switch 2: the launch shader warm-up (see `guests/switch/README.md`). `registered` (default): the programs the game sets and those earlier launches recorded, the first submit waiting for the recorded pipelines before replay (the whole table if there are no records); `recorded`: as `registered` without the background pass over the rest of the table (a measured window sees no compile of its own making); `all`: also every program of the shader table; `all-background`: as `all`, and the first submit does not wait; `off`: pipelines compile at the draw that first needs them |
| `RELIFT_PIPELINE_WARM_WAIT=0` | Switch 2: opt out of the launch wait and show progress in the corner while the game runs. By default the workers finish the counted pass before replay, with the full **Compiling shaders** screen after 1 s (Quit or Esc ends the program). `all-background` never waits. |
| `RELIFT_EARLY_WINDOW_SIZE=<w>x<h>` | Switch 2: the size in pixels of the window the compile screen opens before the game's first picture (default 1280x720; a phone-sized `390x844` shows the tall layout) |
| `RELIFT_WARM_THEME=light\|dark` | The compile screen's palette; default is the host's light or dark setting (dark where the host has none) |
| `RELIFT_PIPELINE_MODE=monolithic` | Switch 2: make whole pipelines at the draw (and warm each stage alone) even on a device that links pipeline libraries |
| `RELIFT_WARM_THREADS=<n>` | Switch 2: warm-up workers (default one per processor, and no more than the available memory holds at 4 GiB each). A set count skips the memory rule, and more compiles at once use up the process's memory mappings faster: at `vm.max_map_count` (65530 on Android) allocations and thread creation fail. The warm-up warns at three quarters of it |
| `RELIFT_WARM_RESERVE_MB=<n>` | Switch 2: memory the warm-up keeps free, in MiB (default 4096 on Android, 2048 elsewhere; 0 lifts the cap). The cap covers every compile of a pipeline, the warm-up's and a draw's own. A compile that finds nothing else compiling and too little memory waits up to 2 s for it, then runs anyway with a log line, since the draw would otherwise stall for good. The first compile runs alone; a compile's size is the largest growth of the process's peak seen so far over a busy period (all of it counted as one compile's when several ran), raised after every compile; after that a compile starts only while the free memory, less what the running ones will still take, holds one more and the reserve. A compile of a big program takes gigabytes in the driver, and workers that fit by the 4 GiB rule alone ran an Android app out of memory |
| `RELIFT_NVN_BATCH_LOG=1` | Switch 2: one log line per host batch with when it was handed to the driver (host clock) and when the device ran it (device clock, so only differences inside one present mean anything): shows where the GPU waits for the replay and where a present's batches overlap the CPU. Needs the GPU timestamps (`gpu.profile` off is fine) |
| `RELIFT_PIPELINE_CACHE=<dir>` | Switch 2: where the persistent pipeline cache and the recorded pipelines (`pipeline-cache.bin`, `pipeline-keys.bin`) live, in one folder per host driver named by its `pipelineCacheUUID`, so switching driver packages and back keeps each one's cache; the folders of the three drivers used last are kept. Default `pipeline-cache/` in the app's per-user folder when the app is named, else the shader folder |
| `RELIFT_DEV_SOCKET=<path>` | Dev builds (`-DRL_HOTLOAD`, made by `relift run`): the socket of relift's dev server, which builds a library for each missed address (docs/abi.md section 6). `relift run` sets it; a dev build without it stops at the first miss with exit status 70 |
| `RELIFT_ADDRESS_BITS=36` | Ask the guest layer for this address width. The Switch guest accepts 36 and 39 and uses the 36-bit layout even when the NPDM asks for 39 bits (the fallback when the host cannot reserve 2^39 bytes) |

## Data storage

fsp-srv serves the program's romfs (commands 200 to 202) as a read-only
`IStorage` over one RomFS image (`guests/switch/romfs_image.c`). A plain
image file is served as it is with positioned reads. A RomFS map, which
`relift import` writes for a `.nup`, holds the image's metadata and where
each file's data is in other host files (the `.nup` itself, and a blob of
the files the `.nup` stores zstd compressed); every file it reads is checked
by size and 32 recorded bytes when it opens, so a changed dump fails with a
message instead of serving wrong bytes. Either opens with one or two file
descriptors and no directory scan, whatever the number of files in the
romfs. From an extracted tree the image is built
in memory when the guest first opens the storage:
the 0x50 byte header, the directory and file hash tables and metadata
(entries sorted by name, the name hash libnn uses) and the file data at
0x200-aligned offsets. Only the metadata is held in memory; file data is
read from the host files on each `Read`, so a romfs of many gigabytes needs
no second copy on disk (a tree of tens of thousands of files and several gigabytes opens in under a second and holds a few MiB). Games see
the byte layout of an image made by the standard tools (tables before data),
which libnn needs, but not necessarily the original image's order of entries.
Add-on content opens by add-on id (`OpenDataStorageByDataId`, or
`OpenDataStorageByProgramId` with an id that is not the program's). There is
no separate patch storage: the import already holds the patched tree, so
`OpenPatchDataStorageByCurrentProcess` reports the target as not found, as does
any storage with no tree.

## Known limits

- Shared memory is mapped by mapping the same host pages again. On 16 KiB
  host pages a view that does not fill its host pages needs the rest of
  them free: the kernel reserves that rest (svcQueryMemory reports it as
  free so guard page checks pass, maps into it are refused, and guest
  access to it is not trapped) and refuses with an invalid memory state
  result and a one-time report when another mapping is already there. The object's bytes sit at the host-page offset of its
  first view, so a second view at another offset is refused while the first
  is mapped.
- The Switch guest does not support 32-bit address spaces (the core does).
- NVN line widths other than one require Vulkan `wideLines` and a width
  representable in the device's range and granularity. A draw that may
  rasterize lines (including wireframe, geometry or native mesh output)
  stops otherwise. Setting and then resetting a width needs no feature;
  ordinary filled triangles and rasterizer discard do not consume it.
- NVN post-snap conservative coverage requires `VK_EXT_conservative_rasterization`
  and uses the largest supported quarter-pixel dilation up to the request.
  A smaller dilation can miss pixels; a host that covers degenerate triangles
  or adds a base overestimate can cover extra pixels. The runtime warns once
  for each difference and reports affected draws per present. Pre-snap
  modes and conservative non-fill polygon modes also stop. Turning coverage
  off does not erase the programmed dilation.
- Guest threads run on host threads, scheduled the way Horizon schedules
  them (`guests/switch/ksched.c`, a port of the logic of Ryujinx's
  KScheduler): each of the four cores runs one guest thread at a time, the
  highest-priority ready thread whose affinity mask allows that core, and
  threads of equal priority take turns only when one blocks or yields
  (svcSleepThread 0, -1 and -2). A thread waiting in an svc, an IPC request
  or a blocking Vulkan call gives its core up. Where Horizon preempts a
  thread at any instruction when a better one becomes ready, the runtime
  preempts it at its next svc or preemption point (a jump back closing a
  loop that calls, holds another loop or waits on memory, a computed jump,
  a recursive call; docs/abi.md section 14.1); the round robin of
  priorities 59 and 63 runs at svcs. A mutex owner inherits the priority of its waiters.

## Debugging guest code with gdb

With `debug.gdb=<port>` (`RELIFT_DEBUG_GDB`) the runtime serves the GDB remote protocol on `127.0.0.1:<port>` (`core/gdbstub.c`; the CPU layer's registers in `cpus/arm64/gdb.c`, the Switch layer's threads in `guests/switch/kthread.c`):

```
RELIFT_DEBUG_GDB=2345 <game> &
gdb -ex 'set architecture aarch64' -ex 'target remote :2345'
(gdb) info threads
(gdb) thread 3
(gdb) p/x $x0
(gdb) x/8gx $sp
(gdb) monitor sym 0x8960000
(gdb) continue        # Ctrl-C stops every guest thread again
(gdb) detach
```

A thread's registers are exact where it stopped at a system call or a runtime entry (the thread list says "stopped" or "waiting in the runtime", and pc is the system call's address). A thread stopped at a preemption check shows the registers of its last call, since lifted code keeps the rest in C locals. A guest thread that does not reach a safe point within 2 seconds (a long call-free loop) is listed as running. On x86-64 Linux hosts the server also takes breakpoints and write watchpoints:

```
(gdb) break *0x8960000        # the entry of a lifted function (monitor sym names it)
(gdb) watch *(long *)0x1025710000
(gdb) continue
```

A breakpoint must be a lifted function's entry: the server writes an int3 over the first byte of its host code, and a thread that reaches it stops with exact registers and pc at the function. Calls clang inlined into a caller in the same shard do not stop. A watchpoint protects the guest pages it covers; a guest store into the watched bytes stops its thread right after the store (registers of its last call boundary), as a data breakpoint does, and other stores to those pages run on after one stepped host instruction. Stores the runtime makes for the guest (system calls, the GPU mirror's readback) are not seen. A step (`stepi`, `next`) runs the thread to its next safe point or breakpoint, since lifted code has no single guest instruction to stop after. `sh tools/gdb/stub-test.sh` checks the server with a real gdb.

## Diagnostic snapshot

A snapshot complements the GDB server: one trigger writes one folder that says what the process held and did around that moment, and nothing stops. It is built in wherever the GDB server is (`RL_DEBUG_STUB`: dev, lane and debug-key builds; a player package has none of it) and costs nothing untriggered (one atomic load and a clock read per present, and a look for the trigger file twice a second).

Triggers: **F12** on the keyboard; on a controller, **hold Minus and click the right stick**; or create a file named `snapshot-now` in the save folder (`save.dir`, else the app's user folder), which the next present takes and removes. On a phone: `adb shell run-as <package> touch files/save/snapshot-now` (the app's save folder is its `files/save`; the snapshots go to `files/save/snapshots/`). `debug.snapshot` (`RELIFT_DEBUG_SNAPSHOT`) is the number of presents after the trigger the snapshot covers, default 3; 0 turns the triggers off. A log line `snapshot written to <folder>` confirms it. There is no on-screen indication.

The folder is `<save folder>/snapshots/<date>-<time>-p<present>/`. `index.txt` says in plain words what every file in it is. From the core (every guest): `settings.txt` (every setting's effective value and source), `build.txt` (the build stamp the program registered), `log_tail.txt` (the last 500 log lines), `picture.png` (the frame the window showed at the end), `memory.txt` (kernel totals, mappings by resident size, allocator), `heap.txt` (call sites that hold the live heap, when the heapsample library is preloaded: `LD_PRELOAD=<build>/heapsample.so`, built from `tools/heapsample/heapsample.c`; the snapshot finds its `rl_heapsample_dump`; read it with `tools/heapsample/report.py`), `threads_host.txt` (every host thread, its kernel state, what it sleeps in, CPU time). The Switch layer adds `threads_guest.txt` (every guest thread: state, core, priority, the lifted function at its saved pc, what it waits on, as `info threads` shows but without attaching), and the NVN layer adds `gpu.txt` (the GPU profile of each present of the window, per pass and per draw, from `gpu.profile` and `RELIFT_GPU_PROFILE_DRAWS` turned on for the window only), `batches.txt` (why each batch ended, the NVN commands replayed and the host Vulkan calls by command and per draw, per present), `memory_nvn.txt` (pipelines, libraries, shader modules, command sets, mirrors, staging, textures by size) and `trace/frame-<n>/` (a frame trace of one present in `RELIFT_NVN_TRACE`'s format: `nvn_trace.py` and the replay tools read it). The profile and the trace slow the covered presents; they are turned off again when the window ends.

A guest adds its own parts with `rl_snapshot_register` (`core/snapshot.h`): hooks for the start of the window, each present, and the end (where it writes its files and announces each with `rl_snapshot_file`), and an optional `ready` hook that keeps the window open until the provider has what it needs. The core knows no guest, CPU or GPU concept.

## Hang report

A Switch program writes a hang report to the log when it gets **SIGUSR2** (`kill -USR2 <pid>`; Linux, macOS and Android hosts, every build), and once by itself when a guest thread has waited for one mutex longer than `RELIFT_HANG_AFTER` seconds (the setting `debug.hang_after`; default 60) while no guest thread was woken for as long. Nothing stops: a report thread reads the kernel's state (waiting up to 1 s for the kernel lock, then without it, and saying so). Every line starts with `hang report: `.

It names what host stacks cannot: the thread that holds a guest mutex. For every guest thread: its id, the handle its mutex words hold, priority, core, and its state (running lifted code, runnable, in host code outside the scheduler, or blocked and on what: svcArbitrateLock with the mutex address, a condition variable, svcWaitForAddress with the word, svcWaitSynchronization with its objects, sleep, exited) with how long it has been blocked, and its saved pc and lr. Then, for every thread blocked in svcArbitrateLock, the mutex chain: the mutex word (owner handle, bit 30 for waiters), the thread that handle names and its state, and on while the holder itself waits for a mutex. It flags `CYCLE` (threads that wait for each other's mutexes), `MISSING HOLDER` (the handle names no thread any more), `EXITED HOLDER` (the holder exited without unlocking) and `UNLOCKED` (the word holds no owner under a waiter, a lost wakeup), and counts them on the closing `end:` line. Each thread of a chain gets its guest backtrace (pc, lr, then the guest frame records x29 points to, with module offsets and lifted function names) and its host backtrace with the host thread id (each thread takes its own in the SIGUSR2 handler; match it with `eu-stack -p <pid>`).

```
hang report: thread 3 waits for mutex 0x198000100: word 0x40008000 (owner handle 0x8000, waiters bit set)
hang report:   held by thread 2: blocked in svcArbitrateLock on mutex 0x198000200, for 92.4 s
hang report:   thread 2 waits for mutex 0x198000200: word 0x40010001 (owner handle 0x10001, waiters bit set)
hang report:   held by thread 3: blocked in svcArbitrateLock on mutex 0x198000100, for 92.4 s
hang report:   CYCLE: threads 3 -> 2 -> 3 wait for each other's mutexes (a deadlock)
```

SIGUSR2 also reaches the handler that was there before (the heapsample library's dump still happens). The capture interrupts the threads it asks; their waits restart.

## Capturing with RenderDoc

RenderDoc hides `VK_EXT_external_memory_host`, so under it the Switch 2 graphics layer must mirror its memory pools (`nvn.memory`). Run the program under RenderDoc's layer, with the mirror forced for a Switch 2 game, and name the frame to capture:

```
ENABLE_VULKAN_RENDERDOC_CAPTURE=1 RELIFT_NVN_MEMORY=mirror RELIFT_RENDERDOC_CAPTURE=1200 <game>
```

Under RenderDoc's layer the window uses X11 (the layer offers no Wayland surfaces, and without a swapchain every frame goes through host memory), the core device turns on `VK_EXT_debug_utils`, and the Switch 2 layer labels each draw and dispatch with the guest command it replays (`draw set <n> cmd <i> (<NVN call>) vs <key> fs <key>`, the first 8 hex digits of each program key) and names each image made for a guest texture or render target (`nvn 0x<GPU address> format <NVN format> <w>x<h>x<d>`, then `depth` and `target` where they apply). The mirror needs a shader table made for the run's own `shaders/device.json` (RenderDoc also hides some device features): a table made for a device that imports guest memory stops the run with an error saying so.

NVN debug groups and markers appear alongside these generated labels. The layer copies the guest strings during recording and keeps graphics and compute domains separate. Texture and sampler names follow the host images and samplers created later. NVN buffers are slices of a pool, so the last buffer name on a shared Vulkan buffer wins. For a tool other than RenderDoc, such as Nsight, set `RELIFT_VK_LABELS=1` before launching. Without `VK_EXT_debug_utils` the names and groups do nothing.

The capture is written to `renderdoc.capture_dir`, by default the `captures` folder of the user data folder, as `<app>_capture.rdc`. Open it with `qrenderdoc file.rdc`, or script it: `qrenderdoc --python script.py` with the `renderdoc` module opens the file, lists the draws and reads textures and buffers (run it under `xvfb-run -a` for no window). The in-application API header is vendored in `third_party/renderdoc` (MIT, see its NOTICE); `core/capture.c` finds `RENDERDOC_GetAPI` in the library the layer loaded into the process and links nothing.

## Profiling the GPU

The `gpu.profile` setting (`RELIFT_GPU_PROFILE=1`) times where a Switch 2 game's GPU time goes, in parts that add up
to each batch's span on the GPU. Every batch the graphics layer submits writes a timestamp at its start, before and
after each render pass, after each group of dispatches, after each transfer the layer records (uploads, write-backs,
the upscaler, the present copy) and at its end; each timestamp waits for the work before it. Every 5 seconds the log
has, per present:

```
GPU profile per present: batches 49.81 ms in 7.1 batches, between batches 35.75 ms, presenter 19.91 ms (36.81 presents)
GPU profile    9.72 ms   12.0 per present  pass 1920x1080 c1 9 draws fs 8478dea7
GPU profile    2.65 ms   78.5 per present  cs f1d2d75c
```

`batches` is the sum of the batches' spans and the lines below rank its parts: a pass by its size, color attachment
count, depth, draws and first fragment program; dispatch groups by their programs (`cs <key>`); transfers by name;
and commands with no timestamp of their own by the kinds recorded (copies, clears, `batch end`). `between batches` is
the GPU clock from one batch's end to the next one's start: other work ran then (the presenter, another process) or
nothing was queued, so it is scheduling, not the game's work. `presenter` is the GPU time of the presenter's own
command buffers (the picture's copy to the window, the post-processing, the on-screen controller) and how many it drew
per game present. Timestamps inside a render pass are not used: on a tiling GPU they do not tell when a draw ran. The
timestamps serialize the work they separate, so a run with the profile on is slower; compare parts, not the frame
rate.

Two more lines say what held the GPU idle between batches and what the game's threads waited for:

```
GPU profile between batches 19.19 ms: fence wait 0.01, NVN lock 0.00, waiting for a guest core 0.10, guest kernel wait 6.25, present pacing 0.55, replay 0.32, present 0.51, from vkQueueSubmit 2.74, submit thread queue 0.05, game code 8.66 (GPU clock placed within 0.21 ms)
GPU profile wait    1.29 ms    6.8 per present  the next batch slot
```

Each gap from a batch's end to the next one's start is split, on the host's clock, into the time after the next batch
reached vkQueueSubmit, its time queued for the submit thread, and before that what the thread that recorded it was
doing, by its first match: a fence wait, the NVN lock, waiting for a guest core, a guest kernel wait (svc waits and
sleeps), present pacing, replay, the present; the rest is the game's own code. Without calibrated timestamps the GPU's
clock is placed by the batches themselves (none starts before its vkQueueSubmit call, none ends after its fence is
seen); the bound's spread is in parentheses, and a window where the bounds cross (the GPU clock paused, as Adreno's
does while it sleeps) logs why instead. `wait` lines rank the source lines (or the named calls) where the game's
threads blocked on a batch.
A `by kind` line sums the parts per present by kind (render passes by their target size, dispatches, copies), and a
`replay thread cpu` line gives replay's own CPU time and page faults, so replay's wall time minus it is its waiting.

## GPU memory report

`gpu.profile_memory` (`RELIFT_GPU_PROFILE_MEMORY=1`, with `gpu.profile` on) answers "what is the GPU waiting on over the
bus, and why" in one run. The accounting is the core's (`core/gpumem.h`) and knows no guest and no graphics API: a GPU
layer names the pools its commands bind (`rl_gpumem_bind`, with where the pool lives), hands over the time of each
interval the profile measures, and counts its transfers and fallbacks; the Switch layer's NVN code does it today, and
another guest's GPU layer calls the same functions. Off, every call is a test of one flag. The profile's timestamps
already slow the game; the report adds a table lookup per binding.

Every report interval it logs three things, per present:

```
GPU memory per present: 7.10 ms summed over the timed intervals (each timestamp waits for the work before it, so this is profile time, not frame time): host memory with stores or atomics 2.60 ms, host memory loads only 1.20 ms, device memory only 3.30 ms
GPU memory per present: uploads 1.1 MiB, readbacks 0 B, mirror uploads 0 B; full-readback fallbacks: all-store 0.00, unmarked store 0.00, write ranges lost 0.00, device may write 0.00
GPU memory    2.60 ms   78.5 per present  cs b144ae36: host memory with stores or atomics
GPU memory     pool 0x1a2000000 (host, 32.0 MiB): 32.0 MiB bound, load+store+atomic
GPU memory pool pool 0x1a2000000 (host): GPU reads 78.5 (2.5 GiB bound), GPU writes 78.5 (2.5 GiB bound), CPU pages written 3.0 per present
```

- The ranked lines are the profile's own labels (`pass ...`, `cs <key>`, `draw ...` with `RELIFT_GPU_PROFILE_DRAWS`) with
  their ms and count per present, then each binding of the interval: the pool, where it lives (`host`: host memory
  the device reads and writes over the bus; `device mirror`; `device-local`; `placed`), the pool's size, the bytes bound
  (bindings of one pool in one interval are summed up to the pool's size; a compute base binds from its address to its
  pool's end) and the use: `load`, `store`, `atomic`. A
  binding says what the program may do with it, not what it did. A store through addresses the program builds is listed
  as a line `+ accesses outside the listed bindings: not attributed`, so a list of pools is never read as the whole set.
- The first line sums the timed intervals of one present. Each timestamp waits for the work before it, so the sum is the
  profile's own time, which can far exceed the frame time: read it as a split, not as a frame cost.
- The split attributes an interval's time to its worst binding: a binding in host memory with a store or an atomic
  first, then one with loads only, else device memory only. A pass that stores to or issues atomics on host memory
  waits on the bus for each; the same pass on a device mirror does not.
- The fallbacks count the batches whose writes the layer could not name and so read back whole: `all-store` (a stage
  stores through built addresses and marks no pages), `unmarked store` (such a program with no page marks), `write
  ranges lost` (the batch's write ranges overflowed) and `device may write` (the device may write while the batch is
  pending). Uploads are the bytes the layer copied from guest memory for draws and images; readbacks and mirror
  uploads are the bytes a mirror moved each way. In `mirror on demand`, `read from staging for pending shadows`
  counts bytes the CPU copied to refresh existing shadows when a pending piece landed or was discarded. A clean
  covering replacement skips this copy for the superseded bytes. Do not add this count to the device transfer size.
- Per pool, `GPU reads` and `GPU writes` count commands that bind it with that use (and the bytes bound, summed),
  `CPU pages written` the 4 KiB pages the guest wrote since the last report, from the write tracker: a write opens its
  group of 16 host pages, so a count is rounded up to that. Pools in host memory are tracked while the report is on, so
  the first writes after a pool's creation are not counted. Read a placement choice off it: a pool the GPU writes or
  atomically updates every present and the CPU rarely writes belongs in device memory; a pool the CPU writes each
  present belongs where the CPU's writes are cheap.

The Switch layer also logs where the device memory of its host images goes, with each per-present report and no
setting:

```
host images: 6076 holding 13307.4 MiB of device memory, 0.0 MiB of it in system memory (0 moved to the device, 0.0 MiB; 1 retired, waiting to be freed); pool 0x10bd42dd28: 4397 images over 4397 addresses, 9959.8 MiB (0.0 MiB sharing an address); ...
```

Each image has device memory of its own, so the three pools named (those whose images hold the most) cost the sum of
their images, not the pool's size; `sharing an address` is what images placed over the same storage address as a
larger one add (a render target pool reused for several formats or sizes). Compare two runs' lines (a setting on and
off) to name what a change adds to the device memory.

`RELIFT_NVN_SYNC_SYSMEM=1` (opt-in while it is measured) places the images the registered-texture sync makes for
textures nothing else has looked up (single-sample color images only) in system memory, which the GPU samples over the
bus, where the device has such a memory type (a discrete GPU; on unified memory nothing changes). The first lookup of
such an image by any other path (a draw's handle bind, a render target, a copy, DLSS) moves it to device memory: a
copy on the GPU into a new image, whose views the texture set slots and render target state take. `in system memory`
and `moved to the device` in the line above count them; the snapshot's images.tsv has a `sysmem` column.

Decoded ASTC (on a host that cannot sample ASTC, each ASTC texture is decoded into an RGBA8 image, 4 to 16 times the
guest's bytes) always follows that placement, without the setting: an image the registered-texture sync makes lives in
system memory until a draw, a copy or a render target uses it, and one that nothing but the sync has used for 300
presents (and the GPU never wrote) goes back to system memory, at most 256 MiB every 30 presents. A move is a copy on
the GPU of every level and layer, so the texels and every slot naming the image stay the same, and no image is ever
freed this way: a handle any program reads still finds its image. `decoded ASTC moved back to system memory` in the line
above counts them. Ocarina's field on an RTX 3090: the game's device memory peak 11.7 GiB, from 16.1 to 18.5 GiB with
every decoded image in device memory.

## Where a thread waits (Android)

`runtime/tools/offcpu.py` sums a thread's off-CPU time by stack from a simpleperf profile. Record with
`simpleperf record -p <pid> -e cpu-clock --trace-offcpu --call-graph fp --duration 10`, write the report with
`simpleperf report-sample --show-callchain -i perf.data > rs.txt`, and read it with the build's unstripped library:

    python3 -I runtime/tools/offcpu.py rs.txt --lib <build>/android-arm64/libfe.so --threads
    python3 -I runtime/tools/offcpu.py rs.txt --lib libfe.so --pick nvn_vk_run --others --no-kernel --depth 6

`--threads` lists each thread's off-CPU and on-CPU time; `--pick nvn_vk_run` takes the render thread. Frames are named
by llvm-addr2line with their inline chains, so the runtime's hidden functions get their own names, not the nearest
exported symbol's. The intervals come from the context switch records, since simpleperf samples only some switches
out; an interval it did not sample shows as `(no stack sampled)`. `--others` keeps frames of other libraries (the
driver, libc) by their symbols. `python3 -I runtime/tools/test_offcpu.py` tests it.

## Comparing a library's outputs

`python3 -I runtime/tools/libcompare.py <cases.toml> [--lib <library>] [--ref-lib <library>] [--report <json>]` runs the exports of a native host library (a lifted library from library mode, a native rebuild, a mock) on captured input files and compares what each export writes against a reference: one captured output file per output buffer, or another library run on the same arguments. A case names the export, its arguments (`in:<file>`, `out:<bytes>`, `inout:<file>`, `i32:`, `u32:`, `i64:`, `u64:`, `f32:`, `f64:`), the return value to expect, the element type of the outputs (`bytes`, `u8`, `i16`, `u16`, `i32`, `u32`, `f16`, `f32`, `f64`) and how to compare: `exact` (the bytes; the default), `abs` (largest absolute difference within `tol`) or `rms` (rms of the difference within `tol`). Each line gives the count of differing elements, the largest and rms difference, the rms of the reference and the first difference. Exit status 0 passes, 1 a case differs, 2 a file, the case file or the library is unusable. Nothing in the tool knows a vendor: the inputs and reference files stay with the project that owns them. Its test is `runtime/tools/test_libcompare.py`.

## Native against lifted, per guest function (Windows)

`runtime/tools/win_profdiff.py` puts the cycles of each guest function of one Windows module side by side, natively
and lifted, from two `perf record -e cycles:u` runs dumped with
`perf script --show-mmap-events -F comm,pid,tid,ip,dso,period`:

    python3 -I runtime/tools/win_profdiff.py --native native.script.gz --guest <game>/mono-2.0-bdwgc.dll \
        --lifted lifted.script.gz --image <build>/windows-x64/bin/mono-2.0-bdwgc.dll \
        --host <build>/windows-x64/m/1/host.dll --pdb <build>/windows-x64/m/1/host.pdb

Native samples are named by the guest's `.pdata`, with chained entries (hot and cold parts of one function) counted
under their primary function; lifted samples by the build's PDB procedures, `win_<guest address>[_partN]`, under the
`.pdata` function holding that address. Without the chaining, a split function's body looks like code the native
run never executes. The first line gives each side's total and the share of samples it named.
`python3 -I runtime/tools/test_win_profdiff.py` tests it.

## Running a lifted Linux program on Android

`relift build --target android-arm64` of a Linux project makes an app library but no app.
`runtime/tools/android/devtests/soload.c` runs it from `adb shell`: it loads the library and calls its `main`, with the
shell's standard streams, so a test program's output reaches the terminal. Its comment has the build and run lines.