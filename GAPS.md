# Open work

A menu of work that contributors can pick up, grouped by area. Each entry says what is missing, why it matters, where it lives in the tree, how big it is, what to read first, and how to verify a fix. Every "missing" claim was checked against the code on the x86 gate branch (the Linux and Windows guests and the x86 CPU included) when this page was written; where the check was a name search or a doc statement, the entry says so, and you should re-check before you start.

## How to claim a gap

Open an issue first, name the gap by its heading, and say what you plan to do. Many areas have active work, and the maintainer lands finished work in batches, so a two-line thread avoids two people writing the same thing. Wait for a yes on anything marked medium or large. Small entries marked **good first issue** may go straight to a PR, but still say in an issue that you took one.

Sizes: **small** is under about 300 changed lines or a few days' work, **medium** is up to about 1,500 lines, **large** is more, usually in several PRs.

The rules in [CONTRIBUTING.md](CONTRIBUTING.md) apply to every entry: exact behavior, no per-game hacks, zero interpreted guest instructions, no game data in the repository, permissive licenses only. Public test ROMs are fetched by hash into the CI work dir, never committed; check a ROM's license before CI uses it.

## Coordinate first

These areas have active work. Do not start in them without an issue and an answer from the maintainer; there is likely a branch you would collide with.

| Area | Where |
|---|---|
| The Switch 2 NVN2 graphics layer and its services | `runtime/guests/switch/nvn`, `runtime/guests/switch/srv_*.c` |
| The Maxwell (SM53) shader translator and the Switch 1 NVN path | `gpus/sm53`, `guests/switch/guest/src/nvndriver.rs` |
| The SM86 translator, DLSS and the temporal upscalers | `gpus/nv`, `gpus/sm86`, `runtime/core/post.c`, `runtime/core/upscale.c` |
| Nintendo DS discovery and 3D | `guests/nds/analyze`, `runtime/guests/nds/gpu3d*.c` |
| Nintendo 64 RSP timing (and RDP timing) | `runtime/cpus/rsp`, `runtime/guests/n64`, `guests/n64` |
| The Linux x86 and x86-64 guests and the x86 CPU | `guests/linux`, `runtime/guests/linux`, `cpus/x86`, `runtime/cpus/x86`, `runtime/cpus/x64` |
| The Windows guest | `guests/windows`, `runtime/guests/windows`, `relift/src/windows.rs` |
| A macOS guest (planned, no code yet) | would start in `core/objfile` (a Mach-O reader) and a new `guests/macos` |

Smaller entries below that touch these folders say so.

## Index

| Area | Entries |
|---|---|
| 1. Guests | Switch, Switch 2, Game Boy, Game Boy Advance, Nintendo 64, Nintendo DS, Master System family, Linux x86 and x86-64, Windows |
| 2. CPU and GPU translators | A64, x86, SM53, SM86, shader scan, Vulkan forwarding, sync points on hardware guests |
| 3. Runtime and hosts | Windows, macOS, Linux arm64, Android, iOS, presentation, packaging, web |
| 4. Player features | Anti-aliasing and upscalers, save states, input, launcher |
| 5. Tooling, CI and docs | Test-ROM coverage, CI jobs, commands, docs |
| 6. New guests | WebAssembly, macOS, NES, Genesis, PS1, SNES, 3DS, 32-bit PowerPC Linux, GameCube, PS3 SPU, later systems |

---

## 1. Guests

### Switch

#### Missing system services (medium each)

- Missing: the service registry in `runtime/guests/switch` has no handler, by a name search, for the audio input service (`audin:u`, the microphone), the NFC service (`nfc:*`; the amiibo service `nfp:user` exists, and local wireless `ldn:u` has `srv_ldn.c`), the album and screenshot services (`caps:*`), the DNS resolver (`sfdnsres`), play statistics (`pdm:*`), Bluetooth management (`btm`) and the bad-word filter (`ngc`). Play reports (`prepo:*`), the network setup, name and TLS services (`nifm:u`, `nsd:*`, `ssl`) and sockets (`bsd:*`, over an in-process loopback) answer as a console with no network does. A game that opens one stops with a report naming the service (`rl_report_unknown`, or an error result under `RELIFT_STRICT`).
- Why: each is a stop for a class of games. Several can answer "not available" or "empty" truthfully and exactly, which is what the console does with no hardware or network.
- Where: `runtime/guests/switch/services.c`, `srv_*.c`, `ipc.c`; tests in `runtime/guests/switch/tests/test_srv_*.c`.
- Read first: switchbrew's service pages (command ids and structures), the SDK behavior of the game's own code when a service returns an error.
- Verify: a C test per command through `rl_svc` and IPC like the existing `test_srv_*.c`; `make -C runtime test`. Label any value you infer as inferred and cite where it came from.
- **Good first issue:** `pdm:*` (a report sink that accepts and discards; `prepo:*` in `srv_prepo.c` is the model).

#### Motion input (medium)

- Missing: the input model declares no motion ("Motion is not declared yet" in `docs/reference/input.md`), and the sixaxis commands in `runtime/guests/switch/srv_hid.c` (`ActivateSixAxisSensor`, `StartSixAxisSensor` and the rest of that block) are stubs. Rumble is done: the vibration commands reach the pad through `pad_rumble` in `runtime/host/window_sdl3.c`.
- Why: games that read the gyroscope stop at the HID shared-memory commands or run without motion.
- Where: `core/input/src/native.rs`, `runtime/guests/switch/hid_priv.h`, `srv_hid*.c`, `runtime/host/window_sdl3.c`.
- Read first: switchbrew HID shared memory and sixaxis pages; SDL3's gamepad sensor API.
- Verify: a scripted sensor port (`RELIFT_INPUT_SCRIPT`) read back through the HID shared memory in a C test.

#### Small stops found by running programs (small each, check first)

Each of these was seen as a stop or a wrong answer in a program, and the cause was not chased. Re-check the current behavior first; a name search is all that was done.

- Thread suspend: no handler for `svcSetThreadActivity` (0x32) was found in `runtime/guests/switch` by a name search; a program that suspends another thread stops with an unknown-svc report. Where: `runtime/guests/switch/svc*.c`, `ksched.c`. Verify: a C test that pauses a thread and sees it not run.
- The loader service for NRO programs (`ldr:ro`) has no handler by a name search, so a program that loads a module at run time through the SDK's own loader stops. Where: `runtime/guests/switch/services.c`; `guests/switch/formats` already reads NRO files. Verify: a synthetic NRO loaded through the IPC commands.
- The shared font fallback: the `Nintendo extension` font (`pl:u`) has no copy shipped with relift, so a program that draws those symbols with no font in the import shows boxes. Where: `runtime/guests/switch/srv_pl*.c`, the fallback fonts found beside the program. Read first: the licensing of any font you would ship; relift ships only open fonts.
- `nvnTextureCompare` of a pointer that is not a texture the layer made stops with "not a texture" (`runtime/guests/switch/nvn/nvn_tex.c`), where the console's driver compares the bytes. Verify: a test that compares a texture with a copy of its object.
- `nvnProgramSetShaders` with a program whose code the layer cannot find an end for stops with "stage 0 has no end" (`nvn_draw.c`). The cause is open: a program in a pool the layer has not seen, or a terminator form the scan misses.
- Two Switch programs draw their picture into the top-left 1280x720 of a 1080p surface. The cause is unknown: the presenter's scaling, or the surface size the layer reports. Check first. Where: `runtime/gpuapi/vk`, `runtime/core/present*.c`.

#### 32-bit address spaces (medium)

- Missing: "The Switch guest does not support 32-bit address spaces (the core does)" (`runtime/README.md`, Known limits).
- Why: 32-bit programs, including first-party ones, import but cannot run.
- Where: `runtime/guests/switch/kmem.c`, `loader.c`; `guests/switch/guest/src/program.rs`; `cpus/arm32` (the lifter exists, no Switch-flavored guest uses it).
- Read first: switchbrew on process address space types and 32-bit processes; this also needs an AArch32 instruction set check on the Switch's Cortex-A57.
- Verify: a synthetic 32-bit NSO built in tests; `relift-check` for any new instruction form.
- Size note: likely large because it needs the ARM32 lifter on the Switch frontend.

#### Exact preemption (large)

- Missing: where Horizon preempts a thread at any instruction, the runtime preempts at the next svc or preemption point (`runtime/README.md`, Known limits).
- Why: lock-free spin code and timing-sensitive games can behave differently from the console.
- Where: `runtime/guests/switch/ksched.c`, `core/emit` (the preemption check), `docs/abi.md` section 14.
- Read first: the ABI document section on preemption; the cost of a check in call-free loops (they are exempt to keep vectorization).
- Verify: a synthetic two-thread program that depends on a higher-priority wake-up inside a call-free loop; a measured cost in the existing benchmarks.

#### Shared memory on 16 KiB host pages (medium)

- Missing: views that do not fill their host pages need the rest free, and a second view at another offset is refused while the first is mapped (`runtime/README.md`, Known limits).
- Why: Apple and some Android hosts use 16 KiB pages; a game that maps small shared objects at odd offsets stops.
- Where: `runtime/core/vm.c`, `runtime/guests/switch/kmem.c`; test with `RELIFT_HOST_PAGE=16384`.
- Verify: `switch_tests` with `RELIFT_HOST_PAGE=16384` and `65536`, plus new cases for the refused layouts.

### Switch 2

The NVN2 graphics layer and the services it needs are in the coordinate-first list; most of what is open there is in progress, so ask the maintainer before you touch it. Services shared with the Switch are in the Switch section.

#### The software keyboard applet (medium, in progress on branch `swkbd`)

- State: the applet is answered by relift itself (library applet storages, channels and events in `runtime/guests/switch/srv_am_*.c`) with a text-entry panel on the desktop and on phones, or a scripted answer from the settings (`text_entry.text`). It works for a program that asks for a name. Still open: on Android with the on-screen controller in use the panel has no renderer to draw on, so the settings' answer is used; text checks by the application and customized dictionaries are read but not exercised.
- Where: `runtime/guests/switch/srv_am_swkbd.c`, `runtime/core/textentry*.c`, `runtime/host/window_sdl3.c`.

#### Vertex attribute registers past the bound count (small, check first)

- Missing: `nvnCommandBufferBindVertexAttribState` with fewer attributes than a later program reads. relift keeps the register an earlier bind wrote (register persistence); this is inferred, because the GPU macro's code (method 0xe96) is not in any lifted function and was not found.
- Why: a wrong guess changes which attribute a program reads silently. The alternative is that the macro resets the rest.
- Verify: a capture of the draw described in the console-only values list; otherwise the entry stays labeled `inferred:`.

#### Shading-rate image and palettes (medium, in progress)

- Missing: the NVN shading-rate image and its palettes are accepted and drawn at full rate. Next is `VK_NV_shading_rate_image` on hosts that have it, which keeps the picture exact where the console's rate is full and saves work where it is not; a host without it stays at full rate.
- Where: `runtime/guests/switch/nvn`, `runtime/gpuapi/vk`.

#### GPU counter reports (medium, in progress)

- Missing: reports that read a counter at a later point than the command that wrote them are deferred (in progress). 15 counter types map to Vulkan queries; types 9 and 14 have no host counterpart and read 0.
- Verify: `switch_tests` nvn counters; a program that reads each type back.

#### The game's own DLSS, translated (large, paused)

