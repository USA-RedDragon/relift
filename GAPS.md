# Open work

Work contributors can pick up, grouped by area. Relift accepts inputs such as executables, libraries and test programs. An entry describes what is missing, why it matters, where to start and how to check a fix. A guest or feature can have working code and still have gaps. The list is not a support table: see the [README](README.md) and [coverage](docs/reference/coverage.md) for what works. Recheck the current code before starting; an entry marked **check first** needs a test or a closer look before it needs a fix.

## How to claim a gap

Open an issue or use the existing one. Name the gap by its heading and say what you plan to change and how you will check it. Wait for the maintainer before starting anything marked medium or large or listed under [Coordinate first](#coordinate-first). A small fix marked **good first issue** can go straight to a PR if no one has claimed it and it does not touch work listed below.

Sizes: **small** is under about 300 changed lines or a few days' work, **medium** is up to about 1,500 lines, **large** is more, usually in several PRs.

The rules in [CONTRIBUTING.md](CONTRIBUTING.md) apply: exact behavior, no per-title fixes, and zero interpreted guest instructions at run time. Use synthetic or suitably licensed public inputs; check their licenses and pin fetched fixtures by hash. Do not commit retail code or data. Read the [licensing guide](docs/project/license.md) before adding third-party code or fixtures. Keep CI jobs under 15 minutes; split a job or speed it up rather than raising its limit.

## Coordinate first

These areas have active work. Open an issue and wait for the maintainer before changing them, even for a small fix.

| Area | Where |
|---|---|
| Native launcher builds, process control and updates | `launcher/src/`, `launcher/tests/` |
| Nintendo DS browser builds and gameplay | `launcher/web/`, `runtime/host/wasm/`, `runtime/guests/nds/` |
| Managed build tools and native library output | `relift/src/library.rs`, `relift/src/resources.rs`, `relift/src/xlate.rs`, `core/build/`, `launcher/src/components/` |
| Runtime packages, notices and package checks | `relift/licenses/`, `launcher/licenses/`, `scripts/ci/package_notices.py` and the release workflows |

Also coordinate before editing [PowerPC estimates](cpus/ppc/SPEC.md), the R5900 multiply, divide and root arithmetic fragments in `cpus/mips/gen/r5900-fpu.sail`, PS1 SPU voice code or [GBA bus contention](runtime/guests/gba/NOTICE). Read the code and notices for the provenance of those implementations and their calibration data. The separate [Mednafen development oracle](check/oracle/mednafen/README.md) retains its GPL-2.0-or-later patch.

## Index

| Area | Entries |
|---|---|
| [1. Guests](#1-guests) | Open work on existing guests, including WebAssembly and macOS |
| [2. CPU and GPU translators](#2-cpu-and-gpu-translators) | Instruction lifting, shader translation and graphics APIs |
| [3. Runtime and hosts](#3-runtime-and-hosts) | Native hosts (including PS4 for GameCube), browser gameplay, presentation and packaging |
| [4. Player features](#4-player-features) | Anti-aliasing, upscalers, save states, input, settings, menus and the launcher |
| [5. Tooling, CI and docs](#5-tooling-ci-and-docs) | Test ROMs, CI and package checks, build tools, commands and docs |
| [6. New guests](#6-new-guests) | NES, Genesis / Mega Drive, Super NES, Nintendo 3DS and Dreamcast |

---

## 1. Guests

### Switch

#### Missing system services (medium each)

- Missing: the service manager has no factory for `audin:u` (microphone), `nfc:*`, `caps:*` (album and screenshots), `sfdnsres` (DNS), `pdm:*` (play statistics), `btm:*` (Bluetooth management) or `ngc` (word filter). `nfp:user` and `ldn:u` are separate services. An unregistered name is reported and returns `SM_RESULT_NOT_REGISTERED`.
- Why: programs that need these services cannot use them. Where the console can report an absent device or an empty result, start with that behavior.
- Where: `runtime/guests/switch/services.c`, `runtime/guests/switch/sm.c` and `runtime/guests/switch/srv_*.c`.
- Read first: Switchbrew's pages for the service and the program's handling of its results. Start `pdm:*` with a measured query and reply; play statistics are not the same as the `prepo:*` report sink.
- Verify: IPC tests through `rl_svc`, including service opening, reply sizes and absent-device results; `make -C runtime test`.

#### Motion input (medium)

- Missing: HID keeps several fusion and accelerometer settings, but the six-axis start and stop calls are stubs. There is no motion port or path from host samples to the guest's shared-memory sensor buffers. Rumble is separate and works.
- Why: a program that reads a gyroscope or accelerometer cannot get live samples.
- Where: `core/input/src/native.rs`, `runtime/guests/switch/hid_priv.h`, `runtime/guests/switch/srv_hid*.c`, `runtime/host/window_sdl3.c`.
- Read first: Switchbrew's HID shared-memory and six-axis pages and SDL3's gamepad sensor API.
- Verify: feed scripted samples at known times and check both the samples and counters read from HID shared memory before start, while active and after stop.

#### Thread suspend (small)

- Missing: SVC `0x32` (`SetThreadActivity`) falls through to the unknown-SVC handler. A program cannot pause and resume another thread through the guest kernel.
- Why: A program that pauses a worker cannot control when it becomes runnable again.
- Where: `runtime/guests/switch/svc.c`, `runtime/guests/switch/ksched.c` and the kernel thread state.
- Read first: Switchbrew's SVC entry and the scheduler's runnable and wait states.
- Verify: an SVC test pauses another thread before and during a wait and shows it only runs after resume. Check invalid handles and activity values too.

#### Runtime loading of NRO modules (medium)

- Done: `ldr:ro` and `ro:1` register NRR records and map, relocate and unload NROs that the build lifted ahead of time. The build lifts every NRO a romfs NRR lists as its own module and treats the program as closed only when all of them are lifted. An unlisted or unbuilt module stops with its SHA-256 and is never interpreted. Tests: `relift/tests/e2e_ldrro.rs` (register, two loads, a callback through relocations, unload), `runtime/guests/switch/tests/test_loader.c` and `test_srv_ldrro.c`. A retail program with 126 listed NROs lifts all of them with no unlifted instructions.
- Missing: no retail program has loaded a module at run time yet; the first one tried stops on a missing shared font before its first `LoadModule`. A session holds at most 64 records and 64 mapped modules. `ro:1` shares `ldr:ro`'s table and has no behavior of its own.
- Why: a program that loads a module the synthetic fixture does not cover (several NRRs, many modules mapped at once, a module that imports another module's symbols) can still fail at run time.
- Where: `runtime/guests/switch/srv_ldrro.c`, `runtime/guests/switch/loader.c`, `relift/src/switch/closed.rs`, `guests/switch/formats/src/nrr.rs`.
- Read first: Switchbrew's RO service page and the `nn::ro` calls the program makes; the `ldr:ro` log lines name each module loaded and unloaded with its address.
- Verify: run a program that loads, calls and unloads several listed modules, and check the log lines and results; extend `e2e_ldrro.rs` with more than one NRR and a module that resolves a symbol from another loaded module.

#### Open fallback for the extension font (small)

- Missing: `pl:u` loads the player's system font first, then packaged fallback data. Without either for the `Nintendo extension` slot, it reports the missing font by name and returns not supported. The shipped fallback set does not include this slot.
- Why: a program that needs those glyphs cannot display them from the fallback alone.
- Where: `runtime/guests/switch/srv_pl.c`, `relift/src/switch/fonts.rs`.
- Read first: the fallback font licenses and coverage of the requested code points. Do not ship a system font.
- Verify: run without imported fonts; check the font type, glyph coverage and IPC readback. Confirm a player-supplied font still takes precedence.

#### Texture comparison on copied objects (small, check first)

- Missing: the NVN1 replacement compares descriptors found by object address; a copied object without a registered descriptor stops with "not a texture". NVN2 keeps the driver's own comparison. Check that copying the object is supported before changing NVN1.
- Why: Only a supported copy should produce the same comparison as the console.
- Where: `runtime/guests/switch/nvn/nvn_tex.c` (`nvnh_nvnTextureCompare`, `tex_of`).
- Read first: the driver's comparison and the texture registration rules.
- Verify: compare an initialized texture against itself, a copy and a distinct texture; compare the results with hardware.

#### Shader end detection (small, check first)

- Missing: `nvnProgramSetShaders` stops if it cannot find the end of a stage. A bad pool address and a valid shader the scan cannot end need separate checks. Check which case can occur with a valid input.
- Why: A valid shader should not stop at setup, and a bad pointer should not be mistaken for a scan error.
- Where: `runtime/guests/switch/nvn/nvn_prog.c` (`set_stages`) and `runtime/guests/switch/nvn/nvn_shader.c`.
- Read first: stage GPU-address translation and `nvn_shader_note`.
- Verify: capture the stage address and mapped range at a reproducible stop. Add a test for the actual failure and keep a named stop for malformed shaders.

#### Picture in the top-left of a larger surface (small, check first)

- Missing: the presenter scales to a destination rectangle. Test whether it fills a larger surface when a program renders a smaller picture and requests a full-surface destination.
- Why: A correct guest image can still occupy the wrong part of the window.
- Where: `runtime/guests/switch/srv_vi.c`, `runtime/guests/switch/nvn`, `runtime/core/present.c`.
- Read first: VI's reported dimensions and the source crop and destination rectangle handed to the presenter.
- Verify: reproduce in both console modes; log both rectangles and add a test for the stage passing the wrong dimensions.

#### 32-bit address spaces (large)

- Missing: `runtime/guests/switch/kmem.c` rejects the 32-bit address-space types at process start. The Switch frontend also uses AArch64 code and relocations; enabling an address-space type alone would not run AArch32 code.
- Why: a 32-bit executable cannot run.
- Where: `runtime/guests/switch/kmem.c`, `runtime/guests/switch/loader.c`, `guests/switch/guest/src/program.rs`, `cpus/arm32`.
- Read first: Switchbrew on process address-space types and the Cortex-A57's AArch32 instruction set.
- Verify: build and start a synthetic 32-bit NSO; check its address layout, relocations and SVC returns. Check new instruction forms with `relift-check`.

#### Exact preemption (large)

- Missing: the scheduler requests preemption, but lifted code gives up the core at an SVC or a preemption point. Some counted call-free loops have no check, so this is not arbitrary-instruction preemption.
- Why: code that depends on when a higher-priority thread takes over can run in a different order.
- Where: `runtime/guests/switch/ksched.c`, `core/emit/src/func.rs`.
- Read first: the preemption section of `docs/abi.md`; preserve the emitter's ability to vectorize counted loops where possible.
- Verify: a two-thread test with a high-priority wake-up inside a counted loop; measure the cost with the existing benchmarks.

#### Shared memory on large host pages (medium)

- Missing: a view that fills only part of a host page needs the rest free. Once the shared object is mapped, a second view at a different offset in a host page is refused.
- Why: legal guest layouts can fail on Apple and Android hosts with larger pages.
- Where: `runtime/guests/switch/kmem.c` (`shmem_map`), `runtime/core/vm.c`.
- Read first: the guest and host alignment checks and the existing shared-memory tests.
- Verify: `switch_tests` with `RELIFT_HOST_PAGE=16384` and `65536`; add adjacent mappings and mismatched view offsets and check writes through both aliases.

### Switch 2

Coordinate changes in NVN2 and its services first. The Switch entries above cover shared services.

#### Inline software keyboard and dictionaries (medium)

- Missing: the applet runs text checks through interactive storage and has tests for reject and accept. But `swkbd_start` terminates the inline keyboard mode, and custom dictionaries are not used for suggestions. The SDL panel has a renderer path for on-screen controls; check that flow on Android rather than assuming it needs scripted text.
- Why: a program that uses inline editing cannot open a keyboard, and one that supplies its own word list gets no suggestions from it.
- Where: `runtime/guests/switch/srv_am_swkbd.c`, `runtime/core/textentry*.c`, `runtime/host/window_sdl3.c`.
- Read first: the applet's mode, config and work-buffer formats and the existing tests in `runtime/guests/switch/tests/test_srv_am.c`.
- Verify: add an IPC test for the inline lifetime and one for a custom list. Run a synthetic program that opens, edits, rejects and confirms text with touch controls active.

#### Shading-rate images and palettes on other devices (medium)

- Missing: the NV extension path is wired; the KHR path works if the attachment supports the whole palette at the chosen sample count and the active viewports use the same palette. Otherwise the draw stays at full rate. The palette selected by a shader-written table index is still inferred.
- Why: programs that use coarse rates lose that work saving on the fallback; unsupported modes need a comparison to distinguish speed loss from a picture difference.
- Where: `runtime/guests/switch/nvn/nvn_draw.c` (`nvn_shading_rate_state`), `runtime/guests/switch/nvn/nvn_vk.c` and `runtime/guests/switch/nvn/nvn_pipe.c`.
- Read first: the rate codes in NVIDIA's class header, Vulkan's NV and KHR contracts, and the existing native versus KHR tests.
- Verify: compare image and invocation counts for mixed viewport palettes, multisampled draws and a no-extension host. Use hardware for the shader-selected index.

#### GPU counter reports on unsupported draw paths (medium)

- Missing: reports can already wait for GPU completion without blocking every draw. Types 9 and 14 are not unconditional zeros: some tessellation and transform feedback paths still stop when the host cannot count exactly. Draws converted to lists can also stop on a counter report because the console's count is unmeasured.
- Why: a program may wait on a counter or use it to decide what to draw next.
- Where: `runtime/guests/switch/nvn/nvn_counters.c` (`nvn_counters_begin_draw` and report handling).
- Read first: the query pool and report tests; check which Vulkan capability controls each counter.
- Verify: reset, draw and read back each affected counter with and without the host capability. Compare the converted primitive cases with hardware.

#### The program's own DLSS, translated (large, check first)

- Missing: the replay path dispatches lifted kernels and has a `RELIFT_DLSS_NO_LAUNCH` stop. A known-answer dispatch and a bounded device run are still needed to check the result and show the launch finishes.
- Why: using the original network takes more than translating the kernel; launches on a supported device must finish and produce the right output.
- Where: `gpus/nv`, `gpus/sm86`, `runtime/guests/switch/nvn/nvn_dlss.c`.
- Read first: the recorded launch path and existing kernel known-answer tests. Do not launch an unproven kernel on a device that cannot be reset safely.
- Verify: isolate the dispatch, compare output to a known answer, then run a bounded supervised check on the affected device class.

#### Exact fast matrix operations on more devices (medium)

- Missing: the translator has probed cooperative-matrix paths, including shape-specific paths for RDNA, and an exact software fallback. Shapes or arithmetic that fail a probe still use software. Add a fast path only for an exact match.
- Why: matrix-heavy kernels can remain slow even on devices with matrix instructions.
- Where: `gpus/nv/src/translate/mma.rs`, `gpus/nv/src/translate/mma/rdna.rs`, `gpus/nv/src/translate/host.rs` and the Switch NVN device probes.
- Read first: the layout and arithmetic probes and the fallback's known-answer tests.
- Verify: compare the candidate to the exact path on mixed signs, cancellation, subnormals and special values. Show the unsupported case still takes the fallback and measure the cost of both paths.

#### Speed of a large Switch 2 program (large, check first)

- Missing: the memory mirror and RenderDoc trigger are already in the tree. Measure one in-engine scene before assigning work to GPU replay, shaders or the CPU.
- Why: The slow stage is not known until the same workload has been measured on both sides.
- Where: `runtime/guests/switch/nvn`, `runtime/core/present.c` and `runtime/README.md` (RenderDoc capture).
- Read first: the NVN per-stage timing and the fixed-step pacing settings.
- Verify: use the same input, scene, resolution and graphics options for paired runs. Compare frame time and picture output; prerendered video is not an engine workload.

#### Dull specular highlights on characters (small, check first)

- Missing: there is no isolated draw that shows whether specular lighting differs from hardware. Establish that first, then check the shader instructions, texture interpretation and render state.
- Why: A specular difference can start in the shader inputs or render state, not necessarily in the translated arithmetic.
- Where: `runtime/guests/switch/nvn/nvn_draw.c`, `gpus/nv` and `gpus/sm86`.
- Read first: the draw's captured shader inputs and render targets.
- Verify: compare the same draw with hardware, isolate the first differing value and add a shader or draw test for it.

#### A moved or bare build binary loses its data (small)

- Missing: Shader tables already get stamp and ABI checks when opened, but an unopened table can still be reported as absent without an early startup error. Check which required side files can be found or named when a build is moved. A pipeline cache is optional.
- Why: a built program can get far enough to open a window before the missing data becomes clear.
- Where: `runtime/guests/switch/loader.c`, `runtime/guests/switch/nvn/nvn_shader.c` (`open_table`), `relift/src/build.rs`.
- Read first: asset paths for a normal package and the shader table's fallback search.
- Verify: Start a fixture from another working directory. Move only the executable, then restore it and remove each side file in turn. Compare diagnostics for missing and incompatible required files. Removing only a cache must still work.

#### Console-only values (small to medium, needs a capture)

- Missing: some values are inferred rather than measured on a console. Examples are the vertex registers past the bound count and the shading-rate tile size (palette selection is covered above). The code sets unused vertex attributes to constants; a console test should confirm the rule.
- Why: a wrong inferred value can change a picture without a report.
- Where: `runtime/guests/switch/nvn/nvn_draw.c` and `runtime/guests/switch/nvn/nvn_pipe.h`; look for `inferred:` in the service and graphics code.
- Read first: the source and assumption in the comment for the chosen value.
- Verify: isolate the command in a console test and keep its measured output as a test vector. Until then, leave the value labeled `inferred:`.

### Game Boy and Game Boy Color

#### Unsupported cartridge mappers (small to medium each)

- Missing: MMM01 (0x0B to 0x0D), MBC6, MBC7, Pocket Camera, TAMA5, HuC3 and HuC1 are marked unsupported. A runtime header entry alone is not enough: the device library also constructs the cartridge.
- Why: ROMs using these mappers need their banking rules and, for some mappers, new devices such as an accelerometer, clock or camera.
- Where: `runtime/guests/gb/cart.c`, `runtime/guests/gb/mbc.c`, `guests/gb/formats`, `guests/gb/devices`.
- Read first: Pan Docs and the device library's cartridge interface.
- Verify: add synthetic banking and device cases in `runtime/guests/gb/tests/test_mbc.c`, then a permitted public test ROM through `scripts/ci/gb-corpus.sh` where one exists.
- **Good first issue:** MMM01 banking.

#### Link cable, printer and infrared (medium)

- Missing: the device library handles the local serial registers and timing, and the test harness can capture bytes. The built program has no endpoint for another instance or a printer and no host link for infrared.
- Why: link features cannot communicate with another device.
- Where: `runtime/guests/gb/io.c`, `runtime/guests/gb/gbdev.c`, `runtime/guests/gb/exact/gbmain.c` and the device library's host interface.
- Read first: Pan Docs on serial and infrared; agree on a transport first.
- Verify: two headless programs exchange bytes using internal and external clocks, then still pass the public serial test ROMs.

#### Super Game Boy presentation and input (small to medium)

- Missing: `sgb` and `sgb2` select hardware models in the device library, but the host bridge gives it one button state and exposes the handheld frame. Prove the packet-level behavior first; there is no host path for the border or SGB multiplayer.
- Why: A handheld image and one controller do not exercise the console presentation and multiplayer path.
- Where: `guests/gb/devices/src/lib.rs`, `runtime/guests/gb/gbdev.c` and `runtime/guests/gb/exact/gbmain.c`.
- Read first: Pan Docs on SGB packets and the `samesuite_sgb` CI cases.
- Verify: test a palette packet, a visible border and an independent second controller against known answers, not just post-boot register state.

### Game Boy Advance

#### Discovery of code copied into EWRAM (medium)

- Missing: analysis already lifts some RAM copies, including a tested DMA3 copy into EWRAM. Test code copied into EWRAM by other means and entered through a register branch; the DMA3 case does not cover those transfers.
- Why: the program stops as soon as it enters copied code that was not lifted.
- Where: `guests/gba/analyze`, `cpus/arm32/analyze`; compare the build-time boot trace in `core/analyze`.
- Read first: how the analyzer assigns a copied range its runtime address and follows the transfer into it.
- Verify: build and run a synthetic ROM with that copy and transfer. Check `--stats` for `misses 0` and verify the copied routine's result.

#### Sound unit: sample alignment over a full program run (small, check first)

- Missing: register scripts check the mixer but do not check whether sample timing stays aligned with the oracle across a full run.
- Why: A small clock error can accumulate even if short mixer tests pass.
- Where: `runtime/guests/gba/apu.c`, `runtime/guests/gba/run/gbamain.c`, `runtime/guests/gba/tests/test_apu.c`, `check/oracle/nba`.
- Read first: the sample clock and WAV recording path on both sides.
- Verify: replay the same inputs at the same guest cycles and identify the first mismatch without realigning in the middle.

#### Cartridge GPIO and sensors (medium)

- Missing: cartridge-space reads go to ROM, save memory or EEPROM; the cartridge GPIO registers and device protocols are not modeled. The GPIO-looking serial register is a different port.
- Why: cartridges with a clock, solar sensor, gyroscope, tilt sensor or rumble do not get the expected signals.
- Where: `runtime/guests/gba/mem.c`, `guests/gba/formats` and the host input model.
- Read first: GBATEK's GBA cartridge GPIO and individual sensor protocols.
- Verify: a synthetic ROM reads a deterministic clock or sensor input and checks control, direction and data bits against the documented response.

#### Serial and link cable (medium)

- Missing: `serial_set` keeps register bytes and pin masks; it does not schedule a transfer, clear the start bit on completion or raise a serial interrupt. The multiboot SWI does not transfer data either.
- Why: link features, multiboot and wireless adapters cannot communicate.
- Where: `runtime/guests/gba/io.c`, `runtime/guests/gba/bios/swi.c` and the scheduler.
- Read first: GBATEK's serial modes; agree on a transport with the maintainer.
- Verify: two headless programs exchange a word, with busy-bit and IRQ timing checked; follow with a multiboot test.

#### BIOS sound-driver calls (small each)

- Missing: the high-level BIOS dispatch does not implement the sound-driver calls `0x1A` to `0x1E` and several later calls. Some implemented sound calls are partial.
- Why: software using the BIOS sound driver can lose sound or misbehave.
- Where: `runtime/guests/gba/bios/swi.c`, `runtime/guests/gba/run/cpu.c`, `runtime/guests/gba/tests/test_irq.c`.
- Read first: GBATEK and public console records. Do not use dumps of BIOS code.
- Verify: add a hand-built input for each implemented call and check registers, written memory, cycles and IRQ behavior.

#### Missed code: hot-load and discovery recall (medium)

- Missing: a shipped miss stops with a report, and the GBA build is not connected to the development hot-loader. CI does not compare discovery recall with executed instructions on a public corpus.
- Why: every missed entry is a stop. A recall check catches regressions across ROMs.
- Where: `guests/gba/analyze`, `cpus/arm32/analyze`, `relift/src/gba.rs`, `relift/src/dev.rs`.
- Read first: GBA's missed-code path and the development build's hot-load unit contract.
- Verify: compare oracle traces with discovered addresses in `check/` only; report recall and check that no emitted instruction overlaps a different executed instruction.

#### Timing accuracy (medium to large)

- Missing: contention and prefetch have models, and tests use console records; some BIOS event positions are estimates. More hardware timing cases are needed for PPU memory contention and prefetch, not a second bus model.
- Why: timing differences can shift an interrupt past the instruction that expects it.
- Where: `runtime/guests/gba/contend.c`, `runtime/guests/gba/bus.c`, `runtime/guests/gba/dma.c`, `runtime/guests/gba/bios/swi.c` and `runtime/guests/gba/tests`.
- Read first: GBATEK timing and `runtime/guests/gba/tests/console_timing.h`.
- Verify: add console traces for a specific contention or BIOS timing gap, then replay them with the existing ones unchanged.

#### Green swap (small)

- Missing: the PPU keeps the green-swap register bit but does not swap the green components of adjacent output pixels.
- Why: a program using the display effect draws different colors.
- Where: `runtime/guests/gba/ppu/ppu_io.c` and the scanline output path.
- Read first: GBATEK's Green Swap register and the `gba` coverage notes.
- Verify: draw known colors on adjacent pixels and compare enabled and disabled frames with hardware, including a write during a scanline.

### Nintendo 64

#### Alternative controllers and accessories (medium)

- Missing: Transfer Pak, mouse, Randnet keyboard, train controller and VRU. The Bio Sensor has a simulated pulse, not physical input. The browser input transport still exposes only `p1`.
- Why: software that requests those devices sees a disconnected or unsupported device.
- Where: `runtime/guests/n64/pif.c`, `runtime/guests/n64/pad.c`, and `runtime/guests/n64/pak.c`.
- Read first: N64brew's Joybus and PIF pages and libdragon's pad code.
- Verify: compare device-specific commands and state with hardware, then exercise the packets and configured input in a synthetic guest.

#### Cartridge checksums and high-level boot state (small)

- Missing: The cartridge checksum table covers 6101, 6102, 6103 and 6106. Other header variants are not checked. The high-level startup state for unrecognized boot code needs independent hardware coverage.
- Why: Header checks and startup state are separate. A valid cartridge can pass one and still fail the other.
- Where: `guests/n64/formats/src/cic.rs` and `runtime/guests/n64/machine.c`.
- Read first: The cartridge header layout and the runtime's initial register and memory state.
- Verify: Add a synthetic checksum fixture with a known header answer and check that a changed payload fails validation. Separately compare the high-level startup state with a console observation.
- **Good first issue:** a measured checksum variant.

#### RDP exactness and timing (large; coordinate)

- Missing: parallel-rdp consumes commands for the picture. `dp_render` finishes whole commands at submission and raises the interrupt at Sync Full there; it does not model hardware completion times or incremental fetch behind `CURRENT`.
- Why: code that polls a busy bit or waits for a DP interrupt can run at the wrong time.
- Where: `runtime/guests/n64/sp.c` and `runtime/guests/n64/rdp/prdp.cpp`.
- Read first: Sync Full and DP busy behavior and the existing command queue code.
- Verify: measure busy bits, `CURRENT` and IRQ timing on hardware; compare RDRAM and frame hashes with the ares reference.

#### 64DD support (large)

- Missing: the peripheral address range goes to the cartridge path; there is no disk controller or disk format reader. Naming the 8303 boot variant is not disk support.
- Why: a disk program has no drive from which to boot or read.
- Where: `runtime/guests/n64/machine.c`, `runtime/guests/n64/pi.c`, `runtime/guests/n64/cart.c`, and `guests/n64/formats`.
- Read first: n64brew's 64DD pages and the PI bus wiring.
- Verify: parse a synthetic disk image, then read a sector through the controller and verify interrupt order before attempting a boot.

#### TLB-mapped code discovery (small investigation)

- Missing: the analyzer derives segments from boot, copies and PI DMA and treats an abstract TLB miss as unknown memory. It does not establish that a copied segment is executable at a TLB alias installed by guest code.
- Why: an entry reached only through that alias can be missed despite runtime TLB support.
- Where: `guests/n64/analyze/src/analysis.rs`, `guests/n64/analyze/src/eval.rs`, `runtime/cpus/mips`.
- Read first: segment lookup and runtime TLB translation.
- Verify: a synthetic ROM that installs a TLB entry and calls the same RDRAM instructions through the alias; require zero missed code and the correct exception without the entry.

### Nintendo DS

#### Wi-Fi (large)

- Missing: firmware contains a calibration block and the interrupt bit exists, but the ARM7 decoder excludes the Wi-Fi MMIO window. There is no device to probe or exchange packets with.
- Why: Programs that use the wireless registers cannot reach the expected device behavior.
- Where: `runtime/guests/nds/mem.c` (`decode7`), `runtime/guests/nds/io.c`, `runtime/guests/nds/sysreg.c`, `runtime/guests/nds/firmware.c`.
- Read first: GBATEK's wireless communication section; agree on a transport before adding peers.
- Verify: match RF-less register and interrupt behavior first, then public Wi-Fi tests and a two-peer exchange.

#### Microphone (small to medium)

- Missing: the SPI touch controller uses a fixed auxiliary-channel level and has no host audio capture input. The power-chip registers by themselves do not provide samples.
- Why: microphone checks and microphone-driven input see no sound.
- Where: `runtime/guests/nds/spi.c` (`touch_value`, `power_byte`) and the host audio/input layer.
- Read first: GBATEK's touch-controller and microphone sections.
- Verify: feed a scripted waveform through the enabled channel and verify both ADC widths, timing and disabled behavior.

#### DSi mode (large)

- Missing: the header reader stores the unit code, but the loader uses the DS ARM9/ARM7 sections and DS memory map. It does not run the DSi-specific CPUs, memory, SD or camera hardware.
- Why: a program needing DSi mode cannot use those devices, even if its DS-compatible part imports.
- Where: `guests/nds/formats/src/header.rs`, `guests/nds/guest`, `runtime/guests/nds/mem.c`.
- Read first: GBATEK's DSi mode and extended cartridge header sections; agree on a first boot milestone.
- Verify: a synthetic enhanced image whose DS and DSi paths give different results; check which path is selected and its memory map.

#### Backup chip coverage (small to medium)

- Missing: EEPROM, FRAM and three serial flash sizes are modeled. `nds_bk_set` has no NAND-style device, and the serial command model does not handle cartridge infrared passthrough. Chip identification uses a fixed flash ID family with size codes.
- Why: a program can pick the wrong save protocol, fail to save or see the wrong chip ID.
- Where: `runtime/guests/nds/backup.c`, `runtime/guests/nds/cart.c`, `runtime/guests/nds/settings.c`.
- Read first: GBATEK's cartridge backup tables and the runtime size and command tests.
- Verify: check IDs, address widths, page writes and save reloads for one additional chip at a time.
- **Good first issue:** a chip-table audit with tests.

#### Cartridge slot accessories (small to medium)

- Missing: Slot-2 addresses are decoded but return open-bus results instead of reaching an accessory. No rumble or RAM expansion is attached.
- Why: A program reading an expansion accessory sees open bus instead of a device reply.
- Where: `runtime/guests/nds/mem.c` and the bus paths for both CPUs.
- Read first: GBATEK's Slot-2 section, including bus ownership.
- Verify: a synthetic ROM detects the chosen accessory, checks reads and writes from the owning CPU, and still sees the empty-slot result with it disabled.

### Master System, Game Gear and SG-1000

#### Extend static code discovery (large)

- Current: an ordinary build uses static discovery; an oracle trace is optional. Tests already cover a RAM-derived bank number and code copied into RAM.
- Missing: broader proof that discovery finds all reached code without relying on a trace, including computed jumps and reused return addresses.
- Why: a missed target stops the built program. A false code range can overlap instructions that actually execute.
- Where: `relift/src/sms.rs`, `guests/sms/analyze` and `guests/sms/guest/src/code.rs`.
- Read first: the existing discovery tests and the console's bank and memory rules.
- Verify: build without a trace; compare with a separate oracle run. Check that the discovered set includes the executed locations without overlapping them incorrectly.

#### Discovering RAM opcode variants without a trace (medium)

- Current: static discovery follows code copied to RAM. Builds can also use traces to emit alternate opcode forms at a RAM address; the runtime selects by current bytes and reads operands live.
- Missing: add a no-trace discovery test for a routine that changes opcode forms at run time. Add analysis for any build-time-determinable patch site the test shows is missed.
- Why: copied code is not proof that discovery follows later writes that change an opcode. An unknown form still stops.
- Where: `guests/sms/analyze`, `guests/sms/guest/src/program.rs` (`lift`, `same_opcodes`) and `runtime/guests/sms/run/run.c` (`ram_matches`).
- Read first: the copied RAM fixture and the GBA RAM variants (`rl_gba_cpu_variant`).
- Verify: a synthetic ROM changes an opcode twice and matches the oracle without feeding its trace to the build. An unknown variant must stop, never interpret.

#### More mappers, SC-3000 and peripherals (medium)

- Missing: Sega, Codemasters and Korean cartridge mappings are supported (and there is a BIOS mapping). The importer takes `.sms`, `.gg` and `.sg`; the input model supplies a pad, not an SC-3000 keyboard, light phaser, paddle or sports pad.
- Why: software that uses a different cartridge or controller cannot use it.
- Where: `guests/sms/formats`, `relift/src/sms.rs`, `runtime/guests/sms/sms.c`, `core/input/src/native.rs`.
- Read first: SMS Power's mapper and controller pages.
- Verify: synthetic ROMs for the chosen mapper or port and a public device test where one exists.

### Watara Supervision (`supervision`)

The [hardware probes](guests/supervision/tools/probes/README.md) are original MIT-licensed test programs. The Python generator contains their source and builds the cartridge images; no built images are checked in. The programs generate controlled stimuli, not hardware results. Record the image name, console and board revision, clock, power supply and unprocessed capture. See the [coverage notes](docs/coverage/supervision/notes.tsv) for the current row status.

#### Stock LCD tone levels (medium, needs hardware)

- Missing: calibrated optical measurements of the four stock LCD tones (`lcd.greys`). Relift covers the digital field codes and displays them as `FF/AA/55/00`; the published scans and photos do not establish the panel's tone transfer.
- Why: an uncalibrated photo or a TV-Link palette cannot establish the stock panel's response.
- Where: `runtime/guests/supervision/machine.c`.
- Verify: use `greys-0.sv` through `greys-3.sv` to rotate the tone codes across physical stripes. Keep calibrated reflectance or linear luminance, dark and light references, both field polarities, lighting, viewing angle and contrast settings.

#### Unmapped reads and register decode (medium, needs hardware)

- Missing: measured reads from `$2030` to `$3FFF` and `$6000` to `$7FFF` (`mem.openbus`). Relift returns its last driven byte for unmapped reads; published notes do not give returned bytes for these windows.
- Why: a fixed read, register alias and data latch can look identical if the observed previous byte never changes.
- Where: `runtime/guests/supervision/machine.c`.
- Verify: run `bus.sv` with and without buttons held. Record its displayed result table and the address, data and timing of the reads, including indexed fixup cycles. Compare the result with the previous driven byte; keep the display and audio DMA state with the capture.

#### LCD fetch stride and wrap (medium, needs hardware)

- Missing: a measured fetch sequence for the `$1FE0` jump, its effect on the next line and wide-mode stride (`lcd.quirk`). Relift models a `$40` jump and uses a `$70` stride at width `$C4` and above. Published wide strides disagree, and a stride measurement alone cannot settle the wrap.
- Why: a wrong fetch address can change both the pixels after the crossing and the start of the next line.
- Where: `runtime/guests/supervision/machine.c`.
- Verify: run the matched low/high `lcd-*.sv` pairs, including no-wrap controls. Keep the data pins, pixel clock, line latch and field boundaries, and recover the addresses on either side of the jump and at the start of each line. Use an address probe where the fetch is not visible on the LCD pins.

#### Analog audio transfer (medium, needs hardware)

- Missing: measured DAC voltage for each code and channel (`snd.analog`). Relift models the digital mixer and scales it to host PCM. Published digital sums do not establish the DAC's voltage curve.
- Why: a recording at the headphone jack includes the downstream amplifier and cannot by itself establish the DAC's offset or step heights.
- Where: `runtime/guests/supervision/machine.c`.
- Verify: run `sound.sv`. Capture the DC-coupled low and high levels for all steps on both channels, the supply voltage and the reference ground. Label any headphone measurements separately and record load and volume.

#### LCD and DMA clock alignment (medium, needs hardware)

- Missing: the clock alignment of the trigger write, LCD read and DMA writes (`dma.phase`). Relift reserves its phase-zero LCD fetch clock. Published descriptions do not align the LCD's slot within the copy group to a measured trigger or fetch edge.
- Why: the same average copy rate can hide different CPU resume times and LCD read positions.
- Where: `runtime/guests/supervision/machine.c`.
- Verify: run `dma-*.sv` with the display enabled and disabled. Use the generator's marker table to identify the trigger and resume instructions. Record the reference and pixel clocks, line boundary, VRAM strobes, trigger, first and last DMA writes and first resumed CPU fetch.

### Neo Geo Pocket

#### Interrupts inside CPIR and CPDR are inferred, not hardware-confirmed (small, needs hardware)

- Current: relift samples interrupt requests after every round of LDIR, LDDR, CPIR and CPDR. The TLCS-900 user's manual (1994, CPU900-104 and CPU900-105) says so for LDIR and LDDR; its CPIR and CPDR pages are silent, and relift treats them the same by inference. ares takes no interrupt inside any repeat.
- Missing: a hardware result for CPIR and CPDR.
- Why: if the hardware takes no interrupt inside a compare repeat, an interrupt during one returns to the wrong place in relift and pushes a different return address.
- Where: `cpus/tlcs900h/src/lift/mod.rs` (`finish`, the repeat's sync point) and `runtime/cpus/tlcs900h/tlcs900h.c` (`irq_enter`, REP).
- Read first: the LDIR/LDDR/CPIR/CPDR pages of the manual and the departure section of `check/oracle/ares/ngp/README.md`.
- Verify: a homebrew test on a real Neo Geo Pocket Color that starts a long CPIR with a timer interrupt due inside it and records the return address the handler sees. Run the same test in relift.

#### Work RAM that differs from ares and is not traced (medium, needs tracing or hardware)

- Current: in the original 13-cart snapshot run (before missing-boundary rejection was added), 12 carts showed 300 of 300 equal pictures over 300 frames, and thieves 299 (frame 3, an interrupt between LDIR rounds, the documented departure). These work RAM differences have no traced cause yet; all are bytes just under the stack:

  | Cart | First frame | Byte | relift | ares | Note |
  |---|---|---|---|---|---|
  | fractal-demo | 3 | 0x6BF6 | 04 | 00 | 5 of 300 frames differ |
  | menu-v1-2 | 3 | 0x6BFC | 4a | 47 | 75 of 300 frames |
  | pac-man | 8 | 0x6BEA | 82 | 73 | 268 of 300 frames; first matched register difference in frame 4 at INTT1 handler 0xFF2110 (XWA 0x210017 against 0x210018) |
  | invader | 1 | 0x6BEA, 0x6BEB, 0x6BEE, 0x6BEF, 0x6BF2, 0x6BF3 | 5a 9d 53 01 5c 12 | 00 a0 00 00 02 15 | 1 interrupt between repeat rounds |
  | mines | 2 | 0x6BF8 | 67 | 63 | 1 interrupt between repeat rounds |
  | space-invaders | 17 | 0x6BF4 | 20 | 25 | 1 interrupt between repeat rounds |
  | thieves | 1 | 0x6BFA, 0x6BFC | 04, bc | 00, be | 2 interrupts between repeat rounds |

  The interrupt count is a note, not a cause: none of these is attributed until a differential trace shows the write.
- Missing: for each, the instruction and clock at which relift and ares first write a different value, and which side the hardware agrees with.
- Why: matching pictures cannot establish that a pushed value is correct.
- Where: `check/oracle/ares/ngp/parity.py`, `--sync-trace` and `--ram-log` in relift, `ORACLE_TRACE` and `--dump` in the oracle.
- Read first: the parity README and the TLCS-900/H interrupt acceptance in `runtime/cpus/tlcs900h/tlcs900h.c`.
- Verify: a trace that names the first differing write for each row; where the cause is interrupt timing, a hardware run of the same cart that records the stack bytes at the frame.

### Linux

Coordinate with the Linux and x86 work. The corpus runs in CI for both x86 and x86-64. Hosted auto jobs take static and static-PIE builds, including C++ inputs; that job is not a dynamic-link corpus.

#### C++ exception corpus in auto mode (small, check first)

- Missing: current CI includes static C++ programs. Check whether auto mode discovers every indirect target in the exception case and compare its output with cold mode.
- Why: A static fixture that starts in one mode can still miss a target needed to catch an exception.
- Where: `guests/linux/guest/corpus/cxx_exceptions`, `core/analyze` and `guests/linux/guest/src/lift.rs`.
- Read first: how discovery finds table bounds and how `scripts/ci/tests-i386-corpus.sh` selects programs for both architectures.
- Verify: Run the static C++ exception fixture in both auto and cold mode. Compare exit status and output against the native answer, and isolate any indirect target missed by auto discovery in a small regression test.

#### More dynamic x86 corpus answers (small each)

- Missing: x86-64 has native expected files for `processes`, `sockets`, `dlopen_lib` and `shared_lib`. The other dynamic-only cases (`cxx_throw_lib`, `iconv_plugins`, `nss_files`) still lack x86-64 expected files, and the dynamic-only set lacks i386 expected files. `coroutines` and `sig_async` use ARM64 registers and need x86 equivalents.
- Why: the static corpus cannot check all the calls between programs, libraries and plugins.
- Where: `guests/linux/guest/corpus`, its recording scripts and `guests/linux/guest/corpus/verify_dyn.sh`.
- Read first: the corpus README's glibc sysroot and native recording setup.
- Verify: record stdout and exit status natively, then compare lifted output in all modes; keep the dynamic job separate from the static slices.

#### x87 results that differ by host CPU (medium)

- Missing: on x86 the runtime calls the host x87 for transcendental instructions. On other hosts it computes them in binary128 software. Neither path promises the result of a specified Intel or AMD model on every host.
- Why: a program that checks the last bits or x87 status can see the wrong result for its guest CPU.
- Where: `runtime/cpus/x86/fp.c`, `cpus/x86/gen/relift.sail`, `relift/tests/emit_x86_fp.rs`.
- Read first: the Intel and AMD known answers and how the runtime sets C1 and the exception flags.
- Verify: run both vendor sets on both x86 vendors and arm64, checking results and status.

#### GDB server for x86 and x86-64 programs (small to medium)

- Missing: `lx_arch_gdb` returns `NULL` for i386 and x86-64; the arm64 path supplies a register description. The x86 programs therefore cannot expose their guest registers to GDB.
- Why: A debugger cannot reliably present the guest's registers or stop at the expected address without its architecture description.
- Where: `runtime/guests/linux/arch_i386.c`, `runtime/guests/linux/arch_x64.c`, `runtime/core/gdbstub.c`.
- Read first: the arm64 register description and `scripts/ci/gdb-linux.sh`.
- Verify: stop and inspect a known guest register and PC, single-step, then continue in an i386 and an x86-64 program.

#### ALSA and netlink for big-endian guests (small to medium)

- Missing: `lx_ioctl` refuses ALSA requests from a big-endian guest with `ENOTTY`; `lx_socket` refuses `AF_NETLINK` with `EAFNOSUPPORT`. These layouts contain host-order words that are not converted yet.
- Why: a PowerPC program that plays through ALSA or lists interfaces through netlink fails at that call.
- Where: `runtime/guests/linux/fs.c`, `runtime/guests/linux/alsa.c`, `runtime/guests/linux/net.c`, `runtime/guests/linux/hostnet_posix.c`, `runtime/guests/linux/gorder.c`.
- Read first: ALSA UAPI layouts and netlink headers and attributes. Start with one request and one message type.
- Verify: run the existing ALSA and netlink cases with big-endian guest data and compare results after conversion. Include a malformed-length case.

#### Full programs using wrapped graphics and audio libraries (large)

- Missing: the LP64 GL/EGL link fix and thunk tests exist. They do not prove a complete x86 program using the libraries at runtime. Add a reproducible program-level case to check the calls, callbacks and state shared across libraries.
- Why: standalone library tests do not cover a whole application's startup, frames or errors.
- Where: `guests/linux/thunkgen/libs`, `runtime/gpuapi/lp64`, `runtime/guests/linux`, `guests/linux/guest/corpus`.
- Read first: the 64-bit GL harness and the corpus's dynamic import setup.
- Verify: lift a program with redistributable test inputs or one you own, check stdout and a frame or sample hash against the native run, and turn each fix into a corpus or layer test.

### Windows

The Windows guest lifts an x86-64 EXE and its own DLLs to PE images. It uses the system DLLs through the Windows loader, or Wine. The Windows corpus checks native results for console programs, callbacks, exceptions and small D3D11 and Vulkan programs.

#### Lifting a managed runtime and its run-time code (large)

- Missing: the PE writer splits large sections and the lifter handles `RET imm16`. The runtime tracks code made executable and has JIT-call and region tests, but tracking is not lifting. A full native-equivalent run of a lifted Mono embedder still needs proof, including guest faults and code produced at run time.
- Why: a managed runtime can cross from lifted code to newly written instructions and back, or use a guest exception to implement a language feature.
- Where: `relift/src/windows.rs`, `guests/windows/guest/src/image.rs`, `runtime/guests/windows`.
- Read first: `guests/windows/guest/corpus/jitcall.c`, `guests/windows/guest/corpus/jitregions.c`, and the guest-JIT and precise-fault designs.
- Verify: compare a test embedder's checksum and fault results with its native run under Wine and Windows; account for every call into generated code without using interpreted guest instructions.

#### Early rejection of oversized PE images (small)

- Missing: the writer splits individual sections over 1 GiB for Wine, but that does not enforce the size the Windows loader accepts for a whole image. Check the whole-image limit on Windows before choosing the diagnostic boundary.
- Why: report the module and size during the build, not after the loader refuses it.
- Where: `guests/windows/guest/src/image.rs` (`split_large` and the output image layout).
- Read first: the Windows PE image-size and alignment rules; distinguish file length from mapped image length.
- Verify: test the boundary with synthetic section layouts, then check a rejected case against Windows and verify that supported split images still load in Wine.

#### Direct3D 11 beyond the corpus triangle (large)

- Missing: the triangle proves the basic API path. Programs with guest-owned COM implementations, deferred contexts, flip-model presentation or other graphics and input libraries need their own forwarding and lifetime checks. An unconverted guest callback can still reach the safety net.
- Why: The triangle does not check how a larger program owns or releases its graphics objects.
- Where: `guests/windows/thunkgen`, `runtime/guests/windows/calls.c`, `guests/windows/guest/corpus/d3d11.c`.
- Read first: the Windows callback and COM metadata; tie the first change to a small reproducer rather than an estimate of the method count.
- Verify: add one synthetic COM callback and presentation case at a time, compare with native Windows on the same provider, and require zero safety-net calls for supported paths.

#### MSVC C++ exception tables (medium)

- Missing: landing-pad discovery reads LSDA and `C_SCOPE_TABLE`, not the MSVC C++ exception maps. Forwarding a library's exception routines is not the same as discovering the application's handlers.
- Why: an MSVC-built program may skip a catch or destructor even though the MinGW C++ corpus passes.
- Where: `guests/windows/guest/src/program.rs` (`pads_of`), `core/objfile`, `runtime/guests/windows`.
- Read first: `docs/coverage/windows/notes.tsv` and the existing C++ and SEH corpus.
- Verify: build an MSVC fixture that throws across a DLL boundary and counts catches and destructors. Compare with the native run.

#### Running Windows binaries on a Windows arm64 host (large)

- Missing: the Windows guest accepts x86-64 PE input and produces `x86_64-windows-gnu` output. Its call stubs assume the Windows x64 ABI. A native Windows arm64 host path needs different ABI bridges; a 32-bit PE frontend is separate work.
- Why: A cross-built x86-64 output does not check the arm64 host ABI or its runtime.
- Where: `relift/src/windows.rs`, `guests/windows/guest/src`, `runtime/guests/windows/thunk_x64.S`.
- Read first: the Windows ABI and the arm64 host plan.
- Verify: first run the callback and DLL corpus on native Windows arm64; compare arguments, returns and observable output with native runs.

#### `emit.fp-mxcsr-entry` on Windows (small)

- Missing: Windows builds refuse this opt-in setting because exception handlers have not been checked when entered with guest MXCSR state.
- Why: A caller cannot select the same entry floating-point mode on every supported host.
- Where: `relift/src/build.rs` (`fp_mxcsr_os_refusal`), `runtime/core/crash_win.c`.
- Read first: the floating-point environment section of `docs/abi.md`.
- Verify: a faulting lifted call with a nondefault MXCSR, followed by checking the handler's expected host state and restored guest state. Test on Windows before removing the refusal.

### GameCube

#### Timing for high-level DSP tasks (medium to large)

- Missing: the DSP boot mailbox recognizes some known microcode, and AESND, AX and a second task family have high-level mixers. Their sample and interrupt timing needs more hardware checks. Lifting arbitrary DSP programs is separate.
- Why: an imported program can boot and draw while audio is silent, wrong or out of sync.
- Where: `runtime/guests/gc/dsp.c` (`boot`), `runtime/guests/gc/ax.c`, `runtime/guests/gc/audio.c` and the DSP mailbox tests.
- Read first: YAGCD's DSP and ARAM registers and the GameCube coverage suite list. The suite list predates the current mixer, so check the in-tree tests first.
- Verify: compare a small task's mailbox replies, interrupt times and PCM samples against hardware or the same public fixture in Dolphin.

### Wii

#### IOS devices beyond boot (medium each)

- Missing: the Wii import path uses decrypted partitions and the runtime has Hollywood IPC, disc, NAND, Bluetooth and a limited set of IOS devices. `open_path` answers `NOENT` for other `/dev/*` paths; network configuration is not the IP socket service and the USB path does not provide general USB access.
- Why: a program can get through boot but fail when it opens an IOS device used by a later feature.
- Where: `relift/src/gc/import.rs`, `runtime/guests/gc/hollywood.c`, `runtime/guests/gc/ios.c` (`open_path`), `runtime/guests/gc/wii_bt.c`, `runtime/guests/gc/wii_nand.c`.
- Read first: WiiBrew's IPC and IOS device descriptions and `docs/coverage/gc/suites.tsv`.
- Verify: test one device at a time with an IPC fixture and a permitted Wii homebrew sample. Compare status, data and IRQ ordering; unloaded devices must still return the correct error.

### PlayStation

#### PlayStation scanline and timer checks on hardware (medium)

- Missing: More console comparisons for PAL, NTSC, interlace and video-driven timer interrupts. The runtime already schedules lines and fields and drives timers from HBlank and the GPU dot clock.
- Why: PAL timing, video-driven timer interrupts and some interlaced behavior can be wrong even when a still frame matches.
- Where: `runtime/guests/ps1/vblank.c`, `runtime/guests/ps1/timers.c`, `runtime/guests/ps1/gpu.c`.
- Read first: The PSX-SPX video and timer sections and `runtime/guests/ps1/tests/test_video_timing.c`.
- Verify: Capture PAL and NTSC retrace and root-counter interrupts on a console, including a field or mode transition, and compare cycle counts rather than pixels alone.

#### CD audio and drive timing (medium)

- Missing: More console coverage for drive-event timing and status, plus end-to-end PCM parity. The runtime already decodes 8-bit XA and the windowed PS-EXE run path sends SPU samples to the host audio sink.
- Why: a disc program can start and display a picture without the right sound or interrupt timing.
- Where: `runtime/guests/ps1/cdrom.c`, `runtime/guests/ps1/cdaudio.c`, `runtime/guests/ps1/spu.c`, and `runtime/guests/ps1/run/ps1main.c`.
- Read first: PSX-SPX and the CD/SPU rows of `docs/coverage/ps1`; use `check/oracle/mednafen` for comparisons, not as a substitute for console timing.
- Verify: Run a synthetic disc and compare its timed commands, status and IRQs with console output. Compare decoded XA samples and check that the lifted program sends those samples to a test audio sink.

#### DMA bus sharing and priority (medium)

- Missing: Arbitration between channels and cycle-level CPU interleaving during DMA. The runtime can pace device-ready transfers and account for the aggregate CPU windows of SyncMode 0 chopping, but it does not model the CPU running from cache or scratchpad during individual bus holds.
- Why: timing-sensitive code can see a different order of DMA completion, CPU work and IRQs.
- Where: `runtime/guests/ps1/dma.c` (`hold_bus`, `try_start`), `runtime/guests/ps1/mem.c` and the R3000A run layer.
- Read first: PSX-SPX's DMA chopping rules and the console logs named in `docs/coverage/ps1/suites.tsv`.
- Verify: Compare a console trace with overlapping channels and a CPU loop in scratchpad. Check transferred words, channel order, CPU progress and completion cycles, not just the existing chopping-delay result.

#### Public PS-EXE corpus in CI (medium)

- Missing: CI does not run a public PS-EXE corpus as lifted executables. The CLI already imports, builds and runs PS-EXE inputs and has synthetic end-to-end tests.
- Why: Public fixtures can check device behavior not exercised by the synthetic CLI tests.
- Where: `guests/ps1/guest/src/program.rs`, `runtime/guests/ps1/run`, `relift/src/guests.rs` and `docs/coverage/ps1/suites.tsv`.
- Read first: the existing PS-EXE and device test runners, and the public suite's license.
- Verify: Pin a suitably licensed public PS-EXE with a recorded console answer. Import, build and run it through the CLI and fail CI on a timeout or wrong output.

### PlayStation 2

#### EE graphics, DMA and IOP code (large, several PRs)

- Missing: the test runner lifts and runs EE ELFs with an EE memory map, scratchpad and a high-level kernel. SIF DMA copies buffers for high-level RPC replies; it does not provide a general DMAC, IOP instruction execution or a VIF/GIF/GS graphics pipeline.
- Why: a standalone EE program can print a known answer, but programs that start the IOP or draw through the GS cannot run as on the console.
- Where: `guests/ps2/guest`, `runtime/guests/ps2/ps2.c`, `runtime/guests/ps2/kernel.c`, `cpus/mips`.
- Read first: `guests/ps2/guest/tests/run.rs` and `docs/coverage/ps2/{modes,suites}.tsv`; some CPU and SIF notes there predate the runner.
- Verify: keep the EE arithmetic case exact. Add a console-matched DMA or VIF trace and a small GS frame as separate milestones; check IOP test modules independently.

### PlayStation 3

#### A shipped PPU and SPU build (large)

- Missing: a guest test runs a PPU ELF and its SPU work through the IR checker and a small LV2 shim. That is not a shipped native build: emitted-C integration, a runtime for general LV2 calls and RSX are still missing.
- Why: the existing test checks lifting but cannot run a program as a player build.
- Where: `guests/ps3/guest/tests/ps3.rs`, `cpus/ppc`, `cpus/spu` and `docs/coverage/ps3`.
- Read first: the fixture's LV2 call list and the SPU hardware known-answer tests.
- Verify: emit and link the existing sample's PPU and SPU code, then match a console TTY record without running an interpreter in the shipped build.

### Wii U

#### Latte color rounding and interpolation (small once hardware is available)

- Missing: unblended normalized color exports follow the documented AMD rule. The mantissa width, tie behavior and interpolation precision have not been measured on Latte. Blended output uses the host blender and is not a proof of console precision.
- Why: program output can differ in the last color levels, even when the draw looks right.
- Where: `gpus/r700/src/export.rs`, `gpus/r700/src/blend.rs`, `runtime/guests/wiiu/gx2_vk.c`.
- Read first: AMD's R6xx/R7xx color-buffer register reference, the comments in `gpus/r700/src/export.rs`, and the Wii U coverage tables. GX2 already draws the in-tree fixtures.
- Verify: on a console, export uniform floats around half-LSB thresholds in an RGBA8 UNORM strip, with and without `BLEND_FLOAT32`; also capture a vertex-color triangle at known subpixel positions. Add the results to the `relift-gpu-r700` export tests and check the GX2 frame fixtures.

### WebAssembly

This is the guest that takes `.wasm` inputs. A browser host for other guests is separate.

#### WASI socket preopens (medium)

- Missing: the Preview 1 socket imports are forwarded, but the command runner sets up file and directory preopens only. It does not give a program a listening or connected socket. Portable `fd_readdir` is already in the bundled library.
- Why: a lifted command that expects a socket from its runner cannot exercise those imports.
- Where: `runtime/cpus/wasm/wasi.c` (`rl_wasi_init`), `runtime/guests/wasm/run/threads.c`, `relift/src/wasm_command.rs`.
- Read first: the Preview 1 socket contract and `docs/coverage/wasm/notes.tsv`. Agree on how a user grants a specific socket; do not expose host network access by default.
- Verify: a bounded loopback command accepts a peer, exchanges bytes and shuts down. Without a grant it should still be refused. Add the result to `relift/tests/e2e_wasm.rs`.

#### Core spec tests in CI (small to medium)

- Missing: the Wasm guest spec runner accepts converted test scripts, but the selected upstream suite is a manual check. The command and Node worker tests do not replace it.
- Why: instruction semantics can regress without breaking the command smoke tests.
- Where: `guests/wasm/guest/tests/spec.rs`, `docs/coverage/wasm/suites.tsv`, `scripts/ci`.
- Read first: the pinned WebAssembly testsuite and the script-to-JSON runner's supported assertions.
- Verify: run selected upstream scripts with recorded expected results in CI, show a wrong result is detected, and keep each job under 15 minutes.

### macOS

`relift import` accepts arm64 and x86-64 Mach-O executables with the matching player-supplied dyld cache. The BSD and Mach layers answer only part of the OS surface.

#### Signals, threads and restartable ranges (large)

- Missing: the BSD layer acknowledges signal actions, masks and alternate stacks without keeping or dispatching them. It also accepts thread registration without keeping entry points. Mach restartable ranges are stored, but synchronization never resets another thread to the recovery address. The one-thread model also does not deliver asynchronous signals yet.
- Why: libraries that use signal handlers, pthread or workqueue startup, or restartable critical sections need more than a successful return code.
- Where: `runtime/guests/macos/bsd.c`, `runtime/guests/macos/svc.c`, `runtime/guests/macos/mig.c`, `runtime/guests/macos/x64.c`.
- Read first: XNU's signal, thread and restartable-range contracts, and `docs/coverage/macos/notes.tsv`. Check both guest ABIs rather than assuming the arm64 implementation is shared. See XNU's `osfmk/kern/restartable.c` for when synchronization resets another thread.
- Verify: a native/lifted Mach-O pair checks signal delivery, mask restore and the alternate stack; add a second test that interrupts another thread inside and outside a registered range and checks that only the thread inside it resumes at the recovery address.

#### Mach port rights and messages (large, split by operation)

- Missing: messages between a task's own ports work (`runtime/guests/macos/mach_msg.c`), but vector mach_msg2, vouchers with a disposition and copy-on-write out-of-line memory are not answered, and a legacy-trap send on arm64 is killed whatever SDK the binary was built with (the Mac allows SDK 12 and older).
- Why: Mach-O applications and libraries that exchange messages between threads can get success without a usable receive right or fail at the first real send.
- Where: `runtime/guests/macos/mach_msg.c`, `runtime/guests/macos/mach_space.c` and the macOS layer tests.
- Read first: the Mach trap and MIG coverage tables, then XNU's definitions for the specific rights operations.
- Verify: compare native and lifted tests for allocate, insert, send, receive and release, including invalid destinations and right counts.

#### Fixed mappings above the arm64 Mac guest's 2^39 window (small until a program needs one)

- Missing: the arm64 guest refuses fixed mappings above its 39-bit reservation (`mmap` returns ENOMEM; the Mach VM calls return KERN_NO_SPACE). It does not silently put a mapping somewhere else. The x86-64 guest already uses an address table for its low, nano malloc and shared cache slots.
- Why: a program that needs a valid fixed address above the window cannot use it.
- Where: `runtime/guests/macos/start.c` (`mac_beyond_window`, `mac_map_anon`), `runtime/guests/macos/bsd.c` (`do_mmap`) and `runtime/guests/macos/mac_priv.h` (`MAC_RESERVE_BITS`).
- Read first: how the x86-64 start path uses `rl_vm_slots_init`; do not assume the arm64 mapping needs exactly the same slots.
- Verify: map, write and read at 2^40, and check that an unrepresentable address is still refused rather than moved.

#### The guest's file namespace is the host's (medium, coordinate)

- Missing: apart from its own executable and the redirected shared-cache path, `do_open` uses host paths and descriptors. On a native Mac, metadata calls can go directly to the host; elsewhere the fallback uses the host's mounts plus the cache's synthetic Preboot volume. There is no shared rule for which files a guest should see.
- Why: the guest's view depends on the host's files and mounts. Filtering only `open` would still expose a different view through metadata calls.
- Where: `runtime/guests/macos/bsd.c` (`mac_host_path`, `do_open`, `do_stat`) and `runtime/guests/macos/fs.c` (`volumes`, `mac_getfsstat`, `mac_getattrlist`); agree on the shared design first.
- Read first: absolute, relative and directory-descriptor opens in `runtime/guests/macos/bsd.c`.
- Verify: paths and symlinks outside the agreed namespace are not reachable and mount and attribute queries describe the same view.

---

## 2. CPU and GPU translators

### x86 and x86-64: encodings without a template (medium per family)

- Missing: both template tables still lack AES rounds and key assist, carry-less multiply, GFNI, AVX2 gathers, SSE4.2 string compares, reciprocal estimates and some FMA encodings (other FMA encodings have templates). The lifter handles ordinary string operations and some system forms separately. The generator's `cpus/x86/gen/missing*.txt` lists are not a list of everything that stops at run time.
- Why: binaries built for a newer CPU can hit `NoTemplate` even with no run-time feature selection. The shipped CPUID mask does not advertise AES-NI, PCLMULQDQ, GFNI or FMA; the Sail feature flags are not the advertised mask.
- Where: `cpus/x86/src/lift/{mod.rs,hand.rs,generated,generated64}`, `cpus/x86/src/{features,profile}.rs`, `runtime/cpus/{x86,x64}/cpuid.c`, `cpus/x86/gen`.
- Read first: The missing lists in `cpus/x86/gen/missing.txt` and `cpus/x86/gen/missing64.txt`, and the generator notes in `cpus/x86/README.md`. Check the form and its exception behavior against the architecture manual before adding semantics.
- Verify: compare the new forms in both modes against native known answers and run `scripts/ci/tests-x86.sh`. If adding a CPUID bit, first check that the whole advertised family lifts and add a fixture that selects it.

### PowerPC 750: the data cache is not modeled (medium)

- Missing: on Gekko and Broadway, `dcbi` checks privilege but does not discard a dirty cache line; `dcbf` and `dcbst` do nothing. The locked cache and instruction-cache invalidation are separate and already have paths.
- Why: an invalidate after a store should recover old memory, and DMA can read stale bytes until software flushes a line. With no data cache, both see the new bytes.
- Where: `cpus/ppc/sail/{system,power}.sail`, `runtime/guests/gc` and its DMA paths.
- Read first: the IBM PowerPC 750CL User's Manual, chapter 3 and the `dcbi` description.
- Verify: a synthetic DOL tests store/invalidate, store/flush and DMA visibility against a GameCube or Wii recording.

### PowerPC Xenon: floating-point cases without console answers (medium, needs a capture)

- Missing: scalar arithmetic in non-IEEE mode and some reciprocal-estimate inputs stop through `FpUnknown`. VMX floating-point multiply-add rounding and VMX128 dot-product order follow reference results, not a Xenon capture.
- Why: a stopped instruction cannot run the program, and a different rounding step changes the result even when the instruction runs.
- Where: `cpus/ppc/sail/{fp,vmxfp,vmx128}.sail`, `cpus/ppc/tests`.
- Read first: `cpus/ppc/README.md` on Xenon differences and the operand handling in `FpXenonNi`, `fres` and `frsqrte`.
- Verify: capture operand and result bits and status flags on hardware, including subnormal inputs and vectors that distinguish fused from rounded multiply-add, then use the captures in known-answer tests. Label unmeasured cases.

### GameCube: code written at run time beyond the boot trace (medium)

- Missing: the build-time trace watches exception vectors with neutral answers for most devices. It stops at the first interrupt enable, a return from the installed system-call vector with both IRQ entries in place, or a disabled-interrupt self-loop. It does not discover a routine written later or reached only through a device response it cannot supply.
- Why: the program can stop at missed code and need a dev capture and a rebuild; a release build must not interpret it.
- Where: `guests/gc/guest/src/trace.rs` (`trace`), `core/analyze/src/trace.rs`, `runtime/guests/gc/run/run.c` (`rl_gc_code_init`).
- Read first: the trace's watched ranges and `Bus::neutral`, then the dev-capture path in `docs/abi.md`.
- Verify: `cargo test -p relift-gc --test trace`; use synthetic DOLs that poll a device before installing vectors and install a routine after the existing stop. Check no missed dispatch and no interpreted guest instructions in the built output.

### GameCube: arbitrary DSP programs (large)

- Missing: DSP boot mail, uploads, audio DMA and several high-level tasks already have handlers. The runtime dispatches mail to those handlers; it does not translate and run a newly uploaded DSP program.
- Why: an upload with a different mail or mixing protocol can hang or produce the wrong audio. A high-level shortcut is not a replacement for the DSP path.
- Where: `runtime/guests/gc/{dsp,audio}.c` (`rl_gc_dsp_mail`, `rl_gc_dsp_write`) and a DSP lifter.
- Read first: the DSP upload/mail protocol in `runtime/guests/gc/dsp.c` and hardware documentation on DSP memory and DMA.
- Verify: upload a synthetic program not handled by the high-level tasks. Compare its mail, DMA completion and samples with a console record and confirm the DSP code was lifted ahead of execution.

### MIPS R3000A: hardware checks for load delay and instruction fetch timing (medium)

- Missing: Hardware comparisons for load delays across blocks and exceptions, and for the instruction cache and fetch costs already modeled by the PlayStation runtime.
- Why: the old or new register value can select a different branch, and fetch time changes when devices and interrupts are seen.
- Where: `cpus/mips/src/r3000a/lift/{mod,rt}.rs`, `cpus/mips/tests/r3000a_delay.rs`, `runtime/guests/ps1/{mem.c,run/run.c}`.
- Read first: the PSX hardware notes on load delay and the instruction cache; `rl_ps1_access_cycles` is for data accesses, not a fetch model.
- Verify: Run public or synthetic fixtures on a console and in relift. Compare register values across block and exception boundaries, and the timing of cached and uncached instruction fetches.

### MIPS R5900: real COP0, TLB and cache effects (large, coordinate)

- Missing: integer loads, stores and delayed branches have templates, as do integer, MMI, FPU and VU0 macro operations. The PS2 runner handles memory and exceptions in part, but `rl_ee_tlb`, `rl_ee_cache` and `rl_ee_cp0_sync` do nothing, COP0 Count advances by a fixed step per read and the coprocessor condition is constant.
- Why: a program that uses mapped addresses, waits for timer interrupts or relies on cache operations can see the wrong memory or timing.
- Where: `cpus/mips/src/r5900`, `guests/ps2/guest/src/frontend.rs`, `runtime/guests/ps2/{ps2,kernel}.c`.
- Read first: R5900 system-coprocessor and exception rules; the frontend's split between memory accesses and runtime intrinsics.
- Verify: synthetic EE programs for address translation, TLB faults and timer interrupts, with register and cycle results from hardware. Keep ordinary ELF fixtures passing.

### PlayStation 2 VU0 and VU1: micro mode (large)

- Missing: VU0 macro instructions lift and the runtime stores both units' memory. `rl_ee_vu_callms` stops on a micro-mode start, and VPU-STAT reports both units idle. Code uploaded for either unit is not scheduled and run as lifted microcode.
- Why: programs that send work to the vector units stop, or never see the results or busy state they expect.
- Where: `cpus/mips/gen/vu.sail`, `guests/ps2/guest/src/frontend.rs`, `runtime/guests/ps2/ps2.c` (`rl_ee_vu_ctrl`, `rl_ee_vu_callms`) and a micro-mode frontend.
- Read first: the VU instruction and pipeline documentation; `cpus/mips/tests/r5900_vu0.rs` covers macro mode, not micro mode.
- Verify: use synthetic uploads for VU0 and VU1, including a paired upper/lower instruction, branch delay and busy-to-idle transition; compare registers and memory on hardware and check that the uploaded code runs as lifted code.

### SM53: Maxwell cases inside decoded forms (large; coordinate)

All 293 decoded forms have lowering entries: 185 exact, 26 exact and pseudo, 82 pseudo, and **zero whole-form stops**. That count is not a claim that every operand combination works. [LOWERING.md](gpus/sm53/LOWERING.md) records the cases by form; the remaining stops include:

- **Control and synchronization:** clip-state tests other than the lowered `EXIT.FCSM_TR` case, unsupported combined tests and guards, `.CA`/`.LMT`/`.U` branch modes where listed, bank targets, missing base for absolute jumps, invalid indirect destinations, `.NOINC` on call/return forms, `.KEEPREFCOUNT`, unresolved or ambiguous stack pops and pushes at multiple depths, and partial barriers, `ARV`, `SCAN`, `SYNCALL` or non-`PT` `SYNC` on `BAR`.
- **Flags and integer arithmetic:** affected `.CC`, `.X` and predicate operands; reading or writing the condition code with `P2R`/`R2P`; negated `IADD` with carry, `.PO` and `.SAT`; `ISCADD` with `.CC` and a negated operand or with `AvgMode 3`; unsupported select, negation, saturation and extended modes on multiply, min/max and video operations; `LEA` negation of A and unsupported flag or predicate outputs; `SHR.BREV`; reserved boolean and permutation modes.
- **Floating-point arithmetic and conversions:** affected `.CC` operations and constant offsets from `0x8000`; double constant compares; cross-format `F2F` and `F2F.F32.F32` without integer rounding; non-F32 sources for `F2I`, F16/F64 results or 64-bit sources for `I2F`, and `.ABS`/`.NEG` on its smaller sources; unsupported integer narrowing, mixed-sign saturation and odd halfword selects in `I2I`; `.FMZ` on the affected single-precision and half forms, and the unsupported F32 source swizzles, merges, immediate or constant variants and reserved half modes listed per form.
- **Registers, interpolation and memory:** partial `MOV` lane masks, `MUFU.RCP64H`/`RSQ64H`, unmodeled `S2R`/`CS2R` registers including `GLOBALTIMER`, unsupported indexed, offset, sample or `.SC` `IPA` forms, a source predicate other than `PT` or non-flat constant interpolation, and register-based attribute addresses on `ALD`/`AST`. Also unsupported `CCTL`/`CCTLL`/`CCTLT` modes, `MEMBAR` invalidation, indexed/segmented `LDC`, `LD.CV`, `ST.WT`, generic load/store size 7 or extra predicate, 32-bit or `RZ` addresses on `LDG`/`STG`, and negative shared offsets with no base register.
- **Atomics and surfaces:** global atomic type 4, 32-bit addresses, `RZ` bases and `SAFEADD`; `RED` offsets with bit 19 set; shared 64-bit or `SAFEADD` operations; CAS `RZ` modes, `CAST`, generic aliases, shared 64-bit operations and overflowing tuples. Surface operations reject the listed formatted or reserved aliases, byte addressing, unsupported cache modes, non-32-bit image atomics, `INC`/`DEC`, sparse or trap modes, incomplete CAS pairs and partial formatted-store masks.
- **Textures:** affected `.NDV`, `.LC` and `.CL` modes, 3D arrays, sparse results, array LOD modes, `TEXS` depth compares with an explicit LOD or an array and an empty `TEXS` write mask, unsupported `TXD` dimensions and dynamic offsets, and `TXQ` queries other than header dimensions.
- **Explicit execution faults:** `BPT` trap-like modes report the source PC and word; `IDE`/`STP` report a privilege fault under the current policy. Some modes still need GM20B hardware confirmation. These lower to fault operations rather than remaining untranslated.

Use the form's individual row when filing a gap, and add a synthetic case to `gpus/sm53/tests/lowering.rs` or `flow.rs`. Compare with hardware before treating a reserved encoding as supported.

- Where: `gpus/sm53/src/lower/table.rs`, `gpus/sm53/src/lower/mod.rs` and the row for the affected form. Regenerate the table with `RELIFT_BLESS=1 cargo test -p relift-gpu-sm53 --test lowering` after changing a row.

### SM86 translator: guarantees the host cannot match (large; coordinate)

- Missing: some operations that depend on GPU features or ordering are rejected or reported in `HostReport::inexact`. For example, the memory-ordering path records guarantees that the selected host cannot represent. A translation that produces SPIR-V is not proof that it preserves results.
- Why: a shader can appear to work on one device and read or write different values on another.
- Where: `gpus/nv/src/translate/{host.rs,mem,denorm.rs,mufu.rs}`, `gpus/sm86`.
- Read first: `gpus/nv/README.md`; start with one named rejection or inexact case from the translator.
- Verify: add a known-answer program in `gpus/sm86/kat/`, check on a real GPU and lavapipe (`scripts/ci/mesh-kat.sh`), and validate the SPIR-V. Keep the stop or warning where the host cannot meet the guarantee.

### Shader scan: more containers (medium)

- Missing: `scan` handles NSO, SARC, UnityFS, Yaz0 and supported compressed streams. Other wrapped formats only reach raw shader and stream scans; a shader hidden behind an unknown encoding is missed.
- Why: the prebuilt shader list can be empty or incomplete even when the input contains shaders.
- Where: `guests/switch/shaders/src/scan.rs` (`scan_file`, `unwrap`, `unwrap_plain`, `streams`).
- Read first: the existing container dispatch, recursion limit and manifest diagnostics. Bring a documented format and a synthetic fixture to the issue.
- Verify: a valid synthetic container yields the expected shader hashes; a malformed one is reported, and the existing formats still scan.

### Vulkan forwarding gaps (medium each)

- Missing: external descriptor and platform-handle commands are not in the Switch forwarding table. The host-pointer import path can import buffer memory but excludes dedicated images. Debug callbacks during a guest Vulkan call are delivered, but callbacks on a driver thread with no guest call are only logged.
- Why: programs cannot exchange those native resources, some image mappings take a different path, and the guest does not receive every diagnostic callback.
- Where: `runtime/gpuapi/vk/{gen,vk_mem.c,vk_cb.c}`, `gpus/apigen/vkgen.toml`.
- Read first: `drop_optional_dedication`, the import-mode allocation test and `utils_tramp`.
- Verify: add one fixture per gap to `switch_vk_tests`: round-trip handle ownership, map and read an image allocation, and trigger a callback outside a guest call. Run on lavapipe and on a driver that offers the extension being tested.

### Linux 64-bit EGL forwarding: descriptor-taking extensions untested (small)

- Missing: descriptor translation exists for dma-buf attributes and EGLStream descriptor calls, but the EGL extension smoke test covers enumeration, platform displays and debugging, not those descriptor paths. `eglLockSurfaceKHR` is a separate gap: it stops because the bitmap is host memory outside the guest window.
- Why: a descriptor can appear valid on both ends but name the wrong file or have the wrong lifetime.
- Where: `runtime/gpuapi/lp64/egl_hand.c` (`tg64_egl_attrs_fd`, the stream thunks), `runtime/gpuapi/lp64/tests/gl64_check.sh`.
- Read first: the guest descriptor table and the 32- and 64-bit attribute-list paths for `eglCreateImage(KHR)`.
- Verify: export a synthetic texture as a dma-buf, pass a guest descriptor and import it back; check pixels and descriptor lifetime on a driver that supports it. Exercise EGLStream separately on a driver that offers it.

## 3. Runtime and hosts

Every runtime stop that exits with status 70 now writes a stop report. The [stop guard](scripts/ci/runtime-stops.py) checks the exit paths, and child-process tests check the reports. The address-table guard-slot gap below limits how much address detail a report can contain, not whether one is written.

### Switch NVN: a target-less draw that something observes (small, needs a source)

- Missing: A console example of a draw with no target, viewport or scissor that has an observable effect. The replacement stops when it cannot infer a render area from any of the three.
- Why: the default render area of a fresh console queue is needed to run the draw without guessing, which could change counter results.
- Where: `runtime/guests/switch/nvn/nvn_draw.c` (`nvn_draw_unobservable`, `draw`) and `runtime/guests/switch/nvn/nvn_vk.c` (rendering setup).
- Read first: the queue initialization command stream, or a hardware trace of a fresh queue.
- Verify: draw without attachments on a fresh queue and compare sample and primitive counts with a console result.

### Windows arm64: cross-built programs are not run in the cross job (medium)

- Missing: `.github/workflows/cross.yaml` builds Game Boy, GBA, N64, DS and Master System fixtures for Windows arm64. The run step is only enabled for Windows x64 under Wine.
- Why: an arm64 ABI or runtime fault can pass a compile-only job.
- Where: `.github/workflows/cross.yaml`, `scripts/ci/gbcross.sh`, `runtime/core/{fiber_aarch64.S,crash_win.c}`.
- Read first: the native arm64 Windows ABI, especially x18 and the TEB, and the existing x64 run harness.
- Verify: run a cross-built arm64 fixture and the portable runtime tests on an arm64 Windows runner; check exit status and guest output.

### Windows: Switch shared memory (large)

- Missing: the Windows path creates the shared object with `CreateFileMappingW` and maps a host view, but `vm_map_shm_c` still returns `-1` instead of putting an alias at the requested guest address.
- Why: Switch programs that map those objects cannot use shared memory.
- Where: `runtime/core/vm.c` (`rl_shm_create`, `vm_map_shm_c`), `runtime/guests/switch/kmem.c`.
- Read first: `VirtualAlloc2` placeholders and `MapViewOfFile3`; separate the Windows view alignment from the protection-page size in `docs/abi.md`.
- Verify: run the shared-memory cases in `switch_tests`; test alias visibility, unmap and address reuse under Wine and on Windows.

### Windows: more of the runtime test suite (medium)

- Missing: `make portable` builds the crash, fiber and scheduler programs; the full layer suite still uses a test runner with `fork` and `waitpid`. `RELIFT_TEST_NOFORK` changes the run, not the POSIX build dependency.
- Why: the layer tests that cover guest memory and services do not protect the Windows runtime build.
- Where: `runtime/core/tests/runner.c`, `runtime/Makefile` and the cross job.
- Read first: the runner's one-test mode and crash-status checks; separate genuinely POSIX cases from portable ones.
- Verify: build and run the portable layer tests under Wine or on Windows, including a deliberate failure that the runner reports correctly.

### Faults in an address table's guard slot are known only modulo 2^36 (small once precise faults exist)

- Missing: empty address-table slots alias one 64 GiB guard slot. `rl_fault.guard_slot` marks the address as partial; the original slot cannot be recovered from the host address. Slot 0 and slots that have a mapping are not affected.
- Why: a report for a stray pointer cannot tell the reader its full guest address.
- Where: `runtime/core/vm.c` (`rl_vm_slots_init`), `runtime/core/fault.c` and the shared precise-fault work.
- Read first: the address-table layout and `an_address_table_space_maps_two_far_slots_and_faults_exactly_in_them`.
- Verify: fault at the same offset in two unmapped slots and report two full guest addresses; keep the existing exact results for the allocated slots.

### Windows: commit accounting (small, check first)

- Missing: a measurement of committed memory on a large, lightly used guest reservation. `os_protect` first calls `VirtualProtect`; on failure it commits the entire requested range before trying again.
- Why: a large guest mapping may consume commit space before the process touches most of it.
- Where: `runtime/core/vm.c` (`os_protect`, `rl_vm_set`) and the Windows cross tests.
- Read first: the Windows reservation and commit rules; measure reserve and map separately.
- Verify: reserve and map 4 GiB, touch one page, and record process commit after each step. Do not change the implementation before measuring the actual cost.

### macOS x86-64: run the cross-built fixtures (medium)

- Missing: the cross workflow builds five small guest fixtures, including DS, but `scripts/ci/gbcross.sh` does not run them on macOS x86-64.
- Why: a Mach-O or x86-64 runtime problem can pass the compiler check.
- Where: `.github/workflows/cross.yaml` (`macos-x64`), `scripts/ci/gbcross.sh`, `runtime/tools/cross/gbcross.py`.
- Read first: the target entries and test inputs in `runtime/tools/cross/gbcross.py`; agree whether the run uses Intel hardware or Rosetta.
- Verify: run the fixtures on the chosen host, compare output with the native expectations, and report which of Intel and Rosetta was tested.

### Linux arm64: run native runtime tests (small)

- Missing: the CLI and launcher have Linux arm64 build targets, but the cross workflow has no Linux arm64 runtime run. Lifting an arm64 guest on another architecture does not test this host.
- Why: bugs in the arm64 host's fault handling, fibers or memory mappings can escape the normal tests.
- Where: `.github/workflows/runtime.yaml`, `scripts/ci/runtime-tests.sh`, and the runtime Makefile.
- Read first: the native runtime test job and `test-portable`.
- Verify: run the portable and applicable layer tests and one built fixture on a Linux arm64 runner.
- **Good first issue.**

### Android: the on-screen controller for more guests (medium)

- Missing: DS has a screen-switching controller and pen path, alongside layouts for Switch, Game Boy and GBA. N64 and the Master System family do not declare a touch layout in their run layers.
- Why: those programs need an external input device for controls on a touchscreen-only host.
- Where: `runtime/core/touchpad*.c`, `runtime/guests/{n64,sms}/run` and `docs/reference/input.md`.
- Read first: the existing layouts, including `runtime/guests/nds/run/touchpad.c`; propose the portrait and landscape layouts before coding.
- Verify: placement and touch tests plus device captures showing the controls and the program responding in both orientations.

### Variable refresh rate presentation: check real display timing (medium)

- Missing: Real display timing proof for variable refresh presentation. The runtime chooses an advertised present mode and the fixed-grid path can select FIFO for pacing. Timing fallback and mode selection tests do not check physical scanout.
- Why: changing the host cadence should avoid unnecessary repeats without changing guest timing or image output.
- Where: `runtime/core/present.c` (`pick_mode`, `display_period`), `runtime/gpuapi/vk/vk_swap.c`, `runtime/guests/switch/nvn`.
- Read first: the `video.present_mode` choices and the host feedback in `runtime/core/present.c`; guest-facing FIFO is not evidence of the host display mode.
- Verify: Measure flip intervals and dropped or doubled frames on fixed-refresh and variable-refresh hardware, with frame generation on and off. Check exported timing when supported and fallback on a driver without present feedback.

### Android and iOS: distribution packages, not just local builds (medium each)

- Missing: Android already makes a signed APK with a configured or debug key; iOS already makes a `.app` and can sign it with an identity and provisioning profile. The iOS packager does not export an `.ipa`; the cross build is not a release-distribution test for either host. Define which distribution formats and store metadata relift will support before adding them.
- Why: a successful build or debug install does not show that the package can be distributed and installed with release credentials.
- Where: `relift/src/{build,android,ios}.rs`, `runtime/host/{android_sdl3,ios_sdl3}.c`, `docs/guides/packaging.md`.
- Read first: `build_apk`, iOS `package` and `sign`, and how DS and Master System builds reach the common packager.
- Verify: package a synthetic input on each host; inspect the signed contents and required metadata, verify the signature, then install and launch through the agreed distribution path. Keep user keys out of test jobs.

### Android x86-64 and iOS simulator in CI (small each)

- Missing: CI matrix entries to build the existing Android x86-64 and iOS simulator targets, and run their fixtures where an appropriate emulator or simulator is available.
- Why: a host that accepts a target name should not silently drift into an unbuildable target.
- Where: `.github/workflows/cross.yaml`, `scripts/ci/gbcross.sh`, `runtime/tools/cross/gbcross.py`.
- Read first: the Android and iOS target tables and the release guard.
- Verify: Run the cross-build smoke for each existing target row and inspect the architecture. Where the runner can start the fixture, check its output against the native reference without requiring a physical mobile device.
- **Good first issue.**

### Cross builds for the Switch and Linux guests (medium each)

- Missing: the cross harness covers `gb`, `gba`, `n64`, `nds` and `sms`; it does not exercise Switch or Linux guest builds on Windows, Android or iOS. Its current input is a single program build and its runtime build, not a Linux shared-library graph.
- Why: compile breaks and packaging failures in these distinct link paths can go unnoticed.
- Where: `.github/workflows/cross.yaml`, `runtime/tools/cross/gbcross.py`, `relift/src/{build,layers}.rs`.
- Read first: the harness's `build.ninja` lookup and the target paths in `run_build`. Start with a synthetic program on an already supported target, not a promise to port every guest.
- Verify: a new job builds and checks the synthetic program and its linked layers on the chosen target; run it where the target supports execution and keep the release guard on.

### WebAssembly output: guests outside the current target list (large)

- Current: `wasm32-wasip1` accepts Game Boy, Game Boy Advance, Nintendo DS and Nintendo 64 cartridge projects, static x86-64 Linux projects and `input.wasm`. All four cartridge guests support mods in browser builds. The non-cartridge routes do not support `--mods`.
- Missing: runnable WebAssembly output for guests outside that list. Browser mod support for the four cartridge guests does not extend the target list.
- Why: those inputs cannot be distributed for Wasmtime or the browser runner.
- Where: `relift/src/build.rs` (`run_build`), `relift/src/wasm_c.rs`, `runtime/host/wasm`, `.github/workflows/cross.yaml`.
- Read first: the linked C path and the existing fiber and frame-channel adapters. The Nintendo DS has two CPUs and two screens; do not assume it fits the Game Boy host.
- Verify: compile a synthetic fixture for one unsupported guest and compare its output or frame hashes with the native build. Cover unsupported host features with a clear error.

### Browser runner: integrated audio and input checks (medium)

- Missing: end-to-end coverage of sound and input in the standalone browser viewer. It already has audio, Gamepad input, prebuilt module loading and browser saves. Tests with browser API doubles, a mod file test in Chromium and the Nintendo DS save journey cover different paths.
- Why: a program can draw in the browser yet be silent, lack controller input or lose data when it is reopened. A successful command or worker build does not test those paths.
- Where: `runtime/host/wasm/index.html` (`run`, `stream`, worker `video` and `path_open`), `runtime/host/wasm/channel.c`, `scripts/ci/wasm-browser.mjs`, `launcher/web/tests/mod-file-browser.mjs`.
- Read first: the `V`, `A` and `K` channel messages and the cross-origin isolation check. Keep running an existing build separate from building or importing a project in the browser.
- Verify: start a packaged fixture in a supported browser. Check that a real user gesture enables audio, that keyboard and Gamepad input are sampled and released correctly, and that sound and input remain correct after a pause and resume.

### PS4 host for GameCube: pixel-engine feedback and a console build (medium)

- Missing: a GameCube host cross-links with OpenOrbis and opengnm, with its own picture, pad and audio path. Its GX renderer ignores pixel-engine feedback writes and returns zero on reads, so counters and bounding-box results are not implemented. The cross job stops at a synthetic ELF. There is no regular CLI route to package a lifted DOL for PS4 or repeatable console test of that package. The adapter runs GameCube code; it does not accept PS4 executables as guest inputs.
- Why: a program can draw correctly and still read the wrong values from the pixel engine. A linked ELF does not prove input, video, audio or readback on hardware.
- Where: `runtime/hosts/ps4/{gxgnm,ps4main}.c` (`ps4_gx_feedback`, `ps4_gx_pe_read`), `scripts/ci/ps4.sh`.
- Read first: the desktop GX renderer's feedback and bounding-box handling, then the PS4 adapter tests and `runtime/hosts/ps4/build.sh`.
- Verify: package a lifted synthetic DOL and run it on the console. Compare pixel-engine counters and bounding boxes, a known frame, pad input and audio with the desktop result. Keep the synthetic cross-link check.

### Browser hosts: a waking core may lose its CPU (check first)

- Current: on Linux, Android and Windows, when the process may run on enough whole cores, each emulated core's guest threads run on host CPUs of their own (`rl_place_guest_core` in `runtime/core/place.c`); on macOS and iOS the thread that holds an emulated core runs in the user-interactive QoS class. Both make it less likely that a guest thread loses its CPU to a thread of another core it just woke; neither is a guarantee: the host can still preempt it. A WASI build of the Linux guest runs on one host thread (`runtime/guests/linux/hostsched_wasi.c`); threads of the `.wasm` guest are pthreads, which a browser runs as Web Workers.
- Missing: the browser host has no explicit thread affinity or QoS control for guest threads. Where guest threads of several emulated cores run as Web Workers, the browser and the OS decide when each runs, and a waking thread can lose its CPU to the thread it woke for milliseconds.
- Why: on an unpinned, loaded Linux host, a guest thread was measured losing its CPU for milliseconds right after it woke another core's thread, and one Switch program's job queue then freed an item before the waker read it again. A host that lets that happen often turns a rare race in guest code into a frequent one.
- Where: `runtime/host/wasm`, `runtime/core/place.c`, `runtime/guests/switch/ksched.c`.
- Read first: the stall measure `a_wake_to_another_core_measures_the_wakers_host_stalls` in `runtime/guests/switch/tests/test_sched.c`, and how the scheduler wakes a core's host thread when it releases `hos.lock`.
- Verify: run that measure in a browser build of a multi-core guest under a stated CPU load and report the waker stalls (the count over 0.5 ms and the longest). Check correctness with a test that injects a delay into the waker right after the wake.

### Library mode: load tests, settings and resources (medium per target)

- Missing: Native client execution checks for the macOS dynamic library and Windows DLL, and an explicit contract for settings and resources when a library is loaded by another program. Linux ELF and WASI C emission are separate existing paths.
- Why: an input library has no main and must be built for the consumer's ABI, not launched or treated as an executable project.
- Where: `relift/src/library.rs` (`dispatch`), `relift/src/library/generate.rs`.
- Read first: `docs/start/03-first-library.md`, the Counter fixture under `guests/linux/guest/library` and its generated header.
- Verify: Build a fixture library, load it from a native client on each target and check its exported calls and resource lookup outside the build directory. Check that multiple clients or instances do not pick up one another's settings.

### Nintendo DS gameplay in the browser (medium, coordinate first)

- Missing: A sustained gameplay run from the production browser build, with bounded browser memory and no custom engine stack flags. The short DS browser fixture already checks frames and save reload; it does not establish gameplay timing or memory use for a large program.
- Why: A short fixture can miss deep guest calls and peak memory during startup or play.
- Where: `runtime/host/wasm/nds.c`, `runtime/guests/nds/run/`, `launcher/web/`.
- Read first: [Nintendo DS coverage](docs/reference/coverage.md) and [packaging](docs/guides/packaging.md).
- Verify: Drive a repeatable input sequence into gameplay with the normal browser settings. Compare frames and save data to the native run, and report frame times and peak browser process memory separately from load time. Add a redistributable regression fixture for any fixed stack or memory failure.


### Linux arm64: run the launcher natively (medium)

- Missing: A repeatable native arm64 smoke test of the graphical launcher and its AppImage on Linux. Cross-build and headless checks do not exercise the display, AppImage mount, or starting a built program on arm64.
- Why: A correct package architecture does not prove that a player can open or use it.
- Where: `.github/workflows/launcher.yaml`, `launcher/`, and `launcher/tests/`.
- Read first: [the launcher release guide](launcher/RELEASES.md).
- Verify: On an arm64 Linux host, launch the AppImage without an extraction override, build and open a synthetic project, then reopen it offline. Record package, display, and process results separately.


### Matched SDK inputs for portable builds (medium per target)

- Missing: Preflight and fixtures for matched target headers, libraries and SDK tools, especially Windows MSVC x64 and arm64 and user-supplied Apple SDKs. The managed Zig route covers SDK-free targets; it does not supply these SDKs, their libraries or signing tools.
- Why: A build can find a compiler and still select headers or libraries for the wrong target.
- Where: `relift/src/resources.rs`, `relift/src/apple/portable.rs`, `relift/src/cross.rs`, `launcher/`.
- Read first: [packaging](docs/guides/packaging.md).
- Verify: Cross-build a small fixture with each supported SDK and inspect its imports and target. Reject mismatched headers or libraries before linking. Run the result on the matching host. Use user-supplied SDKs where redistribution is not allowed.


### Desktop launcher package checks on native hosts (medium per host)

- Missing: Repeatable coverage for the desktop architectures and package paths not covered by existing native smoke tests. A headless start, Rosetta run or Wine run does not establish native graphical behavior or update rollback on the corresponding hardware.
- Why: A package can start under a compatibility layer without working on a fresh machine of the target architecture.
- Where: `launcher/tests/`, `.github/workflows/launcher.yaml`.
- Read first: [the launcher release guide](launcher/RELEASES.md).
- Verify: On the uncovered native hosts, install a test package, open the launcher, build and run a synthetic project, and check update and rollback separately. Record the OS, architecture, and exact package tested.


### Packaging and clean-host checks (medium per package)

- Missing: Repeatable package-level checks for the guest build formats that are not exercised end to end on a clean host. Testing a launcher AppImage or an unpackaged game binary is not a check of the guest AppImage.
- Why: A launcher can build and run a project locally while the distribution package omits data, runtime libraries or notices.
- Where: `relift/src/`, `launcher/tests/`, and `scripts/ci/`.
- Read first: [packaging](docs/guides/packaging.md) and [the licensing guide](docs/project/license.md).
- Verify: Package a synthetic project; start it on a clean supported host and check first frame, save reload, bundled data and license notices. Check failure when a required file is missing. Keep this separate from publishing real release assets.


## 4. Player features

### Player-selected multisample anti-aliasing on more renderers (medium)

- Current: GameCube has a renderer path for player-selected MSAA. The menu checks the renderer's supported sample counts. Window post filters such as FXAA, SMAA 1x and CMAA2 are a separate path. So are guest-requested NVN multisample targets.
- Missing: extend player-selected MSAA to additional renderers only where it can change the actual sample count without changing guest-visible results.
- Why: MSAA needs to happen while drawing the scene, not on the finished picture. A selectable option should match an actual renderer capability.
- Where: `runtime/core/post_caps.c`, `runtime/core/menu.c` and the selected guest renderer; see `runtime/guests/gc/tests/test_gxvk.c` for player-selected MSAA and `runtime/guests/switch/vk/tests/test_nvn_msaa.c` for guest-requested MSAA.
- Verify: measure the actual sample count and resolve on supporting hardware, compare shown pixels with the option on and off, and test the unsupported-choice response.

### Upscalers: real host coverage (medium, coordinate first)

- Current: the window stage has spatial filters including FSR 1, NIS and SGSR 1. The in-frame path can use TAA, SMAA T2x, SGSR 2, Arm ASR, FSR 2, FSR 3.1 and vendor libraries for DLSS, FSR 4 and XeSS when the device and scene inputs allow it. MetalFX Spatial and Temporal have a backend and availability checks. Translated guest DLSS is a separate path.
- Missing: for each vendor backend, record a run on supported hardware that confirms which method ran and which result it produced. A fallback image does not establish that the requested method worked.
- Why: a fallback picture can hide an unavailable or incorrectly selected backend.
- Where: `runtime/core/upscale.c`, `runtime/core/vendorup.c`, `runtime/core/sceneup.c`, `runtime/guests/switch/nvn/nvn_dlss.c`.
- Read first: the existing scene inputs and fallback rules. A temporal backend needs valid depth, motion and jitter, not just the finished picture.
- Verify: use `runtime/core/tests/test_upscale.c`, `runtime/core/tests/test_upscale_images.c` and `runtime/core/tests/test_vendorup.c`; on supported and unsupported hosts check the reported active method, then run a sequence through resize and history reset. Check that an unfiltered option stays unchanged.

### Save states (large)

- Missing: no player command saves and restores a whole running machine. Cartridge saves store persistent data, the diagnostic snapshot collects files and logs, and device helpers such as the Master System PSG save and restore only their own state. The Game Boy checker uses its oracle's state format, not a runtime save format.
- Why: resume a session at the same point and make tests easier to repeat.
- Where: `runtime/core/sched.c`, `runtime/core/snapshot.c`, `runtime/guests/sms/psg.c`, `check/src/gb/machine.rs` and the first guest's run loop and devices.
- Read first: agree on a format and a safe boundary in the issue. Start with one hardware guest. Store guest memory, CPU and device state and pending events; do not dump host stacks, pointers or graphics handles. Decide how saves, audio buffers and older or incompatible state files are handled.
- Verify: at the agreed boundary save and restore in a fresh process. Compare memory, frames and audio with an uninterrupted run of the same input. Reject a mismatched program or a damaged state without changing the running machine or its saves.

### Mouse and stick capture in input settings (small to medium)

- Missing: the SDL3 settings already capture keys, pad buttons and triggers and save the new binding. The binding model also accepts mouse controls and stick axes, but the capture handler does not offer mouse buttons, mouse look or the full stick axes. They still need manual bindings where the guest exposes them.
- Why: Players should not need to edit a file to bind a control the input model already accepts.
- Where: `runtime/host/window_sdl3.c` (`bind_event`), `runtime/core/menu.c`, `runtime/core/ports.c`, `core/input/src/native.rs`.
- Read first: [Input ports and bindings](docs/reference/input.md). Agree how to tell a deliberate movement from stick drift or the pointer moving to a menu control.
- Verify: extend the menu input tests; use a synthetic program to check capture, cancel, persistence after restart, and that the captured event does not also reach the guest.

### Library projects in the native launcher (medium, coordinate first)

- State: the native launcher has a library, per-project settings, component downloads and a build queue. It reads build metadata without running the input.
- Missing: Target, output and resource choices for library projects in the native launcher. The launcher already queues a library build, but uses one fixed build target. The CLI supports native Linux ELF, macOS arm64 dynamic libraries and Windows x64 DLLs, and can emit C for Linux AArch64 library inputs targeting WASI.
- Why: The consumer's ABI, not the current launcher host, decides which library product is useful.
- Where: `launcher/src/ui/source_view/`, `launcher/src/addons.rs`, `launcher/src/backend.rs`.
- Read first: [Use an arm64 library from a host C application](docs/start/03-first-library.md), which states the current CLI and launcher limits.
- Verify: Open a synthetic library project in the launcher, select an available target and build it. Check that target-specific output choices match the CLI, that unsupported choices have a reason, and that the resulting client uses the selected resources.

---

### Settings that save without taking effect (medium, one group at a time)

- Missing: Some settings can be saved in the launcher or pause menu without a corresponding effect on the selected guest or renderer. Both interfaces should offer only applicable player choices; correctness workarounds should remain debug overrides.
- Why: Persisted settings are not useful if they leave the game unchanged or imply a capability the host lacks.
- Where: `relift/src/game_settings.rs`, `runtime/core/settings.c`, `runtime/core/menu.c`, and the affected guest renderer.
- Read first: [configuration](docs/reference/configuration.md) and [debug settings](docs/reference/debug-settings.md).
- Verify: For each changed group, check both interfaces with supported and unsupported configurations. Change and reload each offered value, assert the actual effect or documented restart, and check that debug overrides still parse without appearing in either player interface.


### A project-defined pause menu (medium, coordinate first)

- Missing: A project can change the existing menu's style, labels and assets. It cannot supply a replacement layout with working controls wired to the same settings, input and resume actions.
- Why: A project can match the game's presentation without reimplementing settings persistence or leaving the player stuck in a menu.
- Where: `relift/src/menu_theme.rs`, `runtime/core/menu.c`, `runtime/core/menu_draw.c`, and `runtime/host/menu_rmlui.cpp`.
- Read first: [configuration](docs/reference/configuration.md) and [input](docs/reference/input.md).
- Verify: Use a synthetic project with a different layout and a working setting. Open, navigate, change the setting and resume with keyboard and controller. Check the shipped menu still works with no replacement and when a replacement cannot load.


### Pause menu shortcuts shown to the player (small)

- Current: the menu uses the active controller shortcut and supports a disabled controller binding; `menu_names_the_current_controller_shortcuts_in_plain_words` covers these cases.
- Missing: cover the full shortcut hints and their actions end to end for the standard and project-themed menu, including configured keyboard shortcuts and a disabled controller shortcut.
- Why: a displayed shortcut should work when another program takes the controller's Guide button, and a disabled shortcut should not be offered as a fallback.
- Where: `runtime/core/menu.c`, `runtime/core/menu_draw.c`, `runtime/core/menu_wire.c`.
- Read first: [input](docs/reference/input.md).
- Verify: show the hints with default, custom and disabled bindings, then open the menu using the shown keys or buttons. Check both the standard and project-themed menu.


## 5. Tooling, CI and docs

### Test-ROM coverage per guest

#### Game Boy corpus growth (small)

- Missing: CI runs 42 selected cases from public suites, not the complete suites. Add coverage for behavior those cases miss.
- Why: A regression outside the selected cases can pass all current shards.
- Where: `runtime/guests/gb/devtests/ci_cases.toml`, `runtime/guests/gb/devtests/ci_corpus.py`, `scripts/ci/gb-corpus.sh`.
- Read first: The selected case manifest and each suite's license and expected result format.
- Verify: add one licensed case that checks behavior the subset misses. Check it fails on a wrong answer and the affected split passes on a cold runner under 15 minutes.
- **Good first issue.**

#### GBA public suites in CI (medium)

- Missing: there are synthetic GBA end-to-end cases, including the web smoke fixture, and a NanoBoyAdvance oracle harness. There is no CI corpus of fetched public GBA suites run through relift.
- Why: Public suites can exercise timing and device cases not covered by synthetic smoke tests.
- Where: `relift/tests/e2e_gba.rs`, `check/oracle/nba/`, `scripts/ci/gb-corpus.sh` as a model.
- Read first: check each suite's license and pin fetched files by hash.
- Verify: define a pass and fail signal for each ROM, including timeout and wrong output. Check the job catches a failure.

#### N64 public suites in CI (medium)

- Missing: A CI job for suitably licensed public Nintendo 64 test ROMs. The synthetic fixture compares a frame to a recorded ares hash, and some public RSP answers are tested without running the ROM itself.
- Why: Tests built from individual expected answers do not exercise the public suite as a whole program.
- Where: `relift/tests/e2e_n64.rs`, `check/oracle/ares/`, `scripts/ci/tests-relift-e2e.sh`.
- Read first: The suite inventory and pinned reference answers in `docs/coverage/n64/`.
- Verify: Pin the chosen test ROMs and expected hashes and run the relift builds to the same fixed frame in CI.

#### Nintendo DS public suites in CI (medium)

- Missing: CI runs the repository's timing and main RAM arbitration ROM builds. It does not run a broader fetched public DS suite.
- Why: A fetched suite can exercise combinations of CPU and device behavior beyond the local timing fixtures.
- Where: `scripts/ci/nds-timing-sdk.sh`, `relift/tests/e2e_nds_timing.rs`, `.github/workflows/ci.yaml`.
- Read first: The suite inventory in `docs/coverage/nds/` and the existing pass signals.
- Verify: run one suitably licensed, hash-pinned suite with a stable pass signal. Do not add it to a job that already needs most of its time limit.

#### Master System family public ROMs (small)

- Missing: `z80-sst` and `z80-zexdoc` test the CPU; synthetic Master System and SG-1000 cartridges test parts of the machine. There is no job for a public VDP or Master System ROM suite.
- Why: Correct Z80 results alone do not establish console video or device behavior.
- Where: `scripts/ci/`, `relift/tests/e2e_sms.rs`, `relift/tests/e2e_sg.rs`.
- Read first: The Master System family suite inventory in `docs/coverage/sms/`.
- Verify: one licensed, hash-pinned ROM with a known memory, frame or audio result; show a wrong answer fails.

### CI jobs

#### Enforce the 15-minute job limit (small)

- Missing: A repository-wide check for explicit job timeouts at or below 15 minutes. The release-workflow check covers only its named workflows and does not identify the existing long LLVM build exception by exact job.
- Why: An unbounded or oversized job can miss the project CI budget without failing a check.
- Where: `scripts/ci/workflows.sh`, `scripts/ci/workflow-pins-test.sh`, `.github/workflows/llvm-wasm.yaml`.
- Read first: `scripts/ci/release-workflows-test.sh` and the documented LLVM build exception.
- Verify: Make the check fail for an absent timeout and an over-limit timeout in a fixture workflow, and allow only the named browser LLVM `build` job while that exception remains. Measure cold jobs separately; passing a timeout check does not prove a job finishes within it.
- **Good first issue.**

#### Compile the SDL3 audio host for Windows and Android (small)

- Missing: the Linux and macOS runtime jobs syntax-check `runtime/host/audio_sdl3.c` and the libopus host shim. The Android host guard checks only the Android window and display sources; it does not cover the audio source. The regular cross matrix does not check this backend for Windows or Android.
- Why: Host-specific declarations and compiler flags can break audio even when the common tests pass.
- Where: `runtime/Makefile` (`host-check`), `scripts/ci/runtime-tests.sh`, `scripts/ci/android-host-check.sh`, `.github/workflows/cross.yaml`.
- Read first: The native `host-check` rule and the target header setup in the cross harness.
- Verify: syntax-check with the target's headers and flags; a planted target-specific error must fail the job.
- **Good first issue.**

#### ShellCheck over `scripts/ci` (small)

- Missing: the workflow check calls actionlint with `-shellcheck=` and does not run ShellCheck over `scripts/ci/*.sh`.
- Why: Workflow validation does not catch standalone shell quoting mistakes.
- Where: `scripts/ci/workflows.sh`, `.github/workflows/ci.yaml`.
- Read first: pin ShellCheck by version and SHA-256 in `scripts/ci/lib.sh`, as for the other tools. Fix what it finds rather than hiding the warnings.
- Verify: the check passes and fails on a planted quoting error.
- **Good first issue.**

#### Check license notices in the final packages (medium, coordinate first)

- Missing: Byte checks for the full notice inventory in the built packages. The launcher AppImage already extracts and checks its runtime notice, but that is not coverage of all the AppImage notices or of the other package formats.
- Why: Staging the notice is not enough if the exported package drops or changes it.
- Where: `scripts/ci/workflows.sh`, `scripts/ci/test_launcher_notices.py`, `launcher/android/package.sh`, `launcher/appimage.sh`, `.github/workflows/launcher.yaml`.
- Read first: The scoped manifest and [the licensing guide](docs/project/license.md).
- Verify: Inspect the unpacked output of each covered package job and compare each notice against the expected inventory. Use a fixture with a missing or changed notice to check the failure path.

### Commands

#### `relift check` and `relift where` (small to medium)

- Missing: both parse and stop with "not implemented yet". `relift-check` is a separate checker; keep its dependencies out of the release CLI. `where` could join the addresses and symbols already used by reports and analysis.
- Why: These commands currently advertise entry points that cannot check an input or resolve an address.
- Where: `relift/src/cli.rs`, `relift/src/main.rs`, `relift/src/report.rs`, `check/README.md`.
- Read first: The CLI command definitions and the module and symbol data already used by reports.
- Verify: add CLI cases for a known address, no match and a module-relative address. For `check`, state the checker and fixture used and test that a mismatch gives a failing exit status.

#### `relift coverage` and `relift diff` beyond Switch (medium)

- Missing: `coverage` builds its rows from the Switch project loader and `diff` uses the Switch live-run harness. Other guests have their own discovery tools. Start by exposing one more guest through `coverage`; live comparison is a separate step.
- Why: Contributors need the same discovery diagnostics and comparison tools for other guests.
- Where: `relift/src/coverage.rs`, `relift/src/switch/diff.rs`, the guest's `tools` and discovery code.
- Read first: The existing Switch coverage rows and the next guest's discovery output; start with a common field that can be checked.
- Verify: use a synthetic input with known entries and one unresolved transfer. Check module-relative addresses and JSON output; for `diff`, catch a deliberate mismatch.

### Documentation

#### Generate the native input port table (small)

- Missing: the input reference's hand-written table omits Nintendo 64 and the Master System family, which already have declarations in code.
- Why: A hand-written table can drift as guests add ports.
- Where: `docs/reference/input.md`, `core/input/src/native.rs`, `.docgen.yaml`, `scripts/ci/docs.sh`.
- Read first: The source declarations and the existing docgen markers in the input reference.
- Verify: have docgen read the declarations and generate the table. Change a fixture or declaration and show `check -diff` catches the stale table. Run `scripts/ci/all.sh docs`; do not edit generated marker bodies.
- **Good first issue.**

#### Missing pages and stale statements (small each; good first issues)

- Missing: An individual Nintendo DS guest page on the docs site, appropriate Z80 and RSP links, and the missing VR4300 checker table row. Some N64 RDP and audio, ARMv5TE, Vulkan build and console import statements also lag behind the code.
- Why: A missing page or an outdated claim can send a contributor to the wrong code.
- Stale statements to fix: the Nintendo 64 README says RDP and audio are absent; the ARM32 README says no guest uses ARMv5TE; the Vulkan forwarding README says a Switch build does not compile it or the host code; the first-console-import guide lists Switch and the two Game Boy families as if those are the only console inputs.
- Where: `guests/nds/`, `guests/n64/README.md`, `cpus/arm32/README.md`, `runtime/gpuapi/vk/README.md`, `docs/start/03-first-game.md`, `docs/nav.md`, `check/README.md`, `launcher/RELEASES.md`.
- Read first: The docs navigation and the current guest, checker and runtime entry points.
- Verify: Confirm each corrected statement against the relevant source or a fixture. Run the generated-docs check and build the site; open all changed pages and check their links.

---

### A matched native profiling toolchain (medium)

- Missing: Managed selection can locate a matching profile reader, but it does not provide a complete native Clang, instrumentation runtime and `llvm-profdata` set for each desktop host. The browser compiler is a separate component.
- Why: A user should be able to generate, merge and use profiles without guessing which LLVM versions work together.
- Where: `relift/src/pgo.rs`, `launcher/src/components/`, `scripts/ci/native-tool-pins.json`.
- Read first: [configuration](docs/reference/configuration.md) and [the launcher release guide](launcher/RELEASES.md).
- Verify: In a clean host environment, generate a profile with the selected compiler and runtime, merge it with the matching reader and use it in a second build. Check required shared libraries and reject an incompatible profile tool.


### Android build tools from official SDK downloads (medium)

- Missing: The offline archive verifier does not install an Android SDK or JDK. A launcher-managed setup needs exact host-specific pins, explicit acceptance of the matching SDK terms and a checked install from the official source.
- Why: The offline pin list cannot tell whether a player has accepted those terms or whether the installed SDK is complete.
- Where: `scripts/ci/android_toolchain_pins.py`, `launcher/src/components/`, and `relift/src/android.rs`.
- Read first: [packaging](docs/guides/packaging.md) and `scripts/ci/android_toolchain_pins.md`.
- Verify: Reject a declined or outdated consent, a changed archive and an incomplete staging tree. On each enabled host, build and verify a synthetic APK using the selected SDK, NDK and JDK. Do not mirror SDK packages without redistribution rights.


### Prebuilt Rust runtime link inputs (medium per target, coordinate first)

- Missing: Cover the build targets and feature combinations that still compile Rust link inputs from source. Treat managed Rust archives, native C runtime kits and standalone library output as separate products.
- Why: Installing an ordinary C build toolchain should be enough for a managed build with matching prebuilt inputs.
- Where: `relift/src/xlate.rs`, `relift/src/runtime_link.rs`, `launcher/src/components/`, and `.github/workflows/release-runtime.yaml`.
- Read first: [packaging](docs/guides/packaging.md) and [the launcher release guide](launcher/RELEASES.md).
- Verify: Build a synthetic project on a clean path without Cargo using the exact target and feature set. Refuse an archive for a different target or release. Check browser and native archives separately.


## 6. New guests

This section is for systems with no guest implementation. Open work on systems with code belongs under [Guests](#1-guests) or [CPU and GPU translators](#2-cpu-and-gpu-translators). Propose a plan in an issue before writing code: a new guest takes several PRs.

The Game Boy guest is a model for a small hardware-register guest. See `cpus/sm83` for the decoder, Sail model and generated lift, `guests/gb/` for formats, discovery and tools, and `runtime/guests/gb/` for the machine. Start with one documented input format, one public or synthetic test program and a way to compare its results. A new guest needs a README, the workspace and runtime charter checks, and zero interpreted guest instructions at run time. If no suitable Sail model exists, see `cpus/sm83/sail/sm83.sail` and `core/sail` for how to write one.

### NES (large)

- Missing: no 2A03 CPU model or NES guest.
- Why: The CPU and device timing are prerequisites for a lifted NES program.
- Where: Start with `cpus/` and `guests/`; keep machine devices separate from CPU translation.
- Plan: a 6502 model with the 2A03's behavior, iNES and NES 2.0 import, and runtime devices for the PPU, APU, pads and cartridge mapper. Agree which unofficial opcodes and which mapper the first test needs.
- Read first: nesdev's CPU, PPU timing, APU and mapper references.
- Verify: CPU known-answer cases, then a licensed public test ROM and frame hashes against a reference.

### Sega Genesis and Mega Drive (large)

- Missing: no 68000 lifter or Genesis guest. The Z80 lifter and runtime already exist.
- Why: The existing Z80 support is only one part of the machine.
- Where: Start with `cpus/` and `guests/`; see `runtime/guests/sms/` for the existing Sega 8-bit path.
- Plan: start with a 68000 model and cartridge import; add the VDP, audio and bus arbitration. Show how to find Z80 code uploaded at run time without interpreting it.
- Read first: the 68000 programmer's manual, the Sega hardware references and ares as an oracle.
- Verify: licensed 68000 known-answer cases and a public test ROM, with frame and audio hashes against a reference.

### Super NES (large)

- Missing: no 65816 or SPC700 lifter and no Super NES guest.
- Why: Both CPUs and their shared timing determine the output of a running machine.
- Where: Start with `cpus/` and `guests/`; use the existing two-CPU guests as structural references.
- Plan: model both CPUs and the ordered machine that runs them. Start with a simple cartridge, PPU and sound DSP; leave cartridge coprocessors for later.
- Read first: the SNES development wiki, the console hardware references and `runtime/guests/nds/order.c` for an ordered machine with two CPUs.
- Verify: licensed CPU cases for both processors, then frame and audio hashes from a public or synthetic test ROM.

### Nintendo 3DS (large)

- Missing: no ARMv6K/ARM11 profile and no 3DS guest.
- Why: The current ARM32 profiles and Nintendo DS devices do not supply a 3DS machine.
- Where: `cpus/arm32/`, `guests/`, and the shared runtime interfaces.
- Plan: a guest with kernel objects and services like Switch, plus an ARM11 profile and a PICA200 graphics path. Start with a small CPU and service test before graphics.
- Read first: 3dbrew and the existing ARM32 profiles. Treat copyleft reference code as a source of facts only.
- Verify: CPU known-answer tests and a public homebrew test program with a recorded result.

### Dreamcast (large, no plan yet)

- Missing: no SH-4 lifter, PowerVR path or Dreamcast guest.
- Why: A first milestone needs to separate CPU lifting from basic machine startup and graphics work.
- Where: Start with the guest inventory in `docs/coverage/planned.tsv` and the existing CPU and guest interfaces.
- Read first: The SH-4 architecture manual and public Dreamcast hardware references.
- Verify: Agree on the first milestone before writing a port. Name a synthetic instruction fixture and a boot result that can be compared with a reference.
- Plan: propose the CPU description, the first input format and one public program that can run before graphics. Use a hardware reference or a licensed oracle for the first comparison.