- Missing: the translated DLSS network runs on hosts that pass the device probes (`picture.upscaler=game`), but one kernel hangs NVIDIA GPUs; the cause is not known and it has not been run on those devices since. A program whose kernels the build cannot prove safe must not run on an NVIDIA device. Cooperative-matrix HMMA is in progress on branch `coopmat` (below).
- Where: `gpus/nv`, `gpus/sm86`, `runtime/guests/switch/nvn/nvn_dlss.c`.
- Verify: `kat/` programs and `scripts/ci/mesh-kat.sh`; a supervised run on a device whose reset is cheap.

#### Cooperative-matrix HMMA where bit-exact (medium, in progress on branch `coopmat`)

- Missing: the HMMA instruction runs through a helper function that is exact and slow. `VK_KHR_cooperative_matrix` is used where a device probe (`hmmaCooperativeMatrix`) proves the layout and the arithmetic; the translator handles the 16x8x16 and 16x8x8 half forms only, and the inlined form was larger than the helper, so it is one helper per shape.

#### Speed of a large game on the Switch 2 path (large, in progress)

- State: a Switch 2 program with a large open world runs GPU-bound at about 15% of the console's speed on a desktop GPU; where the GPU time goes is being profiled. The NVN memory mirror (`nvn.memory`, a Vulkan buffer per pool instead of importing the guest's pages) and the RenderDoc frame capture trigger (`RELIFT_RENDERDOC_CAPTURE`) are landing with it.

#### Dull specular highlights on characters (small, in progress)

- State: a Switch 2 program shows flat highlights on characters where the console shows sharp ones; the lighting translation is being checked.

#### A moved or bare build binary loses its data (small)

- Missing: a built Switch 2 program that is copied away from its build folder, or built as a bare binary, no longer finds its romfs, shader table or pipeline cache, and then fails late or draws nothing. It should find its data, or stop at start with a message naming what is missing (the romfs map's source file already stops clearly).
- Where: `runtime/guests/switch/loader.c`, `runtime/guests/switch/nvn`, `relift/src/` (what `relift build` writes beside the program).
- Verify: build a program, move it, run it: either it runs or it stops at once and says which file it wants.

#### Android game builds (large, waits)

- Missing: Switch 2 programs do not build for Android yet; the work waits until desktop performance is acceptable.

#### Console-only values (small to medium, needs a capture)

- Missing: a few NVN2 and service values cannot be settled from the SDK, switchbrew or the game's code. Where the code picks one, its doc comment says `inferred:` with the source.
- Why: a wrong inferred value is a silent accuracy bug. A capture from real hardware settles it.
- Where: search the C and Rust for `inferred:`.
- Verify: only a hardware capture settles it; otherwise leave the value labeled.

### Game Boy and Game Boy Color

#### Unsupported cartridge mappers (small to medium each)

- Missing: `runtime/guests/gb/cart.c` maps these header types to `RL_GB_MBC_UNSUPPORTED`: MMM01 (0x0B to 0x0D), MBC6 (0x20), MBC7 (0x22, with its accelerometer and EEPROM), the Pocket Camera (0xFC), TAMA5 (0xFD), HuC3 (0xFE) and HuC1 (0xFF). Import of such a ROM reports an unsupported mapper.
- Why: several licensed games use them; MBC7 and HuC3 need new input and real-time-clock or sensor devices.
- Where: `runtime/guests/gb/cart.c`, `mbc.c`, `mem.c`, `rtc.c`, tests in `runtime/guests/gb/tests/test_mbc.c`; `guests/gb/formats`. The devices come from rustyboi-core in `guests/gb/devices`; check whether the device library also needs the mapper.
- Read first: Pan Docs (the MBC pages), gbdev's pages on the less common mappers, SameBoy (MIT) as a behavior reference.
- Verify: synthetic cartridges in `test_mbc.c` for the register map; public mapper test ROMs through `scripts/ci/gb-corpus.sh`.
- **Good first issue:** MMM01 (a banking-only mapper, no new device).

#### Link cable, printer and infrared (medium, check first)

- Missing: not checked. The serial port is a scheduler device slot (`runtime/guests/gb/io.c`), and the built program has no way to connect two programs or a printer.
- Why: link-cable features (trading, two-player) cannot be used.
- Where: `runtime/guests/gb/io.c`, `runtime/guests/gb/gbdev.c`, `runtime/guests/gb/exact/gbmain.c`.
- Read first: Pan Docs on serial transfer; decide a transport (a socket, a pipe) with the maintainer first.
- Verify: two headless programs exchanging a byte; the serial test ROMs in the public suites.

#### Super Game Boy features (small, check first)

- Missing: the `sgb` and `sgb2` hardware models exist (`runtime/guests/gb/postboot.c`); check whether the command packets (borders, palettes, multiplayer) are handled.
- Where: `guests/gb/devices`, `runtime/guests/gb/gbdev.c`.
- Verify: the SGB test ROMs in the public corpus (`samesuite_sgb` is already a CI case); add cases for commands.

### Game Boy Advance

#### Code a program copies to EWRAM and enters (medium)

- Missing: `doom.gba` (the GBA port of Doom, homebrew; sha256 584552a46d15c6df...) stops at frame 4 with "missed code: no function at guest 0x2000000" (EWRAM+0x0, reached by an entry transfer; the words there start `eb00017a e28f7b03 e2877f63`, an ARM branch and the start of a relocatable routine). The program copies its code to EWRAM before entering it, and neither the analysis's RAM-code prediction nor a dev-run capture lifts it ahead; `relift-gbarom` lists 73 unresolved transfers for it, among them the IWRAM routines' `BX` to a register at 0x030001DC and 0x03000204.
- Why: a program that runs its code from EWRAM cannot run past its start.
- Where: `guests/gba/analyze` (RAM-code prediction); a build-time boot trace with EWRAM as a watched range is the other route (the GameCube lane's `core/analyze` trace, branch gc-wii).
- Verify: `doom.gba` runs past frame 4 headless with `misses 0` (`--stats`).

#### The sound unit (large)

- Missing: the GBA machine has no sound unit. `runtime/guests/gba/fifo.c` models the two Direct Sound FIFOs only as far as they time the sound DMA; the bytes are never played, the four PSG channels are register storage, and `runtime/guests/gba/run/gbamain.c` has no audio output or `--wav`.
- Why: a GBA program is silent. Sound is the largest missing piece of the machine.
- Where: `runtime/guests/gba/io.c` (the `apu` slot, `RL_GBA_SLOT_APU`), `fifo.c`, `runtime/guests/gba/run/gbamain.c`; model it on the NDS sound unit (`runtime/guests/nds/sound.c`) and the Master System PSG (`runtime/guests/sms/psg.c`).
- Read first: GBATEK sound sections; ares (ISC) for ported behavior with its notice per file.
- Verify: the NanoBoyAdvance oracle already reports audio hashes (`relift-check --oracle nba rom`); compare sample for sample on public test ROMs, as the PSG is compared with ares (`check/oracle/ares/psg-compare.py`).

#### Cartridge GPIO: clock, solar sensor, gyroscope, tilt, rumble (medium)

- Missing: no handling of the cartridge GPIO port was found in `runtime/guests/gba` or `guests/gba/formats` (a name search for GPIO and RTC).
- Why: games with a real-time clock or a sensor read garbage or stop.
- Where: `runtime/guests/gba/mem.c`, `cart` handling in `runtime/guests/gba`, `guests/gba/formats`.
- Read first: GBATEK "GBA Cartridge GPIO Port"; the input model needs a sensor port for tilt and gyro.
- Verify: a synthetic ROM driving the port; the oracle's RTC behavior through `relift-check --oracle nba`.

#### Serial and link cable (medium)

- Missing: the serial slot is a register file with masks (`runtime/guests/gba/io.c`, `serial_set`): no transfer happens, no interrupt fires.
- Why: link features, multiboot from another unit, and wireless adapters cannot work.
- Read first: GBATEK serial communication sections; decide the transport with the maintainer.
- Verify: two headless programs exchanging data; the oracle's serial behavior.

#### Sound-driver BIOS calls and the remaining SWIs (small each)

- Missing: the high-level BIOS (`runtime/guests/gba/bios/swi.c`) handles SWIs 0x00 to 0x19, 0x1F and 0x25 to 0x27. The sound driver calls (0x1A to 0x1E) and the numbers in between and after are not implemented: `rl_report_unknown` notes the call and does nothing (`runtime/guests/gba/run/cpu.c`).
- Why: a game that uses the BIOS sound driver loses its sound or misbehaves.
- Read first: GBATEK BIOS function pages only. The BIOS is high-level by design: never read, disassemble or translate a console BIOS dump; effects at call entry and exit (registers, memory written, cycles, IRQ timing) come from public documents and console timing records.
- Verify: hand-built inputs per call in `runtime/guests/gba/tests`, as the other SWIs have.

#### Missed code: hot-load and discovery recall (medium)

- Missing: missed code stops the program with a report; hot-loading is not available for this guest (`guests/gba/README.md`). Discovery recall on public test ROMs and homebrew is not measured in CI.
- Why: every miss is a stop. A measured recall number keeps regressions out.
- Where: `guests/gba/analyze`, `cpus/arm32/analyze`, `relift/src/gba.rs`, `relift/src/dev.rs`.
- Verify: executed-instruction traces from an oracle compared with discovery's list in `check/` only; zero false code (no static instruction overlapping an executed one at another offset).

#### Timing accuracy (medium to large, open ended)

- Missing: the BIOS call costs are approximate, fitted to console records; bus timing is replayed against 365 console records and the NanoBoyAdvance oracle, but PPU memory-access stalls and the prefetch buffer are modeled to that oracle's level.
- Where: `runtime/guests/gba/contend.c`, `dma.c`, `ppu/`, `bios/`; checks in `runtime/guests/gba/tests`.
- Read first: GBATEK timing sections; hardware test ROMs (a public timing suite) with console results where they exist.
- Verify: new console timing records or public timing ROMs as test vectors.

### Nintendo 64

Gaps outside the coordinate-first RSP timing work.

#### Controllers 2 to 4 and accessories (medium)

- Missing: only port `p1` exists (`core/input/src/native.rs`). The Controller Pak is absent (the pad answers pak commands as a console with none, `runtime/guests/n64/pad.c`), and so are the Rumble Pak, Transfer Pak, mouse, keyboard and VRU.
- Why: multiplayer games and games that save to a pak cannot be played.
- Where: `runtime/guests/n64/pif.c`, `pad.c`, `save.c`; `core/input/src/native.rs`; the generated `runtime/guests/n64/ports_gen.c`.
- Read first: n64brew's joybus and PIF pages, libdragon's controller code (public domain) for protocol behavior.
- Verify: `runtime/guests/n64/tests/test_si.c` additions; a public joybus test ROM.
- **Good first issue:** controllers 2 to 4 as ports with the same standard pad (small).

#### Boot variants and checksums (small)

- Missing: the checksum check is computed only for four boot variants (6101, 6102, 6103, 6106); the others report `not checked`, and a boot code whose hash is unknown boots through the high-level path (`guests/n64/README.md`).
- Where: `guests/n64/formats/src/cic.rs`, `runtime/guests/n64/machine.c` (`rl_n64_boot`).
- Read first: n64brew's CIC and boot pages.
- Verify: synthetic headers in `guests/n64/formats` tests; the PIF boot state per variant in `runtime/guests/n64/tests`.
- **Good first issue.**

#### RDP exactness and timing (large; coordinate)

- Missing: the RDP runs on parallel-rdp (`runtime/guests/n64/rdp/prdp.cpp`) at the picture level; the command timing that decides when DP interrupts and the full sync land is an open design question.
- Why: control flow of games that wait on the RDP depends on it.
- Where: `runtime/guests/n64/rdp`, `runtime/guests/n64/sp.c`.
- Verify: the ares software RDP as oracle (`check/oracle/ares`), RDRAM hashes at fixed frames under scripted input.

#### 64DD and other peripherals (large)

- Missing: nothing under `runtime/guests/n64` or `guests/n64` handles the 64DD.
- Where: new files in `runtime/guests/n64`, `guests/n64/formats`.
- Read first: n64brew's 64DD pages; this needs a new cartridge format reader.
- Verify: synthetic disk images in format tests.

#### TLB-mapped code discovery (small, check first)

- Missing: not checked. The analyzer follows the boot code and the DMA fixed point; verify what it does with code that runs through TLB-mapped addresses, and add a synthetic ROM that does.
- Where: `guests/n64/analyze`, `runtime/cpus/mips` (the TLB).

### Nintendo DS

The discovery and 3D work is in the coordinate-first list; these are the rest.

#### Wi-Fi (large)

- Missing: only the power and wait-state registers exist (`runtime/guests/nds/sysreg.c`, `io.c`); the Wi-Fi unit has no registers or MMIO window, though `RL_NDS_IRQ_WIFI` exists in `nds.h`. The firmware image's Wi-Fi calibration block is generated (`firmware.c`).
- Why: games that probe the unit or use local multiplayer stop or misbehave.
- Where: `runtime/guests/nds/`, a new `wifi.c`; ARM7 MMIO map in `io.c`.
- Read first: GBATEK "DS Wireless Communications"; the network transport is a design decision for the maintainer.
- Verify: register behavior against public Wi-Fi test ROMs and GBATEK; an RF-less "no peers found" path first.

#### Microphone (small to medium, check first)

- Missing: a name search found no microphone input. The SPI bus has the power, firmware and touch controller devices (`runtime/guests/nds/spi.c`); check whether the touch controller's auxiliary and microphone channels return a plausible level, and add a host capture.
- Read first: GBATEK "DS Touch Screen Controller (TSC)" and microphone pages.
- Verify: a synthetic ROM that samples the channel; the host side through the SDL audio input.

#### DSi mode (large)

- Missing: relift imports and runs DS cartridges only; a name search found no DSi mode (new CPU features, memory, SD card, camera, 3DS-style SoC registers).
- Where: `guests/nds/formats` (header fields), `runtime/guests/nds`, `guests/nds/guest`.
- Read first: GBATEK DSi sections; this is a large plan, discuss scope in an issue.

#### Backup chip coverage (small, check first)

- Missing: `runtime/guests/nds/backup.c` models EEPROM, FRAM and FLASH by command behavior and the `save.type` setting. Check the chip list in GBATEK against it (Flash sizes, infrared cartridges with their own backup commands, NAND-style backup in the few cartridges that use it).
- Verify: command-level tests in `runtime/guests/nds/tests`, and the DS end-to-end tests in `relift/tests/e2e_nds.rs`.
- **Good first issue** (a table audit with tests).

#### Cartridge slot accessories (small to medium)

- Missing: the GBA slot is open bus (`runtime/guests/nds/mem.c`); no rumble pak, RAM expansion or other slot-2 devices.
- Read first: GBATEK "DS Cartridge Slot 2"; useful for games that detect the slot.

#### Public test ROM coverage (medium)

- Missing: the only NDS test ROM in CI is the timing ROM built with devkitPro (`scripts/ci/nds-timing-sdk.sh`); there is no CPU, DMA, IPC or GPU public-ROM job.
- See "Test-ROM coverage" in section 5.

### Master System, Game Gear and SG-1000

#### Code discovery (large)

- Missing: there is no `guests/sms/analyze` crate. `relift build` takes its code from the executed-instruction trace of an oracle (`RELIFT_SMS_TRACE`) and fails without one, so no ROM builds on its own.
- Why: it blocks every user of this guest.
- Where: new `guests/sms/analyze`, modeled on `guests/gb/analyze` (banks, trampolines, tables) over the lifted Z80 IR; the consumer is `guests/sms/guest` (`code::Code` is the report's shape) and `relift/src/sms.rs`.
- Read first: SMS Power's mapper and memory control pages, the Z80 user manual for flow, `cpus/z80/README.md`.
- Verify: recall on public test ROMs and homebrew against oracle traces in `check/oracle/ares` (traces are only a check, never an input), 0 false code; then CI jobs like `z80-zexdoc`.
- Known hard cases: bank numbers read from RAM tables, computed jumps through index registers, byte-loop copies to RAM, return-address tricks.

#### RAM code whose opcode bytes change (medium)

- Missing: a program that rewrites opcode bytes in RAM while it runs stops with a report (`guests/sms/README.md`); operands read live are already supported.
- Where: `guests/sms/guest`, `runtime/guests/sms/run`, `core/emit` entry checks, the variants approach used by the GBA guest (`rl_gba_cpu_variant`).
- Verify: a synthetic ROM that patches an opcode in RAM, against the oracle's trace.

#### More mappers, SC-3000 and peripherals (medium)

- Missing: the mappers are Sega, Codemasters and Korean (`guests/sms/formats`); `import` takes `.sms`, `.gg` and `.sg` only. There is no SC-3000 keyboard, light phaser, paddle or sports pad (`core/input/src/native.rs` declares one pad).
- Read first: SMS Power's hardware pages.
- Verify: synthetic ROMs for each mapper and port; public peripheral test ROMs.

### Linux x86 and x86-64 guests

The Linux guests for IA-32 and x86-64 programs (`guests/linux`, `runtime/guests/linux`, with the CPU in `cpus/x86`) are in the coordinate-first list. An i386 program and an x86-64 program run end to end through the same layer as arm64 programs (the architecture files are `arch_i386.c`, `arch_x64.c` and `arch_arm64.c`). The i386 corpus runs in CI in 24 parts (`scripts/ci/tests-i386-corpus.sh`); `fork`, `vfork`, `waitpid` and `socketcall` of an i386 program are translated (`arch_i386.c`, tests in `runtime/guests/linux/tests/i386/test_i386.c`).

#### x86-64 `cxx_exceptions` stops in auto mode (small to medium, check first)

- Missing: `cxx_exceptions.static` built for x86-64 stops with `missed code: no function at guest 0x1029937` in the auto mode and prints the recorded output in the cold mode (`RELIFT_CHECK_MODES=cold`); checked by running `guests/linux/guest/corpus/check.sh` with `TARGET=x86_64-linux-musl` on the gate branch's tip. The i386 build of the same program is known to stop the same way, because its jump table is bounded by a loop counter and not a compare, so the analysis finds no bound (`scripts/ci/tests-i386-corpus.sh` keeps C++ programs out of the hosted auto job for this); the x86-64 cause was not chased.
- Why: a C++ program that throws is a stop unless it is built in the cold mode, which lifts more code and takes longer.
- Where: `guests/linux/guest/corpus/cxx_exceptions`, the jump-table and discovery code in `core/analyze` and `guests/linux/guest/src/lift.rs`.
- Verify: `TARGET=x86_64-linux-musl RELIFT_CHECK_MODES=auto sh guests/linux/guest/corpus/check.sh <out> <work> cxx_exceptions.static`.

#### The x86-64 corpus has no CI job (small)

- Missing: `scripts/ci/all.sh` lists 24 `tests-i386-corpus-*` jobs and no x86-64 one (a name search of `scripts/ci` and `.github/workflows` for `x86_64-linux-musl` finds only `record_x64.sh` and the corpus README). The x86-64 programs have expected outputs (`expected.x86_64.*`, 28 of the 42 corpus programs) and a layer test (`runtime/guests/linux/tests/x64/test_x64.c`) that CI runs through the runtime tests.
- Why: a regression in the x86-64 lifter or layer shows only when someone runs the corpus by hand. `go_panics.static` passed in the auto, trampoline and cold modes when checked on the gate tip; the rest of the x86-64 corpus was not rerun for this page. The i386 job in the hosted CI also runs only the static non-C++ programs in auto mode; static-PIE and C++ programs run only in the local `i386-corpus-cold` job (`tests-i386-corpus.sh`).
- Where: `scripts/ci/tests-i386-corpus.sh` (the model), `scripts/ci/all.sh`, `.github/workflows/ci.yaml`.
- Verify: parts that each finish in under 15 minutes; a planted wrong expected output fails one.
- **Good first issue** for the job once the x86-64 programs pass in auto mode.

#### Corpus programs with no x86 expected output (small each)

- Missing: by the expected-output files, `processes` and `sockets` have no x86-64 expected output (they have i386 ones, and the x86-64 layer has fork-style clone and its tests), and the five dynamic-only programs (`cxx_throw_lib`, `dlopen_lib`, `iconv_plugins`, `nss_files`, `shared_lib`) have none for either architecture; they need an x86 sysroot (`guests/linux/guest/corpus/README.md`). `coroutines` and `sig_async` are marked `aarch64_only` (they use arm64 registers) and would need x86 versions to cover the same ground.
- Where: `guests/linux/guest/corpus`, `record_x64.sh`, `record_i386.sh`, `verify_dyn.sh`.
- Verify: a recorded native run for each, then `check.sh` in all modes.

#### x87 results that differ by host CPU (medium)

- Missing: the x87 transcendental instructions run on the host's own x87 unit (`runtime/cpus/x86/fp.c` and the layer in `runtime/cpus/x86`), whose results differ between Intel and AMD, so a lifted program shows the host vendor's results, not the recorded CPU's; the known answers for them are kept for Intel (`cpus/x86/tests/kat-fp-intel/x87-trans.txt`) and for the profile's AMD CPU. FSIN, FCOS, FSINCOS and FPTAN run as one host instruction each (`cpus/x86/gen/relift.sail`, `runtime/cpus/x86/fp.c`), with C1 and the flags from it. On hosts that are not x86 the layer computes them in binary128 software (`runtime/cpus/x86/fp.c`), checked only against the host vendor's set.
- Why: a program that prints or compares transcendental results can differ from the CPU it was recorded on in the last bit. Exact behavior is the project's rule.
- Where: `runtime/cpus/x86`, `cpus/x86/gen/relift.sail`, `relift/tests/emit_x86_fp.rs`.
- Verify: the known-answer vectors from each vendor in `relift/tests/emit_x86_fp.rs`, on x86 hosts of each vendor and on arm64.

#### GDB server for x86 and x86-64 programs (small)

- Missing: `lx_arch_gdb` returns NULL in `arch_i386.c` and `arch_x64.c` ("no GDB register set"), so the debug server stays off for these programs; arm64 programs have it (`arch_arm64.c`).
- Where: `runtime/guests/linux/arch_x64.c`, `arch_i386.c`, `runtime/core/gdbstub.c`; `scripts/ci/gdb-linux.sh` is the arm64 check.
- Verify: `scripts/ci/gdb-linux.sh` with an x86-64 program.

#### Neverball: 64-bit GL games fail at the final link (small, fix on a branch, untested)

- On branch `lane/linux-game-2` (not on main): Neverball, the open-source tilt-and-roll 3D game, lifted as an x86-64 Linux binary with libGL forwarded, compiles every object (3,488 C files, 5.9 GB of C, relift's peak 31.2 GB RSS) and fails only at the final link on undefined `tg64_present*`: the commit that added `runtime/gpuapi/lp64/present.c` never added it to the files the 64-bit thunks link, so every x86-64 or arm64 game that wraps libGL fails there. The fix, 8dbe2eb49 with the test `a_64_bit_guest_links_every_support_file_of_the_lp64_thunks`, is on that branch and has not been run yet (an earlier "tests pass" ran 0 tests, `--bin` instead of `--lib`).
- Before the GL wrap the closure was 271 MB of guest code with Mesa, and relift was killed for memory at 48.5 GB.
- Verify: the lp64 test run and passing, then Neverball built and run headless to its title screen.

#### errno after a call into a wrapped library (small, owned by lane linux-game-2)

- Missing: a wrapped library (`runtime/guests/linux/thunks`: zlib, SDL2, GL) runs host code that sets the host's `errno`, and no thunk copies it into the guest libc's `errno`, so a guest that reads `errno` after a wrapped call (zlib's `gzerror`, SDL errors that report `strerror(errno)`) sees its own stale value. Syscalls are not affected: the runtime returns `-errno` in the guest's register and the guest's own lifted wrapper sets its `errno`, and the runtime's host calls (`mmap`, `futex`) only touch the host's `errno`. Found by reading the code (no thunk mentions `errno`); no failing program yet.
- Where: `runtime/guests/linux/thunks/tg.c`, `tg.h` and the generated thunks; the guest's `__errno_location` through the thunks' guest calls (lane linux-game-2's d5f0a252c).
- Verify: a corpus program that makes a wrapped call fail (gzopen of a missing file, then `errno`), output equal to the native run.
#### ALSA and netlink for big-endian guests (small to medium)
- Missing: the byte-order layer (`runtime/guests/linux/gorder.c`) converts every structure the system calls copy, except two that carry host-order data with no field layout: ALSA ioctls (`runtime/guests/linux/alsa.c`, whose request tables are i386's and whose fields are copied in host order) and netlink sockets (`net.c`; messages and their attributes are host-order words). A big-endian guest (PowerPC, later other big-endian guests) gets ENOTTY for an ALSA request (`ioctl` type `A` or `U`) and EAFNOSUPPORT for `socket(AF_NETLINK)`, each with a warning in the log naming the call.
- Why: a PowerPC program that plays sound through ALSA or lists interfaces through netlink fails at that call.
- Where: `runtime/guests/linux/alsa.c` (field tables need widths), `net.c` and `hostnet_posix.c` (netlink headers and route attributes).
- Verify: the ALSA tests in `tests/i386/test_i386.c` and the netlink test in `tests/test_linux.c`, run with `lx_guest_big` set, matching the little-endian results byte for byte after the swap.

#### Running a real game (large, open ended)

- Missing: every x86 and x86-64 test on main is a program built from the repository's own sources (`guests/linux/guest/corpus`) or the wrapped-library thunk tests (`guests/linux/thunkgen`, `runtime/guests/linux/thunks`: zlib, SDL2, OpenGL 1.x and 2.x, ALSA); no game is part of the tests, and the first one will show what the thunk sets and the system services lack.
- Why: the point of the guest is games; each real program finds gaps a corpus does not.
- Where: `guests/linux/thunkgen/libs/*.toml` (the libraries that are forwarded), `runtime/guests/linux`.
- Verify: a run of a program you own, with the stop reports as the list of work; add each fix with a corpus or layer test, never a per-game hack.

### Windows

The Windows guest (`guests/windows`, `runtime/guests/windows`, `relift/src/windows.rs`) is in the coordinate-first list. What it does today: `relift import` takes an x86-64 PE program (its `.exe` and the DLLs it ships), lifts only those images, writes each back as a host PE of the same name, base and layout so the real loader resolves imports against the real system DLLs, and `relift run` runs it natively on Windows or under Wine elsewhere. System calls go to the real system DLLs, guest functions the system takes as callbacks get reverse stubs (`runtime/guests/windows/callbacks.txt`, generated tables from the Win32 metadata in `gen/win32-callbacks.txt`), and C++ and SEH exceptions work. The corpus in `guests/windows/guest/corpus` (hello, files, floats, threads, callbacks, C++, SEH, a window with drawn pixels, a D3D11 triangle and a Vulkan triangle) matches native output under Wine and in a Windows 11 virtual machine, on more than one Direct3D 11 provider; CI runs it under Wine in two parts (`scripts/ci/windows-corpus.sh`).

#### Unity's Mono lifted (medium, on branch `windows-m4`, not on main)

- State on branch `windows-m4` (rebased on main 4f826d920): Unity's `mono-2.0-bdwgc.dll` lifts to a 107.6 MB image (1.24M instructions, 1.06 lifted copies per guest instruction, 3 m 32 s and 2.9 GB peak memory). Before the x86 gate's return-address fix it was 2.39 GB at 19.95 copies per instruction, which found two bugs fixed on the branch: a link command over the kernel's 128 KiB argument limit (every guest now links through a response file, `core/build`) and a section Wine loaded with its tail zero (the writer splits sections over 1 GiB). Native Mono under Wine 11.19 prints the same checksum as Linux mono. The lifted embedder starts Mono and prints its offset table, then stopped on `ret 0` (C2), which the branch now generates from the Sail model in both modes.
- Missing: a full run of the lifted embedder with its checksum; guest faults delivered from lifted code (Mono's null references), designed in `.work/design/precise-faults.md`; run-time code from Mono's JIT (`.work/design/guest-jit.md`).
- Where: `relift/src/windows.rs`, `guests/windows/guest/src/image.rs`, `runtime/guests/windows`, the branch's notes.
- Verify: the lifted Mono DLL loaded by a test embedder under Wine and in the Windows VM, output equal to the native run.

#### Images over 2 GiB (limit, not a relift bug)

- Measured with a synthetic DLL (a small DLL plus one data section of a byte pattern, `spike/big` on branch `windows-m4`): Windows 11 24H2 (10.0.26100) loads a 1.5 GB image and refuses a 2.2 GB one (`LoadLibrary` error 193, ERROR_BAD_EXE_FORMAT). Wine 11.19 loads the 2.2 GB image but its bytes past 2 GiB of a section read wrong: Wine fills a section with one read, and Linux returns at most 0x7ffff000 bytes per read. A lifted image must stay under 2 GiB; at today's size per guest instruction UnityPlayer.dll (33.6 MB, about 4x Mono) would be about 0.5 GB.
- Where: `guests/windows/guest/src/image.rs` (sections over 1 GiB are split for Wine; the 2 GiB total is a Windows limit).
- Verify: the image writer refuses an image over 2 GiB with a message naming the module, instead of writing one Windows will not load.

#### A real D3D11 game (large)

- Missing: the D3D11 sample calls the system's d3d11 and dxgi directly; a game needs about 400 more COM methods, guest-implemented COM objects handed to the system (the vtable sits in non-executable guest pages, so the call faults into the safety net), flip-model swap chains, deferred contexts, XInput and audio libraries, and precompiled shader files. The milestone plan is `.work/design/windows-m4-plan.md`. Direct3D 12 types are not in the metadata the generator reads.
- Where: `guests/windows/thunkgen` (the winmd COM table), `runtime/guests/windows/calls.c`.
- Verify: a game you own that uses only D3D11, run with output compared to the native run on the same system library; zero calls through the safety net.

#### Windows hosts other than x86-64 (large)

- Missing: the build always targets `x86_64-windows-gnu` (`relift/src/windows.rs`) and `is_input` accepts only x86-64 PE files, so there is no Windows arm64 host build of a lifted PE, no 32-bit PE program, and no macOS, Linux or Android host without Wine. Calls from lifted code into system DLLs pass registers straight to the system function, which is exact only where the host ABI is the x86-64 Windows one.
- Where: `relift/src/windows.rs`, `guests/windows/guest/src`, `runtime/guests/windows/thunk_x64.S`.
- Read first: the plan's sections on the arm64 host and generated COM signatures (`.work/design/windows-m4-plan.md`).
- Verify: the corpus under a Windows arm64 runner.

#### `emit.fp-mxcsr-entry` on Windows (small, check first)

- Missing: the build refuses `emit.fp-mxcsr-entry` for a Windows host with a message that the runtime's exception handlers are not tested on the host's MXCSR (`fp_mxcsr_os_refusal` in `relift/src/build.rs`); the setting is off by default.
- Where: `relift/src/build.rs`, `runtime/core/crash_win.c`.
- Verify: a test program that sets the MXCSR before a faulting call, run on a Windows runner or under Wine, then lift the refusal.

---

## 2. CPU and GPU translators

### macOS guest

#### Restartable ranges are stored, not honored (medium, owed by signal delivery)

- Missing: `task_restartable_ranges_register` (task routine 8000, libobjc) is answered and its ranges kept, and `task_restartable_ranges_synchronize` (8001) answers KERN_SUCCESS with nothing reset (`runtime/guests/macos/mig.c`, `mac_rr_get`), but no thread is ever moved to a range's recovery address: the layer delivers no asynchronous signal and never interrupts a lifted thread, so nothing needs the restart yet.
- Why: xnu resets a thread interrupted inside a range to its recovery point (`osfmk/kern/restartable.c`); once signals or preemption can stop a guest thread mid-range, objc's caches can be torn.
- Where: whatever adds signal delivery or preemption to `runtime/guests/macos`; read the ranges with `mac_rr_get`.
- Verify: `macos_tests` `restartable_ranges_are_kept_and_read_back` stays green; add a test that a signal delivered inside a range resumes at `location + recovery_offs`.

#### Faults in an address table's guard slot are known only modulo 2^36 (small, owed by precise faults)

- Missing: in a space with an address table (`rl_vm_slots_init`, the x86_64 Mac guest), every 64 GiB slot nothing is mapped in shares one guard slot. A wild access there faults, as it should. But the host address gives the guest address only modulo 2^36, so `rl_fault.guard_slot` is set and reports must say the address is partial.
- Why not decode it: the faulting host instruction holds the host address, and every unmapped slot shares one bias, so no host-side decoding can recover the slot.
- Where: the shared precise-fault replay (re-run from the last sync point in the interpreter, which computes the guest address exactly; designed by the windows-m4 lane). The guard-slot fault becomes one more user of it.
- Not affected: null and nearby pages, which sit in slot 0, and every slot that has a mapping. Their faults are exact.
- Verify: `core_tests` `an_address_table_space_maps_two_far_slots_and_faults_exactly_in_them` checks the guard fault reports modulo 2^36. With replay it should report the full address.

#### Fixed mappings above the arm64 Mac guest's 2^39 window (small until a program needs one)

- Missing: the arm64 Mac guest reserves 2^39 bytes (`MAC_RESERVE_BITS`, `runtime/guests/macos/mac_priv.h`); a fixed mapping above that (`mmap` with `MAP_FIXED`, `mach_vm_allocate` or `mach_vm_map` with a fixed address, as JITs and some engines do) succeeds on a Mac up to its user limit but cannot be placed by relift.
- What relift does: `mac_beyond_window` refuses it with the error the call gives for an address it cannot use (ENOMEM for `mmap`, KERN_NO_SPACE for the Mach calls) and names it once in the unknown-call report; it is never mapped at another address.
- Fix when a real program needs it: the shared address table (a per-guest build-time choice, built for the x86_64 Mac guest, whose shared cache and commpage sit at 0x7ff8... and 0x7fffffe00000), which gives guests 47-bit addresses on hosts that cannot reserve them.
- Verify: `macos_tests` `fixed_mappings_above_the_window_are_refused_not_moved` stays green; with the table, it maps and reads back at 2^40.

#### The guest's file namespace is the host's (medium, owed by a shared design for all guests)

- Missing: a macOS program opens any host path (`runtime/guests/macos/bsd.c`, `do_open` and `mac_host_path`: only the shared cache's Preboot path is redirected). The Linux and Windows guests do the same. Which files a program may see needs one design shared by every guest, not a macOS-only filter.
- Disagreement until then: `getfsstat64` and `getattrlist` (`runtime/guests/macos/fs.c`) describe relift's view, the host's mounts plus the cache's Preboot volume, while `open()` can still reach any host path. A program that compares the two (a path's volume against the mount list) can see them disagree.
- Where: the shared guest file-namespace design; then `mac_host_path`, `do_open`, `do_stat` and `volumes()` in `fs.c` follow it.
- Verify: a macOS test that a path outside the namespace fails to open with ENOENT and that `getfsstat64` lists only the namespace's volumes.

### A64: forms outside the generated set (small to medium)

- Missing: `cpus/arm64/gen/forms.txt` lists 1,518 encodings; FMULX and FRECPX are absent. A form joins the list only after `relift-check forms` passes it and its mutation control on an oracle that implements the feature. Other forms of the Armv8.0 profile may be missing; compare the decoder's encoding names with the list.
- Why: an encoding with no template lifts through the hand-written lifter or stops.
- Where: `cpus/arm64/gen`, `cpus/arm64/src/lift`, `check/`.
- Read first: Arm's AARCHMRS and sail-arm (the generator inputs), `cpus/arm64/gen/README.md`.
- Verify: `scripts/ci/all.sh generated`; `relift-check forms <name>` with `--mutate` against QEMU or Unicorn.

### x86 and x86-64: encodings without a template (medium)

- Missing: `cpus/x86/gen/missing.txt` (32-bit mode, 122 opcodes) and `missing64.txt` (64-bit mode, 117) list the opcodes the generator cannot make a template for, and the lifter stops with `NoTemplate` naming the map and opcode (`cpus/x86/src/lift/mod.rs`). Of these, the string instructions (`A4` to `AF`) are lifted by the frontend (`cpus/x86/src/frontend.rs`), `RDTSC` and `CPUID` are intrinsics, and five forms are written by hand (`cpus/x86/src/lift/hand.rs`: RET imm16, PUSHA, POPA, XLAT, LES and LDS). What stays open by the lists: the AES instructions (`0F 38 DC` to `DF`, `0F 3A DF`, and the VEX forms), `PCLMULQDQ` (`0F 3A 44`), the GFNI instructions (`0F 3A CF`, VEX `0F 38 CF`, `0F 3A CE` and `CF`), the fused multiply-add family (VEX `0F 38 96` to `BF`), the AVX2 gathers (VEX `0F 38 90` to `93`), the string-compare forms (`0F 3A 60` to `63`), the port I/O instructions (`6C` to `6F`, `E4` to `EF`), the system instructions (`0F 00`, `0F 01`, MSR and control-register moves) and `RCPPS` and `RSQRTPS` (`0F 52`, `0F 53`). A name search of the generated dispatch table (`cpus/x86/src/lift/generated/mod.rs`) found no entry for `0F 3A 44`, `0F 3A DF`, `0F 38 DC` to `DF` or `0F 3A CF`; the other entries rest on the lists. The lists are not regenerated by this check, so re-run `regen.sh` before you start.
- Why: a program that uses AES-NI, carry-less multiply or FMA (compilers emit them when built for a newer CPU, and glibc and Go pick them at run time by CPUID) stops at the first one. The CPU profile reports AES-NI, PCLMULQDQ, GFNI and FMA as present (`has_aesni`, `has_pclmulqdq`, `has_gfni`, `has_fma` in `cpus/x86/src/profile.rs`, the table the runtime's CPUID answer is built from), so a program that checks CPUID takes those paths. Either add the instructions or stop reporting the features; the second is a cheap first step.
- Where: `cpus/x86/gen` (the Sail overlay `relift.sail`, `src/cut.rs`), `cpus/x86/src/lift/hand.rs` for the forms the model cannot express, `cpus/x86/templates`.
- Read first: `cpus/x86/gen/README.md`; the known-answer runners in `cpus/x86/gen/kat` (a new form needs vectors from the native CPU).
- Verify: `scripts/ci/tests-x86.sh`; known answers for each new form in both modes (`cpus/x86/tests/kat*`), run as emitted C in `relift/tests/emit_x86*.rs`.
- Size note: AES and GFNI unroll to tens of thousands of lines in the model (`missing.txt` says so), so they want a runtime intrinsic (as the FP externs are) and not a template.

### PowerPC 750: the data cache is not modelled (medium)

- Missing: `cpus/ppc/sail/system.sail` makes `dcbi`, `dcbf` and `dcbst` touch no memory (inferred: no data cache is modelled, the same choice the reference interpreter makes by default). On a GameCube or Wii, `dcbi` drops a modified line, so a program that stores and then invalidates the line reads the old memory back; relift reads the store. Devices that DMA from memory the CPU has not flushed likewise see data the hardware would not have yet.
- Why: a program that relies on the dropped store (or on stale DMA reads) behaves differently. None is known; the reference interpreter's default has the same gap.
- Where: `cpus/ppc/sail/system.sail`, `runtime/guests/gc` (where a cache model would live, beside the locked cache).
- Read first: the IBM PowerPC 750CL User's Manual, chapter 3 (the L1 data cache) and the `dcbi` page; Dolphin's optional data cache emulation (facts only).
- Verify: a test DOL that stores, runs `dcbi` on the line and reads it back, run on a console and on relift.

### GameCube: code written at run time beyond the boot trace (medium)

- Missing: GameCube code written at run time is lifted ahead only when the build's boot trace finds it (`guests/gc/guest/src/trace.rs`): the start-up runs with fixed answers (hardware registers other than the EXI channels read 0 and ignore writes, a time base that advances 1000 ticks per read, no input, no interrupts) until the first instruction that sets MSR[EE]. A program whose start-up depends on device answers relift does not give (it waits for a register to change, or branches on a value read) fails the trace, and so does code written after that point.
- Why: such code falls back to the dev-run capture (docs/abi.md section 6.1): it stops as missed code with a report, and a dev build captures the bytes for the next build. Nintendo SDK games are untested; libogc 3.x's start-up needs no answer (it only writes four registers before `KIrqInit`).
- Where: `guests/gc/guest/src/trace.rs`, `core/analyze/src/trace.rs`, `runtime/guests/gc/run/run.c` (`rl_gc_code_init`).
- Verify: `cargo test -p relift-gc --test trace`; a DOL whose start-up polls a device register before enabling interrupts gets a fixed answer from that device and a test.

### GameCube: the DSP and the devices behind stored registers (large)

- Missing: the DSP is modelled only by its boot ROM's observable effect (the ROM is console firmware, high-level only): after a reset the mailbox shows the boot mail 0x8071FEED (the SDK's own check in `__DSP_boot_task`) 4050 time base ticks later (inferred: no public measurement of the ROM's start-up time). Game microcode upload and DSP execution (lifted microcode, HLE per microcode hash only as a speed path) are not built. VI, MI, DSP, DI, SI and AI registers are stored and read back unchanged; DICFG reads 0 (inferred: YAGCD documents only that bit 0 is used).
- Why: a program that uploads a microcode and waits for its mail, or polls a device register for a change, hangs; libogc's start-up and `printf` do not.
- Where: `guests/gc/guest/src/bus.rs` (the interpreter's bus), `runtime/guests/gc` (the runtime's machine).
- Verify: `cargo test -p relift-gc` (`the_dsp_boot_mail_arrives_after_its_delay`, the hello against Dolphin); for the DSP piece, a test DOL that uploads a microcode and checks its mails against a console record.

### GameCube: EFB copies do not write main memory (medium, next on branch `gc-wii`)

- Missing: an EFB copy to a texture (BP 0x52 bit 14 clear) only clears the EFB, and a copy to the XFB is kept as the frame without the YUV 4:2:2 bytes reaching main memory (`runtime/guests/gc/gxvk.c` `rl_gxvk_copy`). On the console the copy writes the converted texels into RAM in the copy's texture format (box filter, gamma, clamps, intensity, the depth formats, y-scale for the XFB), so a later draw sampling them, or the CPU reading them, sees the copy. relift sees the bytes that were there before.
- Why: render-to-texture effects (shadows, reflections, blur, menus drawn into a texture) show stale or zero texels; a program that reads its XFB back (screenshots, some fades) reads old memory.
- Where: `gpus/flipper` (the copy's registers and the encoders, from Dolphin's software renderer as the oracle: `VideoBackends/Software/EfbCopy.cpp`, `TextureEncoder.cpp`, `SWEfbInterface.cpp` CopyToXFB), `runtime/guests/gc/gxvk.c` (the readback), and the write stamps (`rl_wstamp_wrote`, so the front end re-reads a texture a copy rewrote).
- Verify: a test that copies the EFB to RAM in each format, reads the bytes back as the CPU and draws a quad sampling the copy, against the software renderer's bytes; the sweep with copy-to-texture cells.

### Sync points per straight-line run on hardware guests (measured; not worth it now)

- Missing: the frontends of the hardware guests end each lifted instruction in `Op::Sync`, so every instruction keeps a budget check (`budget -= n; if (budget <= 0) goto rl_syncN;`). Since the sync slow paths are shared per function (`core/emit/src/state.rs`, `Plan::shared_sync`) the check is all that is left inline; the stores, `rl_sync` and the reloads are out of line once per function.
- Measured (2026-12-06): a build with checks only where a straight-line run ends, the most a per-run check could save (inexact, a measurement only), against per-instruction checks with shared slow paths. GBA, Harry Potter and the Prisoner of Azkaban, 3600 frames: instructions -0.14%, cycles -0.75% and -1.2% (two runs). N64, Pokemon Snap, 900 frames: instructions -9%, cycles -0.5% and +1.1% (the clean runs; a third run of the baseline was an outlier with identical guest counters and 50% more cycles). Under the 3% bar on both, so the per-run fast path (a run-level budget check with a fast copy and a per-instruction slow copy) was not built: it would double the code of each run for at most about 1% of cycles. GBA runs are short (median 4 instructions, p90 10).
- Where: `core/emit/src/func.rs` (`block`, the sync point), the frontends above.
- Verify: rerun the ceiling measurement (`perf stat -e instructions:u,cycles:u` on a 3600-frame GBA run and a 900-frame N64 run, checks only at run ends) after any change that makes the inline check costlier.

### SM53: Maxwell lowering coverage (large; coordinate)

- Missing: most Maxwell forms in `gpus/sm53/LOWERING.md` still stop with "no semantic check yet"; the table is the current count.
- Why: Switch 1 shaders stop at the first unlowered form.
- Where: `gpus/sm53/src/lower`; the table test `RELIFT_BLESS=1 cargo test -p relift-gpu-sm53 --test lowering`.
- Verify: each form needs evidence of identical behavior on both GPUs, as the table's reasons describe.

### SM86 translator (large; coordinate)

- Missing: what the translator cannot reproduce on a host is rejected or listed in `HostReport::inexact` (`gpus/nv/README.md`); check the open cases there before you start.
- Verify: `kat/` known-answer programs on a real GPU and on lavapipe (`scripts/ci/mesh-kat.sh`), `spirv-val`.

### Shader scan: more containers (medium)

- Missing: `relift-shaders scan` knows a fixed set of containers (`guests/switch/shaders/src/scan.rs`). A game with another container reports no shaders.
- Where: `guests/switch/shaders/src`.
- Verify: synthetic containers built in the tests; no game data.

### Vulkan forwarding gaps (medium)

- Missing: `runtime/gpuapi/vk/README.md` ("Not done yet") lists commands taking file descriptors or platform handles, image-backed host-visible memory on the import path and guest callbacks from driver threads. Its statement that `relift build` does not compile this folder is out of date (see the docs entry).
- Where: `runtime/gpuapi/vk`, generated types by `relift-vkgen`.
- Verify: `switch_vk_tests` on lavapipe and a real driver.

---

### Linux 64-bit EGL forwarding: descriptor-taking extensions untested (small)

- Missing: the x86-64 and AArch64 EGL thunks forward every EGL_KHR and EGL_EXT command, and `gl64_check` exercises device enumeration, the EXT platform display and KHR_debug on Mesa llvmpipe. The hand-written descriptor conversions are not run by any test: `eglCreateImage(KHR)` with an `EGL_EXT_image_dma_buf_import` attribute list (each `EGL_DMA_BUF_PLANE*_FD_EXT` turned from a guest to a host descriptor), `eglCreateStreamFromFileDescriptorKHR` and `eglGetStreamFileDescriptorKHR`. `eglLockSurfaceKHR` stops by name (its bitmap is host memory).
- Where: `runtime/gpuapi/lp64/egl_hand.c` (`tg64_egl_attrs_fd`, the stream thunks).
- Verify: a `gl64_check` mode that exports a texture as a dma-buf (`EGL_MESA_image_dma_buf_export`), hands its descriptor to the guest through `tg64_guest_fd` and imports it back through `eglCreateImageKHR`, matching the pixels; on a driver with dma-buf import.

## 3. Runtime and hosts

### Switch NVN: a target-less draw that something observes (small, needs a source)

- Missing: a draw with no color or depth target and no viewport set on its queue stops (`nvn_draw.c`, "a draw with no render target and no viewport that something observes") when its programs write memory, a counter query is open or transform feedback captures. Unobserved ones are skipped exactly (`nvn_draw_unobservable`); Pokémon Scarlet's boot only meets that case.
- Why: running it attachment-less needs the render area the console gives a fresh queue, and no source found names it: NVN's documentation is not public, Longshot, metrist38 and Ryujinx's HLE have no such default, and Eden's `Maxwell3D::InitializeRegisterDefaults` seeds depth ranges and viewport swizzles but not viewport extents. A guessed size would change counter results.
- Where: `runtime/guests/switch/nvn/nvn_draw.c` (`draw`), `nvn_vk.c` (`begin_rendering`).
- Read first: what `nvnQueueInitialize` writes to the 3D class on the console (the driver's queue init command stream), or a hardware trace of a fresh queue.
- Verify: a test that draws with no target and an occlusion query on a fresh queue and checks the samples and primitives counted against the console.

### Windows arm64: built, never run (medium)

- Missing: Windows arm64 programs for the Game Boy, GBA, N64 and Master System guests build in CI (`cross-*-windows-arm64`) but no job runs one.
- Where: `.github/workflows/cross.yaml`, `scripts/ci/gbcross.sh`, `runtime/core/fiber_aarch64.S` (Windows branch), `runtime/core/crash_win.c`.
- Read first: the Windows arm64 ABI notes on x18 and the TEB, GitHub's `windows-11-arm` runner.
- Verify: a CI job that runs the cross-built program and the portable runtime tests on an arm64 runner.

### Windows: Switch shared memory (large)

- Missing: `rl_vm_map_shm` returns -1 on Windows (`runtime/core/vm.c`), so a Switch program cannot map its shared memory objects.
- Why: the Switch guest cannot run on Windows.
- Where: `runtime/core/vm.c`, `runtime/guests/switch/kmem.c`.
- Read first: `VirtualAlloc2` placeholders and `MapViewOfFile3`; views are 64 KiB aligned, so the alias granule differs from the 4 KiB protection page (see `docs/abi.md` section 2).
- Verify: `switch_tests` shared-memory cases under wine and on a Windows runner.

### Windows: the runtime test suite (medium)

- Missing: `make portable` builds three of the test binaries for Windows; the rest of the suite uses POSIX (`fork`, `sys/wait.h`), and the runtime README says the rest of the core is not ported there yet. Verify the current state by building `make -C runtime test` for a Windows target.
- Where: `runtime/core/tests/runner.c`, `runtime/Makefile`.
- Verify: all layer test binaries pass under wine in the `cross` job.

### Windows: commit accounting (small, check first)

- Missing: not measured. `os_protect` in `runtime/core/vm.c` falls back to committing the whole range when a protect fails on reserved memory, so large guest heaps may count against the commit limit at once.
- Verify: a test that maps a 4 GiB region, touches one page and reads the process's committed size.

### macOS x86-64 (medium)

- Missing: Game Boy, GBA, N64 and Master System programs build in CI and a GBA program ran under Rosetta; Switch and DS programs on this target have not been tried, and no job runs any program.
- Where: `.github/workflows/cross.yaml` (`macos-x64`), `runtime/Makefile`.
- Verify: a CI job on an Intel runner (while one exists) or under Rosetta that runs the programs.

### Linux arm64 (small)

- Missing: relift builds for Linux arm64 in CI (`image-aarch64-unknown-linux-gnu`); no job builds the runtime or runs programs there.
- Verify: a CI job on an arm64 Linux runner running `make -C runtime test` and a built test program.
- **Good first issue.**

### Android: the on-screen controller for more guests (medium)

- Missing: on-screen layouts exist for the Switch, Game Boy and GBA (`runtime/guests/*/touchpad.c`); there are none for the N64, DS or Master System family, though their ports exist.
- Why: those apps need an external controller on a phone.
- Where: `runtime/core/touchpad*.c`, a new `touchpad.c` per guest, `docs/reference/input.md`.
- Read first: `docs/reference/input.md` (the on-screen controller section); the existing layouts as templates. Layouts are a design: propose a mockup in the issue.
- Verify: `runtime` tests for placement and touch rules; screenshots from a device.

### Variable refresh rate presentation (medium, owed)

- Missing: the presenters pace to a fixed 60 Hz vsync grid; no host asks for variable refresh (adaptive sync or each platform's equivalent).
- Where: `runtime/core/present*.c`, `runtime/host/window_sdl3.c`, the NVN present in `runtime/guests/switch/nvn`.
- Verify: a presented-frame timing log on a display that has the feature; the picture bit-identical.

### Android and iOS: packaging polish (medium)

- Missing: check the packaging guide against the build: Android and iOS apps of the DS and Master System guests, an exported `.ipa`, store-ready metadata and a release signing flow.
- Where: `relift/src/android.rs`, `relift/src/ios.rs`, `docs/guides/packaging.md`.
- Verify: `relift build --target android-arm64` and `ios-arm64` on a game you own; `apksigner verify`, `codesign --verify`.

### Android x86-64 and iOS simulator in CI (small)

- Missing: the cross matrix builds `android-arm64` and `ios-arm64` only, though `relift build` also takes `android-x64` and `ios-sim-arm64`.
- Where: `.github/workflows/cross.yaml`, `scripts/ci/gbcross.sh`, `runtime/tools/cross/gbcross.py`.
- Verify: the new matrix rows pass under 15 minutes.
- **Good first issue.**

### Cross builds for the Switch (small)

- Missing: the cross matrix covers `gb`, `gba`, `n64`, `nds` and `sms` on every host target; the Switch and Linux guests are not built for Windows, Android or iOS in CI (`runtime/tools/cross/gbcross.py` reads one game and one runtime `build.ninja`, while a Switch build links its own runtime library and a Linux build compiles each shared library in its own store entry).
- Where: `.github/workflows/cross.yaml`, `scripts/ci/all.sh`, `runtime/tools/cross/gbcross.py`.
- Verify: new `cross-nds-*` jobs; the release guard (`scripts/ci/release-guard.sh`) on each.

### Web: a WebAssembly host (large)

- Missing: `core/emit-wasm` exists with a differential test against the IR interpreter, but `relift` does not link it and no runtime or shell targets WebAssembly.
- Why: a browser build would need no install.
- Where: `core/emit-wasm`, `core/emit`, `docs/abi.md` section 15; a runtime for a 32-bit host.
- Read first: the ABI notes on single-memory modules; the WebAssembly proposals for stack switching (the DS needs two CPUs).
- Verify: the existing differential tests, then a Game Boy test ROM run in a browser or node.

---

## 4. Player features

### Anti-aliasing beyond FXAA and SMAA (medium)

- Missing: `picture.aa` offers off, FXAA and SMAA (`runtime/core/post.c`, `runtime/third_party`); there is no MSAA; a temporal choice is part of the upscaler work below. The Nintendo 64 picture options (`n64.picture.*`) use parallel-rdp's own upscale and supersample controls.
- Why: players of the Switch games that render through Vulkan have only the post filters.
- Where: `runtime/core/post.c`, `runtime/core/include/relift/post.h`, `runtime/gpuapi/vk`.
- Read first: how the picture pipeline runs on the host's compute queue; temporal anti-aliasing needs motion vectors and jitter that only some guests provide, so MSAA on the guest's own render passes may be the practical path. Every option stays off by default and says it changes the picture.
- Verify: golden images (`--shown-png`) with the option on and off, and bit-identical output with it off.

### Upscalers: temporal and vendor (medium, in progress)

- State: the upscaler stage (`runtime/core/upscale.c`, `picture.upscaler`) has relift's spatial choices (nearest, bilinear, sharp bilinear, Lanczos), AMD FSR 1, AMD FSR 2, the FSR 3.1 upscaler, relift's TAA and NVIDIA DLSS (loaded at run time from the user's copy of NVIDIA's library, never shipped), in the frame at the Switch 2 driver's DLSS calls; the window gets the spatial ones. The FSR 4 and XeSS choices load AMD's and Intel's libraries from beside the program in the same way (`runtime/core/upscale.c`, `RL_UPSCALE_FSR4`, `RL_UPSCALE_XESS`). Still missing: Arm ASR and MetalFX on Apple hosts (a name search of `runtime` found neither); the game's own translated DLSS is under Switch 2.
- Why: lower internal resolutions on weak hosts.
- Where: `runtime/core/upscale.c`, `runtime/core/include/relift/upscale.h`, `runtime/core/shaders`, `runtime/guests/switch/nvn/nvn_dlss.c`.
- Read first: AMD FSR 1 and 2 (MIT) for the existing ports; check the license of any other before you write code. The temporal ones need motion vectors, depth and jitter, which only a guest that passes them (Switch 2's DLSS call) provides.
- Verify: unit tests for the stage contract in `runtime/core/tests/test_post.c`; golden images; the pipeline never starts with every option off.

### Save states (large)

- Missing: nothing in `runtime` saves or loads machine state; only the checker uses the Game Boy device library's own state format (`check/src/gb/machine.rs`).
- Why: a common player feature, and useful for faster test setup.
- Where: the scheduler (`runtime/core/sched.c`, fibers), each CPU context, each guest machine.
- Read first: design first in an issue. Lifted code runs on host stacks, so a state can be taken only at a sync point or frame edge where no host frame holds guest state; the hardware-register guests (GB, GBA, SMS, N64, DS) are the realistic start.
- Verify: save, load and compare frame hashes with an uninterrupted run, for each guest.

### Input remapping UI (medium)

- Missing: bindings are settings (`bind.<port>.<control>`); the Android on-screen controller has a layout editor, but desktop has no in-game screen for remapping keys and pads (no rebind code in `runtime/core` or `runtime/host`).
- Where: `runtime/core/input.c`, `runtime/host/window_sdl3.c`, `core/input`, settings write-back in `runtime/core/settings.c`.
- Read first: `docs/reference/input.md`.
- Verify: a scripted capture test; the setting written back to the settings file as the touch pad's layout is.

### A launcher or frontend (large)

- Missing: relift builds game programs; there is no launcher in this repository. A built program describes itself (`--relift-info`, `relift info`: identity, settings schema, input ports, mods, save), which is the interface a launcher reads.
- Why: a library, per-game settings screens and a controller setup need one program for every guest.
- Where: `core/info`, `relift/src/info.rs`, `docs/reference/configuration.md`. Decide with the maintainer whether it lives in this repository (it then needs a charter row) or in its own.
- Verify: a launcher run against the self-descriptions of a synthetic program of each guest.

---

## 5. Tooling, CI and docs

### Test-ROM coverage per guest

#### Game Boy corpus growth (small)

- Missing: `runtime/guests/gb/devtests/ci_cases.toml` has 42 cases from public suites (one or a few per suite); the full corpus runs locally with `corpus.sh`.
- Where: `runtime/guests/gb/devtests`, `scripts/ci/gb-corpus.sh`.
- Verify: new cases pass under the 15-minute limit.
- **Good first issue.**

#### GBA public suites in CI (medium)

- Missing: no job runs a public GBA test suite through relift. The checks are synthetic ROMs and the oracle comparisons.
- Where: a new `scripts/ci/gba-corpus.sh` modeled on `gb-corpus.sh`; `relift/tests/e2e_gba.rs`.
- Read first: the licenses of the available suites (some are MIT, some copyleft); each ROM is fetched by hash.
- Verify: pass and fail protocol per ROM, and that each ROM failing is caught.

#### N64 public suites in CI (medium)

- Missing: public CPU, RSP, VI and RDP ROMs match the oracle in test runs, but no CI job runs them.
- Where: a new `scripts/ci/n64-corpus.sh`; `relift/tests/e2e_n64.rs` (synthetic only).
- Verify: RDRAM and picture hashes against the ares oracle's recorded values; licenses first.

#### Nintendo DS public suites in CI (medium)

- Missing: see the DS entry; only the timing ROM runs in CI.
- Where: a new `scripts/ci/nds-corpus.sh`.

#### Z80 and Master System ROMs (small)

- Missing: `z80-sst` and `z80-zexdoc` check the CPU; no public VDP or SMS test ROM job exists.
- Where: `scripts/ci/`, `relift/tests/e2e_sms.rs`, `relift/tests/e2e_sg.rs`.

### CI jobs

#### Compile the SDL3 audio host for Windows, macOS and Android (small)

- Missing: `runtime/host/audio_sdl3.c` is built only with `AUDIO=real` and no CI job compiles it for any target, so a Windows, Apple or Android break goes unnoticed.
- Where: `runtime/Makefile`, `runtime/tools/cross/gbcross.py`, `.github/workflows/cross.yaml`.
- Verify: a job that compiles it for each target; a deliberate error fails it.
- **Good first issue.**

#### shellcheck over `scripts/ci` (small)

- Missing: `scripts/ci/workflows.sh` runs actionlint with shellcheck turned off (`-shellcheck=`), and no job runs shellcheck on `scripts/ci/*.sh`.
- Where: `scripts/ci/workflows.sh`, `.github/workflows/ci.yaml`.
- Read first: pin a shellcheck release by version and SHA-256 in `scripts/ci/lib.sh`, as the other tools are; fix what it finds rather than suppressing.
- Verify: the job passes, and fails on a planted quoting error.
- **Good first issue.**

### Commands

#### `relift check` and `relift where` (small to medium)

- Missing: both parse and stop with "not implemented" (`relift/src/main.rs`; `docs/guides/usage.md` says so). `relift-check` is a separate program in `check/`.
- Where: `relift/src/cli.rs`, `relift/src/main.rs`; `check/README.md` for the checker.
- Verify: `relift/tests/cli.rs` cases. `where` maps a host address, a guest address and a symbol (see `relift/src/report.rs` and the runtime's guest-name mapping).

#### `relift coverage` and `relift diff` for every guest (medium)

- Missing: both are Switch-only; other guests use `relift-gbrom functions`, `relift-gbarom functions` and the N64 and DS tools.
- Where: `relift/src/coverage.rs`, `relift/src/switch/diff.rs`, each guest's `tools`.
- Verify: `relift/tests/coverage.rs` cases on synthetic ROMs.

### Documentation

#### Pages and stale statements (small each; good first issues)

- Missing: `guests/nds` has no README, and the site outline (`docs/nav.md`) omits the N64 and Master System guest pages, the DS, `cpus/z80`, `cpus/rsp` and the `check` guest tables. The README's tool list names only `relift-gbrom` and `relift-gbarom`, not `relift-n64rom`, `relift-ndsrom`, `relift-smsrom` or `relift-shaders`. `docs/guides/usage.md` and `docs/start/03-first-game.md` say `import` takes Switch dumps and `.gb`, `.gbc`, `.gba` ROMs only.
- Stale statements to fix: `guests/n64/README.md` opens by saying the RDP and audio are not there, while the same page and the runtime document both; `cpus/arm32/README.md` says no guest links the ARMv5TE profile, and the DS guest does; `runtime/gpuapi/vk/README.md` says `relift build` does not compile that folder or `runtime/host`, and `runtime/README.md` says it does; the `check/README.md` table lists four guests. `docs/reference/input.md` native ports table lists no N64 or Master System ports.
- Where: the files named; `docs/nav.md`.
- Verify: `scripts/ci/all.sh docs`. Facts that come from the code go through docgen markers.

---

## 6. New guests

A new guest is a new folder under `guests/`, a CPU description in `cpus/` when none exists, and runtime devices under `runtime/`. The Game Boy guest is the model for a small hardware-register guest: `cpus/sm83` (decoder, opcode table, lifter, `sail/sm83.sail` and a `gen` crate that generates the templates), `guests/gb/{formats,analyze,guest,tools}`, `runtime/cpus/sm83` and `runtime/guests/gb`, with the corpus job in `scripts/ci/gb-corpus.sh`. Each new guest needs charter rows (`relift/tests/workspace_charter.rs`), a registry entry in the `relift` crate, a README, and the zero-interpreted-instructions goal from the start. Open an issue with a plan before you write code; a new guest is several PRs.

Where no Sail model of a CPU exists, relift writes its own: `cpus/sm83/sail/sm83.sail` and `cpus/z80/sail/z80.sail` are our own, on the shared Sail frontend `core/sail`, while `cpus/mips` and `cpus/arm32` come from published models plus an overlay.

### WebAssembly (large, not started)

- Missing: relift lifts no WebAssembly module. This is the guest that runs `.wasm` programs, apart from the host entry in section 3 that would run relift's own output in a browser.
- Plan: a `guests/wasm` crate with a module reader and validation, lifting of the instruction set to relift's IR (structured control flow maps directly, linear memory is one region, imports are a host-call table), and a runtime layer with the WASI calls a program needs. Zero interpreted instructions as for every guest.
- Read first: the WebAssembly core specification and its test suite (Apache-2.0); `core/emit-wasm` for the opposite direction.
- Verify: the specification's tests run through a build, with output equal to a reference engine's.

### macOS (large, in progress on branch `mac-m1`, not on main)

- On branch `mac-m1` (tip 1f3c5a71e, 33 commits not on main): an arm64 hello lifts with dyld and 46 shared-cache images (about 3.09 million instructions) and starts; the branch's latest recorded run stops with a crash in libobjc's start-up (`libobjc.A.dylib+0x54d8`), before hello prints anything. The guest runs on the Mac's own layout: 47-bit addresses with the top byte ignored for data only (TBID), because an M2 probe showed instruction-key PACs use bits 63:47 and data-key PACs 54:47 (3b647fa7f); the A64 templates gained a `_va47d` layout set (45 templates, the 1522 earlier ones byte-identical), and data accesses strip the tag so the exclusive monitor sees one address (1f3c5a71e). Restartable ranges are kept and acknowledged but not honored: no thread is moved to its recovery point until signal delivery exists. The layout's form check catches 42 of 45 forms (XPACD, XPACI and XPACLRI are missed).
- Missing on main: everything below.
- Missing: relift lifts no Mach-O program. `core/objfile` has an ELF reader (`elf.rs`) and a PE reader (`pe.rs`) and no Mach-O reader (checked by listing the folder; the Mach-O code in `core/build` and `core/info` only picks the link flags and the section name for relift's own builds). There is no `guests/macos` folder.
- Why: a Mac guest would run x86-64 and arm64 Mac programs the way the Linux and Windows guests run theirs.
- Plan: a Mach-O reader in `core/objfile`, a guest that lifts the program's own images and calls the system's libraries (the Windows guest, `guests/windows`, is the closer model than Linux's replaced system calls), and the arm64 side on the existing A64 lifter and the x86-64 side on `cpus/x86`. Open an issue with the plan first.
- Read first: Apple's Mach-O reference; the module notes in `guests/windows/guest/src/lib.rs`.
- Verify: a corpus like `guests/linux/guest/corpus` run on a Mac, output equal to the native run.

### NES (large)

- Missing: everything. There is no 6502 anywhere in the tree.
- Plan: a 6502 CPU crate in `cpus/` (for example `cpus/m6502`) with its own Sail model and generator, without decimal mode as on the 2A03; `guests/nes/{formats,analyze,guest,tools}` with iNES and NES 2.0 import; `runtime/cpus/m6502` and `runtime/guests/nes` for the PPU, APU, controllers and mappers as catch-up devices on the scheduler.
- Read first: the nesdev wiki (CPU, PPU timing, APU, mapper pages), the 6502 and 2A03 behavior notes (unofficial opcodes are a decision point).
- Verify: SingleStepTests 6502-style known answers for the CPU (check its license), public nesdev test ROMs (blargg's suites and similar) through a `nes-corpus` job, frame hashes against an oracle in `check/`, and the standing zero-interpreted-instructions goal.

### Sega Genesis and Mega Drive (large)

- Missing: no 68000 and no guest. `cpus/z80` and `runtime/cpus/z80` already exist and cover the sound processor.
- Plan: a 68000 CPU crate (a published Sail model under a permissive license plus an overlay is the route others took), `guests/genesis`, and runtime devices for the VDP, YM2612, PSG, mappers and the two-CPU bus arbitration; the Z80 program is uploaded at run time, which is a discovery problem.
- Read first: Sega Retro and the plutiedev hardware pages, the 68000 programmer's manual, ares (ISC) as an oracle and a source for ported device behavior.
- Verify: 68000 known-answer sets (check licenses), public Genesis test ROMs, frame and audio hashes against ares.

### Sony PlayStation (large, in progress on branch `mips-ps`, not on main)

- Missing: the R3000A and GTE (from Sail), `runtime/cpus/r3000a`, the memory map, interrupt controller, timers, DMA and the GPU's command side exist (lane mips-ps); the CD-ROM, SPU, MDEC, pads, memory card, a GPU renderer and the high-level BIOS do not.
- Plan: `guests/ps1` with the GPU, SPU, CD-ROM, DMA and memory card as devices; the BIOS is high level.
- Not modeled yet (timing and bus behavior of the parts that exist):
  - instruction fetch timing (I-cache hits, misses and uncached fetches from RAM or the BIOS);
  - DRAM refresh (the fractions in the ps1-tests cpu/access-time log); load times are that log rounded (`inferred:` in `rl_ps1_access_cycles`);
  - the write queue: stores cost one cycle whatever their target, and its depth of four is not modeled;
  - delay register values other than the BIOS's (memory control 1F801008h to 1F801020h);
  - the CPU running on from cache, scratchpad, COP0 or the GTE during a DMA transfer (the CPU stalls for the whole transfer);
  - DMA chopping and channel priorities; GPU SyncMode 1 timing is fitted to the ps1-tests dma/chopping log (`inferred:` in `dma.c`), other channels' SyncMode 1 blocks use psx-spx's rates;
  - the CD-ROM DMA rate's DEV5 mapping (`inferred:` in `ps1_dma_cycles`);
  - GPU: drawing time is per drawn pixel from the ps1-tests gpu/bandwidth log with no setup cost and Gouraud/4-bit/8-bit rates borrowed (`inferred:` in `gpu_draw.c`); the 16-word command FIFO (commands take effect on arrival), the texture cache, the interlace field bit, the display ranges (no borders), the VRAM-to-CPU path's busy bits, and draw-to-display-area (GP0 E1h bit 10) are not modeled; the polygon interpolation rule is fitted to the ps1-tests reference images (`inferred:`), which are not stated to be console captures;
  - the timers' dot clock and hblank sources and the timer 0 and 1 sync modes (need GPU video timing);
  - CD-ROM: seek time by distance (one time for every seek), the varying response times (averages used, `inferred:` in `cdrom.c`), 8-bit XA-ADPCM (plays as silence), the second XA delivery attempt of psx-spx's sector filter, XA emphasis, Play's report interrupts and auto-pause, the sector buffer beyond its oldest and newest slots, Setmode bit 4, the region check on unlicensed discs (reads always work, as with a modchip), the drive head settling a few sectors before the target, shell open and disc swap, and the region letter from the license text (`inferred:` in `rl_ps1_disc_region`);
  - SPU: the host audio output (the 44100 Hz stream is produced, `rl_ps1_spu_samples`, but nothing plays it yet); the voices match the Mednafen oracle sample for sample (`check/oracle/mednafen`, test programs `cpus/mips/tests/ps1exe/spu*.exe`) but no console recording (no ps1-tests SPU program records audio); the behaviors taken from that comparison (decode-ahead ring, key-on delay, delayed loop flags, envelope rounding and phase changes, noise timing, pitch clamp 3FFFh, and two that contradict psx-spx: the ADPCM filter without its +32 and the Gaussian products summed before the shift) are labeled `inferred:` in `spu_voice.c`; key off and release are covered too (spurel*.exe), reverb's (side timing, product rounding, FIR placement, where its output joins the mix) in `spu_reverb.c`, the capture buffers' (which CD value, which voices) in `spu_voice.c`, and CD audio's (psx-spx's admittedly approximate zigzag formula used as written, 18900 Hz doubling, the six-step counter's start, decoder history resets, ATV reset values) in `cdaudio.c` and `cdrom.c`; the SPU transfer rate is unverified: 32 cycles per halfword through a 32-halfword FIFO, one per voice slot (`inferred:` in `spu.c`, from psx-spx's logic-analyzer section, which says that slot is "probably" the transfer's), gives 16384 cycles for 1 KiB, the value the console-passed ps1-tests spu/memory-transfer test expects; a console run printing the measured cycle count would settle it; which bytes of a transfer match the IRQ address (`inferred:` in `spu.c`); the unstable DMA read with DEV4 bits 24 to 27 zero; RAM_CTRL values other than 0004h.
  - SIO0 (pads, memory card; `runtime/guests/ps1/sio.c`): compared byte for byte with the Mednafen oracle (`check/oracle/mednafen/sio-compare.py`, `cpus/mips/tests/ps1exe/sio.exe`, 12 cases); no hardware log. Known differences, relift following psx-spx: the Sony card's late /ACK (circa 31000 cycles) after the 7th byte of a read, the Get ID ('S') reply, and IRQ7 re-triggering when acknowledged while /ACK is low (case 11). The /ACK delays (40h pad, 100h card) are the oracle's; the 100-cycle /ACK width is a guess (psx-spx: at least 2 us; no capture found), checked only against PSn00bSDK's hardware-proven pad driver (lane-local, MPL, not committed). Only a digital pad; no analog/DualShock config commands, multitap, or SR bits 0/2 against hardware.
  - MDEC (`runtime/guests/ps1/mdec.c`): data and status reproduce the ps1-tests console captures exactly: mdec/4bit (32 bytes), mdec/8bit (64), mdec/step-by-step-log (512 words and all 777 status reads), mdec/frame VRAM at 15 and 24 bits read by the CPU and by DMA1 (76,800 pixels, 115,200 halfwords each). Mednafen misses 10/64 and 43/512, so `check/oracle/mednafen/mdec-compare.py` checks only word counts and DMA1 offsets against it. The queue sizes and rules behind the status bits are inferred from the one 15-bit status capture; other depths keep the same rules unchecked against a console status log. No decode timing (the MDEC finishes at once).
  - Boot and CD timing against Mednafen with its BIOS (PSXFunkin intro, `ext/hb/cdt` in the lane): every scene change lands 297 frames earlier on relift, steady through the intro, of which about 292 is the BIOS boot relift replaces; the other 3 to 5 frames are unexplained. The game's first CD command (Pause/Init, 0Ah) runs 23 frames earlier on relift (frame 870 vs 893), and relift's CD sequence is about 90 frames shorter at the same points; the command and IRQ order match. XA audio drifts about 24 ppm against Mednafen. Needs a cycle-level comparison of the boot and of the drive's response and read timing.
- Read first: nocash PSX specs (psx-spx), `cpus/mips/README.md` (it notes what an R3000A layer adds).
- Verify: public CPU and GTE test ROMs, an emulator oracle in `check/`.

### Super NES (large)

- Missing: no 65816, no SPC700, no guest.
- Plan: two CPU crates and a two-processor machine like the DS's (`runtime/guests/nds/order.c` shows the ordered scheduler), the PPU and DSP, cartridge coprocessors later.
- Read first: the SNES development wiki, anomie's docs.
- Verify: public CPU test ROMs and SingleStepTests-style sets, frame and audio hashes against an oracle.

### Nintendo 3DS (large)

- Missing: no ARMv6K profile in `cpus/arm32` (the generator is sail-arm's AArch32 part plus overlays), no guest.
- Plan: an operating-system-service guest like the Switch (kernel objects and services replaced, the Switch's design carries over), an ARM11 profile, and a PICA200 graphics translator to Vulkan. Reference emulators are GPL: read them for facts only.
- Read first: 3dbrew.
- Verify: public homebrew test programs, and checks like `relift-check` for the CPU profile.

### 32-bit PowerPC Linux (medium, on branch `ppc`, not on main)

- On branch `ppc` (tip 781fb6f4c): a PowerPC frontend and the Linux layer for 32-bit big-endian programs. All 19 static corpus programs match qemu-ppc recordings in the auto, trampoline and cold modes (57 of 57), and all 10 static-PIE builds (30 of 30), with big-endian dynamic sections and R_PPC relocations. Dynamically linked programs do not pass yet: the one recorded run, `args_env.dyn`, stops with exit 70.
- The conditional-return gap: a conditional return or call through a register (`beqlr`, `bnectr`) leaves through a select of LR or CTR against the next address, which discovery treated as fully dynamic, so the fall-through was never lifted and the run stopped as missed code. 781fb6f4c gives that select its constant arm (also on branch `analyze-fallthrough`, 94cee4b9c); it is checked for no change on 56 arm64 and x86-64 programs, and how many PowerPC failures it closes is not recorded.
- Also open there: ALSA and netlink ioctls refuse big-endian guests; 64-bit PowerPC.

### GameCube (medium, on branch `gc-wii`, not on main)

- On branch `gc-wii` (tip 96916a4ac): a supervisor test DOL's 33 UART lines equal Dolphin's interpreter and JIT, both on relift's IR interpreter and as emitted C; the 19 exception vectors libogc copies at start-up are lifted at build time from a boot trace; libogc's hello prints Dolphin's five lines on the IR interpreter only. Missing: hello lifted and run as emitted C (it needs a C runtime for the processor interface, the DSP mailbox, the decrementer and interrupts), and the hardware registers other than the UART only read back what was written.

### Wii U: Latte colour export unconfirmed on hardware (small once a console is available; on branch `wiiu-r15`)

- Latte colour export follows AMD's documented rule; unconfirmed on hardware (open: 11 vs 12 mantissa bits, tie direction); interpolation uses the host GPU's.
- The rule (`gpus/r700/src/export.rs`, from AMD's R6xx/R7xx 3D register reference, CB_COLORn_INFO pp. 158-161): EXPORT_NORM flushes |x| < 2^-15 to zero, BLEND_FLOAT32 0 cuts the export to a 12-bit mantissa, then clamp, scale by 2^n - 1 (SNORM 2^(n-1) - 1), and ROUND_BY_HALF adds 1/2 LSB and truncates (ROUND_TRUNCATE truncates toward negative). The pixel program does this in integer arithmetic and writes the result through an R8G8B8A8_UINT view, so no host conversion runs. Dither, fog, degamma, sRGB, float and integer targets stop the draw with a named error: the documents give no precision for them. Latte blending runs on the host GPU and is not proven exact (blend unit precision undocumented): a target with CB blending on is drawn through its UNORM view with the host blender set from CB_BLENDn_CONTROL (`gpus/r700/src/blend.rs`: every factor and combine function of the guide, separate alpha, CB_BLEND_RED..ALPHA); dual-source factors, OPACITY_WEIGHT, fog, degamma, dither and non-UNORM/SNORM targets stop the draw by name. Unblended targets keep the rule above.
- Not settled by any document: whether the "12-bit mantissa" is 12 or 11 explicit bits, whether the hardware's scale is exact (the only exact tie, x = ±1/2, goes up under the documented rule), and the interpolator's arithmetic (the SPI's I/J precision and evaluation order), which stays the host GPU's, so the RTX 3090 and llvmpipe still differ in the last level on interpolated colours.
- The probe that settles it (`.work/design/wiiu-interpolation.md`, "The minimal probe"): a wut program drawing a 256x1 RGBA8 UNORM target, each pixel exporting a chosen float from a uniform array (values at and 1 ulp, 2^-11, 2^-12, 2^-13 around each (k + 1/2)/255, around 2^-15, and 1.0, >1, negative, NaN, inf), run once with GX2's CB_COLOR0_INFO, once with BLEND_FLOAT32 1 and once with SOURCE_FORMAT 0 poked in, read back and written to the SD card; plus a vertex-colour triangle at known 1/256-pixel positions for the interpolator. A Radeon HD 4000 under Mesa r600 is a weaker second reference.
- Verify: `cargo test -p relift-gpu-r700 --test export` (KATs from the doc formula), and the gx2 frame tests in `guests/wiiu/guest/tests/run.rs`, which check every pixel that differs from Cemu against the rule.

### PS3 SPU (medium, on branch `ps3`, not on main)

- On branch `ps3` (tip 541dfb1ca): an SPU lifter generated from relift's own Sail model (integer, compare, branch, channel and single-precision forms), with each FP instruction checked on 4,000 operand sets against the ISA's rules. A probe built on that branch ran on a real PS3 and recorded 22,246 results (frest, frsqest, the double-precision forms and the conversions) in a file kept with the lane, not in git; it has not been compared with the model yet. Missing: double precision, and the estimate instructions and conversions at undefined scales, which stay unknown until that data is folded in.

### Later systems (large each, no plan yet)

Dreamcast (SH-4 and PowerVR), Wii (PowerPC), the PS3's PowerPC core, Xbox 360 and Wii U are possible guests; none has code on main (`ls guests` shows `gb`, `gba`, `linux`, `n64`, `nds`, `sms`, `switch` and `windows`; `ls cpus` shows no SH-4 or PowerPC). The PlayStation 2 has its CPU side started (the R5900 profile of `cpus/mips`: integer, MMI, FPU and VU0 macro mode from Sail) and no guest; [PlayStation 2 coverage](docs/project/ps2-coverage.md) lists every part and its state. Start with an issue that argues the CPU description and the first public test ROM you can run.
