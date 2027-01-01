# relift architecture

relift is a compatibility tool for executables and libraries across source
and host platforms. It translates supported machine code ahead of time
into portable C11 and builds it for the host. A C runtime supplies the
source platform interfaces that the translated code needs. Each guest
defines its executable formats, code discovery and runtime behavior;
console guests additionally model their devices and graphics interfaces.

```mermaid
flowchart TB
    dump["Source executable or library<br/>(supported input format)"] --> imp["Import<br/>(guests/*/formats)"]
    imp --> ana["Discovery<br/>(core/analyze<br/>+ guest)"]
    ana --> lift["Lift<br/>(cpus/*, Sail<br/>templates)"]
    lift --> ir["IR<br/>(core/ir)"]
    ir --> emit["Emit<br/>(core/emit):<br/>portable C11"]
    emit --> cc["Compile and link<br/>(core/build:<br/>clang or zig cc)"]
    rt["C runtime<br/>(runtime/)"] --> cc
    cc --> exe["Native executable or<br/>host library"]
    imp -.-> shad["GPU programs<br/>(shader scan)"]
    shad -.-> tr["Translate<br/>(gpus/*: to SPIR-V)"]
    tr -.-> tab["Shader tables,<br/>made on the<br/>player's device"]
    tab -.-> exe
```

This file describes the **shape** of the workspace and the rules that hold it
in that shape. Every structural claim names the file or test that enforces
it. A rule with no test is marked as a convention. Section 0 is the short
list of hard rules; read it before changing anything.

---

## 0. Hard rules

- **No game data in the repo, ever.** No dumps, keys, extracted files,
  symbol lists, offsets or anything else derived from a game, and no game
  names. CI never sees game data; tests use `relift-testguest` and synthetic
  input.
- **Decrypted dumps only.** relift reads and ships decrypted inputs only (a
  `.nup` or an extracted `exefs`/`romfs` tree). It holds no key files, title
  keys or tickets, and it has no NCA, NSP, XCI or NCZ decryption; conversion
  of encrypted dumps lives in a separate tool that relift does not depend on.
  This is held by behavior and by names, not by a ban on crates: import
  refuses encrypted containers and encrypted headers, no source names key
  material or the NCA, ticket and BKTR structures, and no crate of the
  separate tool is in the graph. A crypto crate is allowed where its charter
  row states why (guest crypto instructions, SDK `nn::crypto` replacements,
  save data hashing). The tests are in section 2.
- **No GPL, AGPL or LGPL code.** Never copy from GPL projects (other
  recompilers, emulators, QEMU). MIT, Apache-2.0, BSD, ISC and 0BSD sources
  are fine with their notices kept. `cargo deny check` rejects GPL crates;
  GPL code may only live in the separate `check/` workspace.
- **The funnels.** `std::process::Command::new` goes through
  `relift_proc::command`; file writes (`fs::write`, `File::create`,
  `OpenOptions::open`, `fs::copy`, `io::copy`) go through `relift-cache`.
  clippy fails anything else, and `relift/tests/funnels.rs` fails a second
  opt-out.
- **The charter.** `relift/tests/workspace_charter.rs` lists every crate's
  band and exact dependencies, so a new crate or dependency needs a row
  edit. The core never reaches a CPU or a guest, CPUs reach only `core/ir`
  and `core/guest` (plus `core/rtables` and `core/native` where they use
  them), guests never reach each other, and nothing reaches `check/` or a
  generator.
- **Generated code is committed.** `cpus/arm64/src/decode/generated.rs`
  (from AARCHMRS) and `cpus/arm64/src/lift/sail/generated/*.rs` (from sail-arm,
  one file per instruction class, `linguist-generated` in `.gitattributes`)
  `cpus/sm83/src/lift/sail/generated.rs` (from our SM83 Sail model) and
  `cpus/z80/src/lift/generated.rs` (from our Z80 Sail model) and
  `cpus/tlcs900h/src/lift/generated.rs` (from our TLCS-900/H Sail model) are
  never edited by hand; `cpus/arm64/gen/README.md`,
  `cpus/sm83/gen/README.md`, `cpus/z80/gen/README.md` and
  `cpus/tlcs900h/gen/README.md` say how to regenerate them, and their notices sit next to the crate manifest. CI's
  `generated templates are current` job fetches the pinned Sail files,
  reruns both generators and fails on any difference. A form joins
  `cpus/arm64/gen/forms.txt` only after `relift-check forms` passes it and its
  mutation control on an oracle that implements its features. The ARMv4T
  and ARMv5TE tables and templates (`cpus/arm32/src/decode/generated.rs`,
  `cpus/arm32/src/lift/generated/{a32,t16}.rs` and `{a32,t16}_v5te.rs`)
  come the same way from sail-arm's AArch32 part and the overlays
  `cpus/arm32/gen/armv4t.sail` and `armv5te.sail`
  (`cpus/arm32/gen/README.md`), which carry the ARM7TDMI and ARM946E-S rules
  where the Armv8 model differs, and the same CI job checks them. The MIPS tables
  and templates, one set per profile (`cpus/mips/src/P/decode/generated.rs`,
  `cpus/mips/src/P/lift/generated/*.rs` for `vr4300` and `r3000a`), come
  from sail-cheri-mips's MIPS model and the profile's overlay
  `cpus/mips/gen/P.sail` (`cpus/mips/gen/README.md`): `vr4300.sail`
  carries the VR4300 rules and all of COP1, `r3000a.sail` the MIPS I subset
  of the R3000A stub. Their notice is next to the crate manifest; the same
  job checks them. The RSP table
  and templates (`cpus/rsp/src/decode/generated.rs`,
  `cpus/rsp/src/lift/generated/*.rs`) come from the same model and the
  overlay `cpus/rsp/gen/rsp.sail` (`cpus/rsp/gen/README.md`), which keeps
  the RSP's scalar subset and adds all of COP2 over the IR's lane
  operations; the same job checks them.
- **`unsafe` is forbidden** outside the roster in
  `relift/tests/unsafe_roster.rs`. Ceilings only fall.
- **The CI gate** is `cargo clippy --workspace --all-targets --all-features
  -- -D warnings`. Writes (`cargo fmt`, `clippy --fix`) are package-scoped
  with `-p`.

## 1. The crate graph

One Cargo workspace (`Cargo.toml`), resolver <!-- docgen:cargo field=workspace.resolver -->`2`<!-- /docgen:cargo -->, edition <!-- docgen:cargo field=workspace.package.edition -->`2024`<!-- /docgen:cargo -->,
toolchain pinned exactly in `rust-toolchain.toml` (channel <!-- docgen:cargo file=rust-toolchain.toml field=toolchain.channel -->`1.100.1`<!-- /docgen:cargo -->). Crates are grouped in
folders by kind; package names stay flat (`relift-<area>`). `members` uses
globs (`core/*`, `cpus/*`, `guests/*/*`) plus `relift` and
`testguest`. No crate sits at the root of a folder that also holds nested
crates, because a glob such as `guests/*/*` would then match that crate's
`src/` and `cargo metadata` fails. So the Switch guest lives at
`guests/switch/guest`.

Read the graph bottom-up. Nothing in a lower band depends on a higher one. The
table is generated from the manifests: the band of a crate is its
`[package.metadata.relift]` `band`, which `relift/tests/workspace_charter.rs`
enforces, and its description is its `description` in `Cargo.toml`.

`guests/gb/devices` (`relift-gb-devices`) is also a separate Cargo workspace:
rustyboi-core's devices behind a C ABI, built as a static library by
`relift build` for Game Boy projects and linked into the program. The root
manifest excludes it and CI tests it on its own.

`gpus/xlate` (`relift-gpu-xlate`) is a separate Cargo workspace
too: the NVIDIA GPU program translator (`relift-gpu-table`) behind a C ABI
(`include/rlx.h`), a static library the runtime links to make a game's
shader tables on the player's device. The program pack it reads is game
data extracted from the player's own copy and travels with the game data,
never in a repository or a public package. The root manifest excludes it and
CI tests it on its own (`scripts/ci/tests-gpu-xlate.sh`).

`check/` is a separate Cargo workspace holding `relift-check`, the
differential runner: it lifts A64 words, runs them in the `relift-ir`
interpreter and on an oracle on random states, and compares the
registers, flags, next PC and a data window; `--mutate` breaks the first
live operation of each lifted block and expects the comparison to catch it.
The oracles (`--oracle`, `check/src/oracle.rs`): Unicorn (GPL-2, linked,
every feature, the CI default), `qemu` and `qemu-max` (the native harness
`check/oracle/harness.c` under `qemu-aarch64 -cpu cortex-a57` or `max`,
run as a separate program) and `m2` (the same harness on an Apple M2 over
ssh). Words decode and lift for the oracle's feature set; `--undef` checks
that words of features the oracle lacks lift to an undefined-instruction
trap and fault there.
Nothing in the main workspace may link it; `relift check` runs it as a
subprocess. The root manifest excludes it. `--oracle rustyboi` swaps in a
Game Boy SM83 reference built on the rustyboi-core emulator (pinned by git
commit): `step` runs one instruction, `rom` a whole cartridge, and `lift`
compares lifted SM83 IR with it on random states (with a mutation control). `--oracle nba` is the GBA reference: the
NanoBoyAdvance core (GPL-3.0-or-later) built by `check/oracle/nba/build.sh`
from a pinned commit into a separate `nba-oracle` process, driven over a
line protocol on stdin and stdout (run cycles or frames with held keys,
single-step traces, registers, memory, I/O registers, frame and audio
hashes; see `check/oracle/nba/README.md`).

`relift-cpu-arm64` lifts each encoding with its Sail-generated template when it
has one, else with a hand-written lifter, always for a CPU (`cpu::Cpu`: a
feature set, `decode::Features`, and the address layout, `cpu::Va`), which
the guest picks per program: `relift_switch::cpu` gives the Cortex-A57
(Armv8.0-A plus AES, PMULL, SHA1, SHA256 and CRC32) to Switch programs and
the Cortex-A78C (with pointer authentication) to Switch 2 programs, those
whose NPDM grants SVC 0x80, with the 39-bit layout Horizon gives every
64-bit process. The pointer authentication templates are generated for that
layout and refuse any other at lift time. The
decoder refuses encodings whose AARCHMRS feature condition fails, so they
lift to UNDEFINED as on that CPU; where the Sail semantics test a feature
the template tests `St::has` at lift time (one template for every level),
and a template that assumed a feature absent refuses CPUs that have it.
For the emitter, the cryptographic instructions lift to one `arm64.*`
intrinsic each (`lift/native.rs`), which the runtime runs on the host's own
AES, SHA and PMULL instructions when it has them (docs/abi.md 10.2). Templates that use the
floating-point cut assume FPCR zero and start with an `Op::Guard` that sends
any other FPCR to the runtime's slow path; `relift-check --fpcr` checks that
the guard trips (see `relift_ir::FpOp` for the contract). The hand-written lifters cover only
the forms the checker was brought up on, kept as a cross-check:
`cpus/arm64/tests/lift.rs` (`generated_templates_agree_with_the_hand_lifter`)
runs both in the interpreter.

`relift-emit-wasm` is the second emitter, for WebAssembly hosts. Like
`relift-emit` it names no CPU: the frontend says how each intrinsic is
carried (`relift_guest::Frontend::wasm_intrinsic`). Its differential test
(`core/emit-wasm/tests/diff/`) emits random blocks over every IR operation,
section 13 blocks over a Game Boy-like I/O map, and random multi-function
programs in two modules (with and without tail calls), runs them in
wasmtime, compares them with `relift_ir::interp`, and breaks one operation
per block as a mutation control. `relift-emit-check` supplies the seeded
blocks, starting states, interpreter snapshots, and mutation control through
a printer-neutral interface. The default sample takes seconds;
`RELIFT_EMIT_CHECK=full` runs the full sizes and `RELIFT_EMIT_SEED` picks
another seed. The native check compiles the same aligned atomic, cipher, and
binary16 corpus with Clang; both backends compare all registers (including
flags), memory, and the exclusive monitor to the interpreter. wasmtime is a
dev-dependency of `relift-emit-wasm` only.

Every CPU is lifted to `relift-ir`, and the emitters read only that. Six CPU
frontends and two outputs (C, and WebAssembly that `relift` does not link yet)
need eight pieces instead of twelve; the Sail models are lowered to the IR
once, in `core/sail`; the Arm and Nintendo 64 discovery crates run the same
lifted IR over abstract values, so discovery and emission agree on what an
instruction does; and a lifted instruction can be run and checked on the IR
interpreter without a C compiler. The IR also costs about 6,500 lines and
emitted C that maps less directly onto each guest instruction. The reasons and
the costs, checked against the code, are in
[Why an IR](../reference/ir.md#why-an-ir). A new operation joins the IR only
when two CPUs need it or the optimizer, discovery or the emitter gains from
seeing inside it; otherwise it is an intrinsic
([When an op belongs in the IR](../reference/ir.md#when-an-op-belongs-in-the-ir)).

There is no core names crate: Itanium remangling is the Switch guest's
business (`relift-names`), and the core sees only
`relift_guest::Naming`.

The C runtime sits outside Cargo, built and tested by `runtime/Makefile`
(see `runtime/README.md`), in three layers that mirror the Rust folders:

```mermaid
flowchart BT
    emitted["Emitted C of the game<br/>(abi.h contract)"] --> rc
    emitted --> rg
    host["runtime/host<br/>window, audio,<br/>input, video<br/>decode"] --> core
    rg["runtime/guests/*<br/>the console's OS<br/>and devices"] --> rc["runtime/cpus/*<br/>CPU state,<br/>exceptions, FP<br/>and crypto<br/>helpers"]
    rg --> gapi["runtime/gpuapi<br/>Vulkan and<br/>Metal<br/>forwarding"]
    rg --> core
    rc --> core["runtime/core<br/>memory, threads, clock,<br/>dispatch, settings;<br/>no guest OS or CPU words"]
    gapi --> core
    rg -.->|"through core's<br/>host interface"| host
```

| Layer | Folder | Owns |
|---|---|---|
| core | `runtime/core` | Guest memory with its own permission flags, faults at guest addresses, host threads with an opaque CPU context, the clock, dispatch, logging and configuration; names no guest OS and no guest CPU |
| CPU | `runtime/cpus/arm64` | The ARM64 lifted-code ABI and `rl_ctx`, FPCR, WFE, CNTPCT, `rl_undefined`, `rl_resume`, register summaries for reports |
| guest | `runtime/guests/switch` | Horizon: kernel, `rl_svc`, IPC, `sm:` and the services, the scheduler, the NPDM layout, Horizon's page, clock and permission encodings; `switch/vk` is the console's side of Vulkan forwarding |
| GPU API | `runtime/gpuapi/vk` | Vulkan forwarding: guest Vulkan calls run on the host driver |
| CPU | `runtime/cpus/sm83` | The SM83 lifted-code ABI and `rl_ctx`, interrupts, HALT and STOP, over a callback table |
| CPU | `runtime/cpus/z80` | The Z80 lifted-code ABI and `rl_ctx`, NMI and maskable interrupts through the lifted entry blocks, HALT, ports, over a callback table |
| guest | `runtime/guests/gb` | The Game Boy memory map, mappers and I/O routed to scheduler device slots; `gb/exact` is the program that runs lifted code with the device library |
| CPU | `runtime/cpus/arm32` | The ARMv4T lifted-code ABI and `rl_ctx`, mode banks, exceptions, the I bit's mask, the return address stack; the ARMv5TE CP15 registers, TCM areas and protection regions |
| guest | `runtime/guests/gba` | The Game Boy Advance machine, picture unit and high-level BIOS; `gba/run` is the program that runs lifted code on it |
| CPU | `runtime/cpus/mips` | The VR4300 lifted-code ABI and `rl_ctx`, CP0, exceptions and ERET, Count and Compare, the TLB, the FPU slow path, the guard slow paths, the return address stack |
| CPU | `runtime/cpus/rsp` | The RSP lifted-code ABI and its own `rl_ctx`, the run of lifted microcode in slices out of IMEM, binding images by their bytes in IMEM, COP0 and BREAK over a bus |
| guest | `runtime/guests/n64` | The Nintendo 64 machine (MI, RI, PI DMA, the SP interface with DMA, the RSP's start, halt and BREAK, the DP command registers, VI with the picture scanned out as ares' software path does (scaled, interlaced fields, 640 by 480 or 576) at the guest's own frame rate, SI DMA with its timing, the PIF's joybus with a standard controller, the cartridge's SRAM, Flash and EEPROM found by behavior and saved to raw files, AI with its DMA FIFO, DAC clock, interrupt and resampled samples), the state the PIF's boot leaves for the lifted boot code (or the high-level boot for an unknown boot variant) and the binding of lifted code runs to RDRAM and SP memory by hash; `n64/run` is the program that runs lifted code on it |
| guest | `runtime/guests/nds` | The Nintendo DS machine: both CPUs' memory maps, shared work RAM, the ARM9's TCMs, access costs, the two CPUs in access order on fibers, interrupt controllers, IPC, timers and the math unit |

The layers above tell the core their page size, address width, tick rate,
context layout, code granule and byte order through two descriptor structs
at start-up. Each layer builds with only its own include paths and those
below it, and each layer's tests link nothing above it.

The contract between emitted C and that runtime is
`runtime/cpus/arm64/include/relift/arm64/abi.h`, over the CPU-neutral
`runtime/core/include/relift/abi_core.h`; `docs/abi.md` gives the reason for
each choice.

<!-- docgen:crates columns=metadata.relift.band hide=version -->
| Crate | Path | Kind | Depends on | Description | band |
|---|---|---|---|---|---|
| `relift` | `relift` | lib, bin | `relift-3ds-stage`, `relift-analyze`, `relift-build`, `relift-c64-stage`, `relift-cache`, `relift-channelf-stage`, `relift-cpu-arm64`, `relift-cpu-sm83`, `relift-cpu-x86`, `relift-diff`, `relift-emit`, `relift-gb-stage`, `relift-gba-stage`, `relift-gc-stage`, `relift-genesis-stage`, `relift-gpu-nv`, `relift-gpu-sm86`, `relift-gpu-table`, `relift-guest`, `relift-http`, `relift-info`, `relift-input`, `relift-ios-stage`, `relift-ir`, `relift-java-stage`, `relift-liftcache`, `relift-linux`, `relift-linux-stage`, `relift-macos-stage`, `relift-manifest`, `relift-n64-stage`, `relift-names`, `relift-native`, `relift-nds-stage`, `relift-ngp-stage`, `relift-objfile`, `relift-odyssey2-stage`, `relift-orbis-stage`, `relift-patch`, `relift-pce-stage`, `relift-pokemini-stage`, `relift-proc`, `relift-progress`, `relift-prompts`, `relift-ps1-stage`, `relift-ps3-stage`, `relift-rtcode`, `relift-segacd-stage`, `relift-sms-stage`, `relift-stage`, `relift-supervision-stage`, `relift-switch`, `relift-switch-fonts`, `relift-switch-formats`, `relift-switch-shaders`, `relift-sysfiles`, `relift-vb-stage`, `relift-vectrex-stage`, `relift-vita-stage`, `relift-wasm`, `relift-wasm-stage`, `relift-windows`, `relift-xbox-stage` | The binary: settings, command dispatch, guest registry | 3 |
| `relift-3do-formats` | `guests/3do/formats` | lib |  | 3DO disc format: Opera file system volume label and directory walk over 2048-byte and raw 2352-byte images, file reads by path, and the AIF executable header with its entry address; reads bytes only | 2 |
| `relift-3do-tools` | `guests/3do/tools` | lib, bin | `relift-3do-formats`, `relift-cache` | `relift-3dodisc`: prints the label and directory tree of an Opera file system image as text or JSON, extracts a file by path, and prints an AIF executable header | 2 |
| `relift-3ds` | `guests/3ds/guest` | lib | `relift-3ds-analyze`, `relift-3ds-formats`, `relift-cpu-arm32`, `relift-cpu-teak-frontend`, `relift-emit`, `relift-guest`, `relift-ir` | The Nintendo 3DS guest: the ARM11 (ARMv6K) frontend for the runtime's 3DS layer, with Horizon SVCs as traps, CP15 TLS reads as the thread's TLS pointer and exclusives through the runtime's monitor, and a 3DSX or CXI program's code lifted and emitted | 2 |
| `relift-3ds-analyze` | `guests/3ds/analyze` | lib | `relift-3ds-formats`, `relift-cpu-arm32-analyze` | Nintendo 3DS function discovery: `relift-cpu-arm32-analyze` on the ARMv6K profile with the ARM11 user memory map (code set at 0x00100000, heap, linear heap, shared page, config memory, TLS, stack), Horizon SVC numbers from the low byte, and the main executable's entry and relocation targets as seeds | 2 |
| `relift-3ds-formats` | `guests/3ds/formats` | lib |  | Nintendo 3DS formats: 3DSX homebrew executables with their loader and relocations, decrypted NCCH/CXI containers with the extended header, ExeFS (reverse-LZ .code) and RomFS (IVFC level 3 tree), SMDH icons and titles, CRO/CRS module headers, and BCFNT fonts with relift's own system font; decrypted inputs only, reads bytes only | 2 |
| `relift-3ds-stage` | `guests/3ds/stage` | lib | `relift-3ds`, `relift-3ds-analyze`, `relift-3ds-formats`, `relift-cache`, `relift-emit`, `relift-info`, `relift-proc`, `relift-progress`, `relift-stage` | The Nintendo 3DS stage of the `relift` command: the import of a decrypted 3DSX or CXI, the build of its units with discovery and the PICA200 command processor, and the headless run | 2 |
| `relift-a2600-formats` | `guests/a2600/formats` | lib |  | Atari 2600 cartridge format: no header, bankswitch scheme detected from the image size and the hotspot accesses in its code bytes, Superchip RAM, an explicit override and an ambiguity report; reads bytes only | 2 |
| `relift-a2600-tools` | `guests/a2600/tools` | lib, bin | `relift-a2600-formats` | `relift-a2600rom`: `info` prints a cartridge's size, bankswitch scheme, banks, RAM and the reasons and alternatives behind the choice as text or JSON | 2 |
| `relift-a5200-formats` | `guests/a5200/formats` | lib |  | Atari 5200 cartridge format: no header, layout from the image size, one- or two-chip 16 KiB images, the 40 KiB bank-switched board, the reset vector and a BIOS size check; reads bytes only | 2 |
| `relift-a5200-tools` | `guests/a5200/tools` | lib, bin | `relift-a5200-formats` | `relift-a5200rom`: `info` prints a cartridge's size, layout and mirroring, or a BIOS size check as text or JSON | 2 |
| `relift-a7800-formats` | `guests/a7800/formats` | lib |  | Atari 7800 cartridge format: the .a78 header (versions 1 to 4) and headerless images, with the load layout from the size and the cart-type bits; reads bytes only | 2 |
| `relift-a7800-tools` | `guests/a7800/tools` | lib, bin | `relift-a7800-formats` | `relift-a7800rom`: `info` prints an image's `.a78` header, layout, mapper and peripherals as text or JSON | 2 |
| `relift-a8-formats` | `guests/a8/formats` | lib |  | Atari 8-bit computer media: ATR and XFD disks (header, sector sizes, boot sectors, DOS 2.x/2.5 VTOC, directory and file chains), XEX binary loads (segments, RUNAD, INITAD), CAS tapes (chunks, SIO records, boot files), CAR cartridges (type table, checksum) and raw ROMs, ATX (VAPI) disks with timing, status and weak sectors; reads bytes only | 2 |
| `relift-a8-tools` | `guests/a8/tools` | lib, bin | `relift-a8-formats`, `relift-proc` | `relift-a8img`: `info` prints what an Atari 8-bit disk, tape, binary load file or cartridge image holds, as text or JSON; `kinds` lists the formats | 2 |
| `relift-amiga-formats` | `guests/amiga/formats` | lib |  | Amiga and CD32 import formats: ADF and extended ADF floppy images, Amiga MFM tracks, OFS and FFS filesystems, the bootblock, AmigaDOS hunk executables, hard disk images with the Rigid Disk Block, and Kickstart ROM identification; reads bytes only, never ships or decrypts a ROM | 2 |
| `relift-amiga-tools` | `guests/amiga/tools` | lib, bin | `relift-amiga-formats` | `relift-amiga`: `info` prints what an Amiga or CD32 input is (floppy, extended ADF, hard disk, hunk executable, ROM) as text or JSON; `files` lists a floppy's or partition's files; `cat` prints one file; `hunks` lists a load file's hunks | 2 |
| `relift-analyze` | `core/analyze` | lib | `relift-guest`, `relift-ir`, `relift-proc` | Function boundaries, CFG, jump tables, indirect targets, generic over a CPU frontend | 2 |
| `relift-android` | `guests/android/guest` | lib | `relift-android-formats`, `relift-cpu-dalvik`, `relift-cpu-jvm`, `relift-discover`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-jlink` | The Android guest's whole-DEX build: DEX classes linked by the shared Java object model linker, every method lifted by cpus/dalvik with no interpreter fallback, emitted as C with the program's tables for the runtime's Java layer; not wired into relift yet | 2 |
| `relift-android-formats` | `guests/android/formats` | lib | `relift-objfile` | Android guest formats, read from bytes: the APK zip container, the manifest view over binary XML, resources.arsc tables, the native library inventory per ABI, and DEX files (classes, code items, tries, line tables, call sites) with bounds and checksum checks and a multidex index; never verifies signatures | 2 |
| `relift-apple2-formats` | `guests/apple2/formats` | lib |  | Apple II disk and ROM images: DSK/DO/PO/D13/NIB, WOZ 1 and 2, 2IMG, sector order detection, 6-and-2 and 5-and-3 nibblizing to a bit-level track model, DOS 3.3 and ProDOS catalogs, ROM size and model checks; reads bytes only | 2 |
| `relift-apple2-tools` | `guests/apple2/tools` | lib, bin | `relift-apple2-formats` | `relift-apple2disk`: `info`, `catalog`, `tracks` and `rom` print an Apple II disk or ROM image's container, order, tracks, catalog and model as text or JSON | 2 |
| `relift-atarist-analyze` | `guests/atarist/analyze` | lib | `relift-analyze`, `relift-atarist-formats`, `relift-cpu-m68k`, `relift-guest`, `relift-ir` | Build-time Atari ST code discovery: 68000 functions and blocks of GEMDOS executables, executable boot sectors and the AUTO programs of a FAT12 volume over the shared discovery, the vectors and handlers the code installs, the system calls it makes, and code that only a concrete run can reach | 2 |
| `relift-atarist-formats` | `guests/atarist/formats` | lib |  | Atari ST and STE inputs: the boot sector and its parameter block, a read-only FAT12 view over any sector source, GEMDOS executables and their relocation, TOS ROM and cartridge headers; reads bytes only | 2 |
| `relift-atarist-tools` | `guests/atarist/tools` | lib, bin | `relift-atarist-analyze`, `relift-atarist-formats`, `relift-cache` | `relift-atarist`: `info` describes an Atari ST FAT12 volume, executable, cartridge or TOS ROM as text or JSON; `files` lists a volume's files; `extract` copies one out | 2 |
| `relift-bbc-analyze` | `guests/bbc/analyze` | lib | `relift-bbc-formats` | BBC Micro discovery inputs for the shared 6502 discovery: the entry points of the user's MOS and sideways ROMs, the indirection vector table, the bank and page model of the B, B+ and Master (ROMSEL, paged RAM, shadow RAM, ACCCON) and the stop report; no code of its own is walked here | 2 |
| `relift-bbc-formats` | `guests/bbc/formats` | lib |  | BBC Micro media formats: SSD and DSD disc images with the Acorn DFS and Watford catalogues, UEF tape images (plain or gzip) with their CFS files, and sideways ROM headers; reads bytes only | 2 |
| `relift-bbc-tools` | `guests/bbc/tools` | lib, bin | `relift-bbc-formats`, `relift-cache` | `relift-bbcimg`: `info` prints a BBC Micro disc, tape or sideways ROM image as text or JSON, `cat` lists its files, `extract` writes one out | 2 |
| `relift-build` | `core/build` | lib | `relift-cache`, `relift-proc` | Toolchain discovery and the Ninja writer | 2 |
| `relift-c64` | `guests/c64/guest` | lib | `relift-c64-analyze`, `relift-cpu-mos6502`, `relift-emit`, `relift-guest`, `relift-ir` | Commodore 64 guest: the 6510 frontend under the console's map, the lifted units of the discovered code (one per source the PLA shows: BASIC, KERNAL, ROML, ROMH and RAM code, and the IRQ, NMI and RESET entries) in the shape the runtime's C64 dispatch takes as rl_c64_code entries and ordinary units | 2 |
| `relift-c64-analyze` | `guests/c64/analyze` | lib | `relift-c64-formats`, `relift-cpu-mos6502`, `relift-discover`, `relift-ir` | Commodore 64 code discovery over the lifted 6510 IR: constant values of the registers, zero page, the stack page, the OS vector page and the 6510 port from the RESET, NMI and IRQ vectors, a program's SYS target, a cartridge's autostart vectors and the KERNAL jump table over the PLA's banked space (RAM, BASIC, KERNAL, character ROM, ROML, ROMH); a target under an unknown mode is found in every source that can show there; reports misses, never interprets | 2 |
| `relift-c64-formats` | `guests/c64/formats` | lib |  | Commodore 64 and 1541 media: PRG, P00, T64, D64 (35, 40 and 42 tracks, error bytes, BAM, directory, file chains), G64 (GCR tracks, speed zones, 1541 GCR code), CRT (header, CHIP packets, hardware types) and TAP (v0 to v2 pulses); reads bytes only | 2 |
| `relift-c64-stage` | `guests/c64/stage` | lib | `relift-c64`, `relift-c64-analyze`, `relift-c64-formats`, `relift-cache`, `relift-emit`, `relift-guest`, `relift-input`, `relift-proc`, `relift-progress`, `relift-stage` | The Commodore 64 stage of the `relift` command: the import of a program, tape, disk or cartridge image, the build of a native program from it with the user's KERNAL, BASIC and character ROM lifted over the PLA's banked discovery and the runtime's layers, and the run | 2 |
| `relift-c64-tools` | `guests/c64/tools` | lib, bin | `relift-c64-formats` | `relift-c64img`: `info` prints a C64 image's kind and contents (program, tape files, disk directory, cartridge packets, tape pulses) as text or JSON; `kinds` lists the formats | 2 |
| `relift-cache` | `core/cache` | lib |  | Content-addressed store, stage keys, and the one file writer | 0 |
| `relift-cdi-formats` | `guests/cdi/formats` | lib |  | Philips CD-i disc format: Green Book sector framing, disc label, path table and directory records over raw 2352, 2336 and 2048-byte images, file reads by path, and OS-9/68K modules with header parity and CRC checks; reads bytes only | 2 |
| `relift-cdi-tools` | `guests/cdi/tools` | lib, bin | `relift-cache`, `relift-cdi-formats` | `relift-cdidisc`: prints the disc label, path table and directory tree of a CD-i image as text or JSON, extracts a file by path, and lists the OS-9 modules of a file with their parity and CRC checks | 2 |
| `relift-cdimage` | `core/cdimage` | lib |  | Shared CD image readers for CUE/BIN, CloneCD, raw sectors and ISO 9660 | 0 |
| `relift-channelf` | `guests/channelf/guest` | lib | `relift-channelf-analyze`, `relift-channelf-formats`, `relift-cpu-f8`, `relift-emit`, `relift-guest`, `relift-ir` | Fairchild Channel F guest: the F8 frontend under the board's map, the lifted units of a console's code (the BIOS and cartridge as one unit, the interrupt entry as another) and the program file that runs them on the runtime's Channel F layer | 2 |
| `relift-channelf-analyze` | `guests/channelf/analyze` | lib | `relift-channelf-formats`, `relift-cpu-f8`, `relift-discover`, `relift-ir` | Fairchild Channel F code discovery over the lifted F8 IR: constant values of registers and the scratchpad from the reset vector and the cartridge entry through the BIOS and cartridge as one 64 KiB space, calls, returns, PK, LR P0,Q jumps through known tables and the 3853 vectors; reports misses, never interprets | 2 |
| `relift-channelf-bios` | `guests/channelf/bios` | lib |  | relift's own MIT Fairchild Channel F BIOS: a 2 KiB image assembled from bios.s, written from a behavioural spec without the original, with the console's entry points, port timing and clock counts; tests run it through the F8 lifter and the IR interpreter | 2 |
| `relift-channelf-formats` | `guests/channelf/formats` | lib |  | Fairchild Channel F cartridge format: no header, the board (plain ROM at 0x0800, ROM with 3853 RAM at 0x2800, the 2102 bit-RAM boards on two port pairs, the 256 KiB multicart) from the image size, an override and an ambiguity report, and the two 1 KiB PSU BIOS size check; reads bytes only | 2 |
| `relift-channelf-stage` | `guests/channelf/stage` | lib | `relift-cache`, `relift-channelf`, `relift-channelf-analyze`, `relift-channelf-bios`, `relift-channelf-formats`, `relift-emit`, `relift-input`, `relift-proc`, `relift-progress`, `relift-stage` | The Fairchild Channel F stage of the `relift` command: import a cartridge, build a native program with the bundled BIOS or a user override, and run it | 2 |
| `relift-channelf-tools` | `guests/channelf/tools` | lib, bin | `relift-channelf-formats` | `relift-channelfrom`: `info` prints a Channel F cartridge's size, board, pages or RAM and the reasons and alternatives behind the choice as text or JSON; `bios` checks a user-supplied BIOS image's size | 2 |
| `relift-coverage` | `core/coverage` | lib, bin | `relift-cache` | Spec coverage: the spec tables of docs/coverage, the status of every entry derived from relift's dispatch tables, the checker, and the Markdown of the coverage page and the README guest table | 0 |
| `relift-cpu-arm32` | `cpus/arm32` | lib | `relift-ir` | ARMv4T (Game Boy Advance and NDS ARM7TDMI) and ARMv5TE (NDS ARM946E-S) decoder and lifter to `relift-ir`, with templates generated from sail-arm AArch32 and one overlay per profile, checked against console records and qemu-arm | 2 |
| `relift-cpu-arm32-analyze` | `cpus/arm32/analyze` | lib | `relift-cpu-arm32`, `relift-ir` | Function discovery for ARM and Thumb code on a machine a guest describes (`Platform`: CPU profile, memory map, image bytes, BIOS calls, DMA, IRQ vector): runs the lifted IR of each instruction over abstract values, so the state of every instruction comes from the Thumb bit the code sets; follows calls, Thumb `BL` pairs, `BX` with known registers, returns through the saved link register, shared epilogues reached by `BL`, bounded jump tables, tables of code addresses in the image, pointers stored in RAM and the IRQ vector; lifts code copied to work RAM (BIOS copies, DMA, calls run with constant arguments) at its run address; constants read are data, unknown targets are listed | 2 |
| `relift-cpu-arm32-gen` | `cpus/arm32/gen` | bin | `relift-cpu-arm32`, `relift-sail` | Generates the ARMv4T and ARMv5TE decode tables and lifting templates from sail-arm and `cpus/arm32/gen/armv4t.sail` and `armv5te.sail`: the 32-bit Arm cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-arm64` | `cpus/arm64` | lib | `relift-guest`, `relift-ir`, `relift-native`, `relift-rtables` | ARM64 decoder and lifter to `relift-ir`; not tied to one guest | 2 |
| `relift-cpu-arm64-gen` | `cpus/arm64/gen` | bin | `relift-cpu-arm64`, `relift-ir`, `relift-sail` | Generates the A64 lifting templates from the sail-arm model: the A64 cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-avm2` | `cpus/avm2` | lib | `relift-guest`, `relift-ir` | AVM2 (ActionScript 3) frontend: reads ABC files with Ruffle's `swf` crate, verifies every method body (reachable instructions, control-flow graph with exception edges, operand-stack and scope-stack heights at every instruction) and decodes and lifts every instruction to relift-ir through the templates generated from our AVM2 Sail model, the object model as `rl_avm2_*` runtime primitives with exception routing to lifted handlers; no guest uses it yet | 2 |
| `relift-cpu-avm2-gen` | `cpus/avm2/gen` | bin | `relift-cpu-avm2`, `relift-sail` | Generates the AVM2 templates (`cpus/avm2/src/lift/generated.rs`) from our Sail model `cpus/avm2/sail/avm2.sail`: the AVM2 cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-cp1610` | `cpus/cp1610` | lib | `relift-guest`, `relift-ir` | General Instrument CP1610 decoder, lifter to `relift-ir` over the templates generated from our CP1610 Sail model (every decle, the SDBD double-byte forms, the jumps, the interrupt and reset entries and every bus cycle) and the `Frontend` for the C emitter; no guest uses it yet | 2 |
| `relift-cpu-cp1610-gen` | `cpus/cp1610/gen` | bin | `relift-cpu-cp1610`, `relift-sail` | Generates the CP1610 lifting templates (`cpus/cp1610/src/lift/generated.rs`) from our Sail model `cpus/cp1610/sail/cp1610.sail`: the CP1610 cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-dalvik` | `cpus/dalvik` | lib | `relift-guest`, `relift-ir` | Dalvik bytecode decoder and lifter to `relift-ir` over the templates generated from our Dalvik Sail model (every instruction format, the payloads, the register machine, and calls of named runtime primitives for the object model); no guest uses it yet | 2 |
| `relift-cpu-dalvik-gen` | `cpus/dalvik/gen` | bin | `relift-cpu-dalvik`, `relift-sail` | Generates the Dalvik lifting templates (`cpus/dalvik/src/lift/generated.rs`) from our Sail model `cpus/dalvik/sail/dalvik.sail`: the Dalvik cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-f8` | `cpus/f8` | lib | `relift-guest`, `relift-ir` | Fairchild F8 (3850 with a 3851 PSU or 3853 SMI) decoder, lifter to `relift-ir` over the templates generated from our F8 Sail model (every defined opcode, the vectored interrupt entry and the clock of every memory, scratchpad and port access) and the `Frontend` for the C emitter; no guest uses it yet | 2 |
| `relift-cpu-f8-asm` | `cpus/f8/asm` | lib, bin | `relift-cache` | Our own MIT assembler for the Fairchild F8 (3850): every data sheet mnemonic, labels, constants, expressions and data directives, for test cartridges and firmware; its encodings are checked against the lifter's Sail-generated templates | 2 |
| `relift-cpu-f8-gen` | `cpus/f8/gen` | bin | `relift-cpu-f8`, `relift-sail` | Generates the F8 lifting templates (`cpus/f8/src/lift/generated.rs`) from our Sail model `cpus/f8/sail/f8.sail`: the F8 cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-jvm` | `cpus/jvm` | lib | `relift-guest`, `relift-ir` | JVM bytecode decoder, stack pass and lifter to `relift-ir` over the templates generated from our JVM Sail model (Java ME: class files 45 to 49, CLDC), resolving object references at build time through the guest's resolver; no guest uses it yet | 2 |
| `relift-cpu-jvm-gen` | `cpus/jvm/gen` | bin | `relift-cache`, `relift-cpu-jvm`, `relift-sail` | Generates the JVM lifting templates (`cpus/jvm/src/lift/generated.rs`) from our Sail model `cpus/jvm/sail/jvm.sail`: the JVM cut and `Form` over `relift-sail`; and `relift-jvm-natives`, which writes runtime/cpus/jvm's native-method prototypes and dispatch table from `cpus/jvm/natives.tsv`; run by hand, linked by nothing | 3 |
| `relift-cpu-jvm-testkit` | `cpus/jvm/testkit` | lib | `relift-cpu-jvm` | Test support for the JVM frontend's oracles: the fixture class tables and a fake resolver over them; a dev-dependency only, linked by nothing that ships | 2 |
| `relift-cpu-m6809` | `cpus/m6809` | lib | `relift-guest`, `relift-ir` | MOS 6809 (NMOS) decoder, lifter to `relift-ir` over the templates generated from our 6809 Sail model (all 256 opcodes, the undocumented ones included, the interrupt entries and every bus cycle, dummy reads and writes included) and the `Frontend` for the C emitter; no guest uses it yet | 2 |
| `relift-cpu-m6809-gen` | `cpus/m6809/gen` | bin | `relift-cpu-m6809`, `relift-sail` | Generates the 6809 lifting templates (`cpus/m6809/src/lift/generated.rs`) from our Sail model `cpus/m6809/sail/m6809.sail`: the 6809 cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-m68k` | `cpus/m68k` | lib | `relift-guest`, `relift-ir`, `relift-rtables` | Motorola 68000 decoder and lifter to `relift-ir` over the templates generated from the m68k-sail model and our 68000 overlay (exception processing, address errors, prefetch and the clocks of every instruction) and the `Frontend` for the C emitter, with every bus access at its clock; no guest uses it yet | 2 |
| `relift-cpu-m68k-gen` | `cpus/m68k/gen` | bin | `relift-cache`, `relift-cpu-m68k`, `relift-sail` | Generates the 68000 lifting templates (`cpus/m68k/src/lift/generated/`) from the m68k-sail model and our overlay `cpus/m68k/sail/m68000.sail`: the 68000 cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-mcs48` | `cpus/mcs48` | lib | `relift-guest`, `relift-ir` | Intel MCS-48 (8048, 8049, 8035) decoder, lifter to `relift-ir` over the templates generated from our MCS-48 Sail model (every defined opcode, the external and timer interrupt entries, the timer prescaler and the machine cycle of every bus access) and the `Frontend` for the C emitter; no guest uses it yet | 2 |
| `relift-cpu-mcs48-gen` | `cpus/mcs48/gen` | bin | `relift-cpu-mcs48`, `relift-sail` | Generates the 8048 lifting templates (`cpus/mcs48/src/lift/generated.rs`) from our Sail model `cpus/mcs48/sail/mcs48.sail`: the 8048 cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-mips` | `cpus/mips` | lib | `relift-ir` | MIPS decoders and lifters to `relift-ir`, one profile per CPU (VR4300, the Nintendo 64 CPU; an R3000A stub, the PlayStation CPU), with templates generated from sail-cheri-mips and a per-profile overlay; a branch lifts with its delay slot | 2 |
| `relift-cpu-mips-gen` | `cpus/mips/gen` | bin | `relift-cpu-mips`, `relift-sail` | Generates each MIPS profile's decode table and lifting templates from sail-cheri-mips and the profile's overlay (`vr4300.sail`, `r3000a.sail`): the MIPS cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-mos6502` | `cpus/mos6502` | lib | `relift-guest`, `relift-ir` | MOS 6502 family (NMOS 6502, 65SC02, Synertek, Rockwell and WDC 65C02) decoder, lifter to `relift-ir` over the templates generated from our 6502 Sail model (all 256 opcodes, the undocumented ones included, the interrupt entries and every bus cycle, dummy reads and writes included) and the `Frontend` for the C emitter; no guest uses it yet | 2 |
| `relift-cpu-mos6502-analyze` | `cpus/mos6502/analyze` | lib | `relift-cpu-mos6502`, `relift-ir`, `relift-ramcode` | Discovery for 6502 family code on a machine a guest describes (`Machine`: per-page source maps for reads, fetches and writes in each control state, a hook every bus cycle goes through so soft switches and bank latches follow reads too, guest-named sources, the CPU variant): runs the lifted IR of each instruction over abstract values (a constant, a function of one unknown byte, or unknown), so jump tables, pushed-address returns and vectors filled by copy loops give their targets; a build-time concrete run with the guest's devices, interrupts and an input script finds code that exists only after loaders run, each RAM version with the RAM it ran in; RAM code is matched on opcode and control-transfer bytes, other operands are live; unknown targets are listed, never run | 2 |
| `relift-cpu-mos6502-gen` | `cpus/mos6502/gen` | bin | `relift-cpu-mos6502`, `relift-sail` | Generates the 6502 lifting templates (`cpus/mos6502/src/lift/generated.rs`) from our Sail model `cpus/mos6502/sail/mos6502.sail`: the 6502 cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-ppc` | `cpus/ppc` | lib | `relift-guest`, `relift-ir` | PowerPC decoder and lifter to `relift-ir` over templates generated from the Sail POWER model for the Xenon, Gekko and Broadway profiles, with its emitter frontend | 2 |
| `relift-cpu-ppc-gen` | `cpus/ppc/gen` | bin | `relift-cpu-ppc`, `relift-sail` | Generates the PowerPC decode table and lifting templates from `cpus/ppc/sail` (the rems-project Sail POWER model, ported, plus relift's prelude): the PowerPC cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-riscv` | `cpus/riscv` | lib | `relift-ir` | RISC-V decoder and lifter to `relift-ir` (RV64I and RV32I with M, Zicsr and Zifencei, user mode), with the decode table and templates generated from the official Sail RISC-V model (sail-riscv) by `cpus/riscv/gen` | 2 |
| `relift-cpu-riscv-gen` | `cpus/riscv/gen` | bin | `relift-cpu-riscv`, `relift-sail` | Generates the RISC-V decode table and lifting templates of every profile (`cpus/riscv/src/decode/generated.rs`, `cpus/riscv/src/lift/generated`) from the official Sail RISC-V model (sail-riscv) and each profile's overlay over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-rsp` | `cpus/rsp` | lib | `relift-ir` | RSP (Nintendo 64 signal processor) decoder and lifter to `relift-ir`, with templates generated from sail-cheri-mips and an RSP overlay; the vector unit (COP2) is written over the IR's lane operations | 2 |
| `relift-cpu-rsp-gen` | `cpus/rsp/gen` | bin | `relift-cpu-rsp`, `relift-sail` | Generates the RSP decode table and lifting templates from sail-cheri-mips and `cpus/rsp/gen/rsp.sail`: the RSP cut (lane builtins, DMEM lines, the divider ROMs) and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-s1c88` | `cpus/s1c88` | lib | `relift-guest`, `relift-ir` | Epson S1C88 decoder, lifter to `relift-ir` over the templates generated from the S1C88 Sail model (the base, 0xCE and 0xCF pages, the exception entries, the code banks and the clock of every bus access) and the `Frontend` for the C emitter; no guest uses it yet | 2 |
| `relift-cpu-s1c88-gen` | `cpus/s1c88/gen` | bin | `relift-cpu-s1c88`, `relift-sail` | Generates the S1C88 lifting templates (`cpus/s1c88/src/lift/generated.rs`) from our Sail model `cpus/s1c88/sail/s1c88.sail`: the S1C88 cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-sh` | `cpus/sh` | lib | `relift-guest`, `relift-ir` | Hitachi SuperH decoder and lifter to `relift-ir` over the decode table and templates generated from our own Sail model (`cpus/sh/sail/sh2.sail`, the SH-2 of the SH7604; an SH-4 overlay adds its encodings) and the `Frontend` for the C emitter | 2 |
| `relift-cpu-sh-gen` | `cpus/sh/gen` | bin | `relift-cpu-sh`, `relift-sail` | Generates the SuperH decode table (`cpus/sh/src/decode/generated.rs`) and lifting templates (`cpus/sh/src/lift/generated.rs`) from our Sail models (`cpus/sh/sail/sh2.sail` and the per-variant overlays) over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-sm83` | `cpus/sm83` | lib | `relift-guest`, `relift-ir` | SM83 (Game Boy and Game Boy Color) decoder, opcode table (length, M-cycles taken and not taken, flags, bus access per cycle) and lifter to `relift-ir`, with templates generated from the SM83 Sail model | 2 |
| `relift-cpu-sm83-gen` | `cpus/sm83/gen` | bin | `relift-cpu-sm83`, `relift-sail` | Generates the SM83 lifting templates (`cpus/sm83/src/lift/sail/generated.rs`) from our Sail model `cpus/sm83/sail/sm83.sail`: the SM83 cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-spc700` | `cpus/spc700` | lib | `relift-guest`, `relift-ir` | Sony SPC700 (the SNES sound CPU) decoder, lifter to `relift-ir` over the templates generated from our SPC700 Sail model (all 256 opcodes with every bus cycle, the dummy reads and internal ones included) and the `Frontend` for the C emitter; no guest uses it yet | 2 |
| `relift-cpu-spc700-gen` | `cpus/spc700/gen` | bin | `relift-cpu-spc700`, `relift-sail` | Generates the SPC700 lifting templates (`cpus/spc700/src/lift/generated.rs`) from our Sail model `cpus/spc700/sail/spc700.sail`: the SPC700 cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-spu` | `cpus/spu` | lib | `relift-ir` | Cell SPU decoder and lifter to `relift-ir` over templates generated from relift's Sail model of the SPU ISA (memory, constant, integer, logical, shift and rotate classes); no guest uses it yet | 2 |
| `relift-cpu-spu-gen` | `cpus/spu/gen` | bin | `relift-cpu-spu`, `relift-sail` | Generates the SPU decode table and lifting templates from `cpus/spu/sail` (relift's own Sail model of the SPU ISA): the SPU cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-teak` | `cpus/teak` | lib | `relift-ir` | shared TeakLite II instruction decoder for ahead-of-time lifting | 2 |
| `relift-cpu-teak-frontend` | `cpus/teak/frontend` | lib | `relift-cpu-teak`, `relift-guest`, `relift-ir` | Word-addressed Teak images and shared frontend bindings | 2 |
| `relift-cpu-teak-gen` | `cpus/teak/gen` | bin | `relift-sail` | TeakLite II decoder generator over the shared Sail frontend | 3 |
| `relift-cpu-tlcs900h` | `cpus/tlcs900h` | lib | `relift-guest`, `relift-ir` | TLCS-900/H decoder, lifter to `relift-ir` over the templates generated from the TLCS-900/H Sail model (every page by operand size, the register banks, the interrupt entries and the clock and width of every bus access) and the `Frontend` for the C emitter; no guest uses it yet | 2 |
| `relift-cpu-tlcs900h-gen` | `cpus/tlcs900h/gen` | bin | `relift-cpu-tlcs900h`, `relift-sail` | Generates the TLCS-900/H lifting templates (`cpus/tlcs900h/src/lift/generated.rs`) from our Sail model `cpus/tlcs900h/sail/tlcs900h.sail`: the TLCS-900/H cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-v810` | `cpus/v810` | lib | `relift-guest`, `relift-ir` | NEC V810 decoder and lifter to `relift-ir` over the decode table and templates generated from our own Sail model (`cpus/v810/sail/v810.sail`; the Virtual Boy's NVC adds its instructions with an overlay) and the `Frontend` for the C emitter | 2 |
| `relift-cpu-v810-gen` | `cpus/v810/gen` | bin | `relift-cpu-v810`, `relift-sail` | Generates the NEC V810 decode table (`cpus/v810/src/decode/generated.rs`) and lifting templates (`cpus/v810/src/lift/generated.rs`) from our Sail models (`cpus/v810/sail/v810.sail` and the NVC overlay) over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-w65c816` | `cpus/w65c816` | lib | `relift-guest`, `relift-ir` | WDC 65C816 decoder, lifter to `relift-ir` over the templates generated from our 65C816 Sail model (all 256 opcodes in emulation mode and in native mode with each width of M and X, the interrupt entries and every bus cycle, the internal ones included) and the `Frontend` for the C emitter; no guest uses it yet | 2 |
| `relift-cpu-w65c816-gen` | `cpus/w65c816/gen` | bin | `relift-cpu-w65c816`, `relift-sail` | Generates the 65C816 lifting templates (`cpus/w65c816/src/lift/generated.rs`) from our Sail model `cpus/w65c816/sail/w65c816.sail`: the 65C816 cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-x86` | `cpus/x86` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t32-base-0`, `relift-cpu-x86-t32-base-1`, `relift-cpu-x86-t32-base-2`, `relift-cpu-x86-t32-m0f-0`, `relift-cpu-x86-t32-m0f-1`, `relift-cpu-x86-t32-m0f-2`, `relift-cpu-x86-t32-m0f38-0`, `relift-cpu-x86-t32-m0f3a-0`, `relift-cpu-x86-t32-sys`, `relift-cpu-x86-t32-v0f-0`, `relift-cpu-x86-t32-v0f-1`, `relift-cpu-x86-t32-v0f-2`, `relift-cpu-x86-t32-v0f38-0`, `relift-cpu-x86-t32-v0f38-1`, `relift-cpu-x86-t32-v0f3a-0`, `relift-cpu-x86-t64-base-0`, `relift-cpu-x86-t64-base-1`, `relift-cpu-x86-t64-base-2`, `relift-cpu-x86-t64-base-3`, `relift-cpu-x86-t64-m0f-0`, `relift-cpu-x86-t64-m0f-1`, `relift-cpu-x86-t64-m0f-2`, `relift-cpu-x86-t64-m0f-3`, `relift-cpu-x86-t64-m0f38-0`, `relift-cpu-x86-t64-m0f3a-0`, `relift-cpu-x86-t64-v0f-0`, `relift-cpu-x86-t64-v0f-1`, `relift-cpu-x86-t64-v0f-2`, `relift-cpu-x86-t64-v0f38-0`, `relift-cpu-x86-t64-v0f38-1`, `relift-cpu-x86-t64-v0f3a-0`, `relift-guest`, `relift-ir` | IA-32 decoder and lifter to `relift-ir` over the templates generated from the MIT Sail x86 model (32-bit protected-mode user code: general purpose, x87, MMX, SSE, SSE2) | 2 |
| `relift-cpu-x86-gen` | `cpus/x86/gen` | bin | `relift-cache`, `relift-cpu-x86`, `relift-ir`, `relift-proc`, `relift-sail` | Generates the IA-32 lifting templates from the MIT Sail x86 model (shina-lab/sail-x86): the x86 cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-x86-rt` | `cpus/x86/rt` | lib | `relift-ir`, `relift-rtables` | What the IA-32 and x86-64 lifter of relift-cpu-x86 shares with its generated templates: the decoder, the register files, the template runtime (the cut line) and the template names | 2 |
| `relift-cpu-x86-t32-base-0` | `cpus/x86/templates/32-base-0` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t32-shared`, `relift-ir` | Part 0 of the 32-bit templates of map base of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t32-base-1` | `cpus/x86/templates/32-base-1` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t32-shared`, `relift-ir` | Part 1 of the 32-bit templates of map base of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t32-base-2` | `cpus/x86/templates/32-base-2` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t32-shared`, `relift-ir` | Part 2 of the 32-bit templates of map base of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t32-m0f-0` | `cpus/x86/templates/32-m0f-0` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t32-shared`, `relift-ir` | Part 0 of the 32-bit templates of map m0f of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t32-m0f-1` | `cpus/x86/templates/32-m0f-1` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t32-shared`, `relift-ir` | Part 1 of the 32-bit templates of map m0f of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t32-m0f-2` | `cpus/x86/templates/32-m0f-2` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t32-shared`, `relift-ir` | Part 2 of the 32-bit templates of map m0f of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t32-m0f38-0` | `cpus/x86/templates/32-m0f38-0` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t32-shared`, `relift-ir` | Part 0 of the 32-bit templates of map m0f38 of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t32-m0f3a-0` | `cpus/x86/templates/32-m0f3a-0` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t32-shared`, `relift-ir` | Part 0 of the 32-bit templates of map m0f3a of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t32-shared` | `cpus/x86/templates/32-shared` | lib | `relift-cpu-x86-rt`, `relift-ir` | The statements the 32-bit templates of relift-cpu-x86 share, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t32-sys` | `cpus/x86/templates/32-sys` | lib | `relift-cpu-x86-rt`, `relift-ir` | The CPL 0 system templates of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t32-v0f-0` | `cpus/x86/templates/32-v0f-0` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t32-shared`, `relift-ir` | Part 0 of the 32-bit templates of map v0f of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t32-v0f-1` | `cpus/x86/templates/32-v0f-1` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t32-shared`, `relift-ir` | Part 1 of the 32-bit templates of map v0f of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t32-v0f-2` | `cpus/x86/templates/32-v0f-2` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t32-shared`, `relift-ir` | Part 2 of the 32-bit templates of map v0f of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t32-v0f38-0` | `cpus/x86/templates/32-v0f38-0` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t32-shared`, `relift-ir` | Part 0 of the 32-bit templates of map v0f38 of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t32-v0f38-1` | `cpus/x86/templates/32-v0f38-1` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t32-shared`, `relift-ir` | Part 1 of the 32-bit templates of map v0f38 of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t32-v0f3a-0` | `cpus/x86/templates/32-v0f3a-0` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t32-shared`, `relift-ir` | Part 0 of the 32-bit templates of map v0f3a of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t64-base-0` | `cpus/x86/templates/64-base-0` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t64-shared`, `relift-ir` | Part 0 of the 64-bit mode templates of map base of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t64-base-1` | `cpus/x86/templates/64-base-1` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t64-shared`, `relift-ir` | Part 1 of the 64-bit mode templates of map base of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t64-base-2` | `cpus/x86/templates/64-base-2` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t64-shared`, `relift-ir` | Part 2 of the 64-bit mode templates of map base of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t64-base-3` | `cpus/x86/templates/64-base-3` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t64-shared`, `relift-ir` | Part 3 of the 64-bit mode templates of map base of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t64-m0f-0` | `cpus/x86/templates/64-m0f-0` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t64-shared`, `relift-ir` | Part 0 of the 64-bit mode templates of map m0f of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t64-m0f-1` | `cpus/x86/templates/64-m0f-1` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t64-shared`, `relift-ir` | Part 1 of the 64-bit mode templates of map m0f of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t64-m0f-2` | `cpus/x86/templates/64-m0f-2` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t64-shared`, `relift-ir` | Part 2 of the 64-bit mode templates of map m0f of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t64-m0f-3` | `cpus/x86/templates/64-m0f-3` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t64-shared`, `relift-ir` | Part 3 of the 64-bit mode templates of map m0f of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t64-m0f38-0` | `cpus/x86/templates/64-m0f38-0` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t64-shared`, `relift-ir` | Part 0 of the 64-bit mode templates of map m0f38 of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t64-m0f3a-0` | `cpus/x86/templates/64-m0f3a-0` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t64-shared`, `relift-ir` | Part 0 of the 64-bit mode templates of map m0f3a of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t64-shared` | `cpus/x86/templates/64-shared` | lib | `relift-cpu-x86-rt`, `relift-ir` | The statements the 64-bit mode templates of relift-cpu-x86 share, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t64-v0f-0` | `cpus/x86/templates/64-v0f-0` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t64-shared`, `relift-ir` | Part 0 of the 64-bit mode templates of map v0f of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t64-v0f-1` | `cpus/x86/templates/64-v0f-1` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t64-shared`, `relift-ir` | Part 1 of the 64-bit mode templates of map v0f of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t64-v0f-2` | `cpus/x86/templates/64-v0f-2` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t64-shared`, `relift-ir` | Part 2 of the 64-bit mode templates of map v0f of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t64-v0f38-0` | `cpus/x86/templates/64-v0f38-0` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t64-shared`, `relift-ir` | Part 0 of the 64-bit mode templates of map v0f38 of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t64-v0f38-1` | `cpus/x86/templates/64-v0f38-1` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t64-shared`, `relift-ir` | Part 1 of the 64-bit mode templates of map v0f38 of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-t64-v0f3a-0` | `cpus/x86/templates/64-v0f3a-0` | lib | `relift-cpu-x86-rt`, `relift-cpu-x86-t64-shared`, `relift-ir` | Part 0 of the 64-bit mode templates of map v0f3a of relift-cpu-x86, generated from the MIT Sail x86 model | 2 |
| `relift-cpu-x86-v30mz` | `cpus/x86/v30mz` | lib | `relift-guest`, `relift-ir` | NEC V30MZ (WonderSwan) decoder, lifter to `relift-ir` over the templates generated from the V30MZ Sail model (every one-byte opcode with its prefixes, the interrupt entries and the clock of every bus and port access) and the `Frontend` for the C emitter; no guest uses it yet | 2 |
| `relift-cpu-x86-v30mz-gen` | `cpus/x86/v30mz/gen` | bin | `relift-cpu-x86-v30mz`, `relift-sail` | Generates the lifting templates of a 16-bit x86 variant (`cpus/x86/v30mz/src/lift/generated/v30mz.rs` for the V30MZ) from our Sail base `cpus/x86/v30mz/sail/x86-16.sail` and the variant's overlays: the cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-z80` | `cpus/z80` | lib | `relift-guest`, `relift-ir` | Z80 (NMOS) decoder, lifter to `relift-ir` over the templates generated from the Z80 Sail model (every page, the interrupt entries, port intrinsics and the T-state of every bus access) and the `Frontend` for the C emitter; no guest uses it yet | 2 |
| `relift-cpu-z80-analyze` | `cpus/z80/analyze` | lib | `relift-cpu-z80`, `relift-ir` |  | 2 |
| `relift-cpu-z80-gen` | `cpus/z80/gen` | bin | `relift-cache`, `relift-cpu-z80`, `relift-sail` | Generates the Z80 lifting templates (`cpus/z80/src/lift/generated.rs`) from our Sail model `cpus/z80/sail/z80.sail`: the Z80 cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-diff` | `core/diff` | lib |  | The wire protocol, page cache and comparison of `relift diff`: one guest function run in a reference engine from a live process's state and compared with the lifted code's registers and pages; no CPU | 0 |
| `relift-discover` | `core/discover` | lib | `relift-ir` | Build-time code discovery over abstract values of the lifted IR, generic over a CPU and its memory map: frames with constant contexts, ROM tables, pushed returns, RAM code pointers and halt stops | 2 |
| `relift-diskimg` | `core/diskimg` | lib, bin |  | Floppy and hard disk image formats as one track and sector model: D88, D77, FDI, HDM, NFD, 2D, DIM, XDF, raw IMG, DSK and Extended DSK floppies, HDI, NHD, THD and raw hard disks, each with a lossless writer, and the runtime's RLFLOPPY track file; reads bytes only | 0 |
| `relift-dreamcast-analyze` | `guests/dreamcast/analyze` | lib | `relift-cpu-sh`, `relift-discover`, `relift-ir` | Build-time Dreamcast boot ROM code discovery: SH-4 code from the reset vector over abstract values of the lifted IR, the code the ROM copies to RAM recovered by running its writers, the device registers it touches and what it does with the GD-ROM reply to SPI 0x71 | 2 |
| `relift-dreamcast-formats` | `guests/dreamcast/formats` | lib |  | Dreamcast disc and boot formats: GDI and cue sheets, raw and cooked sectors, the GD-ROM address map, ISO9660, the IP.BIN meta area, the boot program with MIL-CD descrambling, and SH-4 ELF; reads bytes only | 2 |
| `relift-emit` | `core/emit` | lib | `relift-guest`, `relift-ir`, `relift-proc` | IR to C, shards, `#line` and listings, memory strategy per host target | 2 |
| `relift-emit-check` | `core/emit-check` | lib | `relift-ir` | Seeded differential test support for the C and WebAssembly emitters | 1 |
| `relift-emit-wasm` | `core/emit-wasm` | lib | `relift-guest`, `relift-ir` | IR to WebAssembly modules that share one memory and one funcref table (`docs/abi.md` section 15); not linked by `relift` yet; its tests run the modules in wasmtime against the IR interpreter | 2 |
| `relift-enterprise-formats` | `guests/enterprise/formats` | lib |  | Enterprise 64/128 formats: EXOS module headers and files of modules, the relocatable bit stream, and EXDOS FAT12 disk images with their boot sector, root directory and cluster chains; reads bytes only | 2 |
| `relift-enterprise-tools` | `guests/enterprise/tools` | lib, bin | `relift-enterprise-formats` | `relift-epfile`: `info` prints an Enterprise EXOS file's modules or an EXDOS disk's volume and root directory, as text or JSON | 2 |
| `relift-esp32-formats` | `guests/esp32/formats` | lib |  | ESP32 firmware formats: app and bootloader images (segments, checksum, SHA-256, app description), partition tables, otadata and raw flash dumps, synthetic images; reads plain bytes only | 2 |
| `relift-esp32-tools` | `guests/esp32/tools` | lib, bin | `relift-esp32-formats` | `relift-esp32`: `info` prints the kind and parsed fields of an ESP32 app image, bootloader, partition table, flash dump or ELF | 2 |
| `relift-flash` | `guests/flash/guest` | lib | `relift-cpu-avm2`, `relift-emit`, `relift-flash-formats`, `relift-guest`, `relift-ir` | The Flash guest's AVM2 build: every method body of every ABC file in a SWF (and in the SWFs its binary data embeds) verified and lifted by cpus/avm2, emitted as C through relift-emit, with one method table per ABC file keyed by the SHA-256 of its bytes and a named stop for each method that does not lift; not wired into relift yet | 2 |
| `relift-flash-formats` | `guests/flash/formats` | lib |  | The Flash SWF format over Ruffle's swf crate: the header, the code units relift lifts (AVM1 action blocks with their owner, ABC files), embedded SWFs, imports and the census of features that load code at run time; reads bytes only | 2 |
| `relift-fmtowns-formats` | `guests/fmtowns/formats` | lib | `relift-cdimage` | FM Towns disc import: CUE/BIN, ISO and CloneCD (CCD/IMG/SUB) readers with the track table, the IPL sector, the ISO 9660 tree, and DOS MZ, Phar Lap MP and P3 executable headers with a disc inventory; reads bytes only | 2 |
| `relift-fmtowns-tools` | `guests/fmtowns/tools` | bin | `relift-cache`, `relift-fmtowns-formats` | `relift-fmtowns`: prints an FM Towns disc's format, tracks, IPL and volume as text or JSON, lists and extracts its ISO 9660 files, dumps executable headers and inventories the executables on the disc | 2 |
| `relift-gb` | `guests/gb/guest` | lib | `relift-cpu-sm83`, `relift-emit`, `relift-gb-analyze`, `relift-gb-formats`, `relift-guest`, `relift-ir` | The Game Boy guest: the exact-mode SM83 frontend (every access through the device library, a sync point after every instruction, `EI`, `DI`, `HALT` and `STOP` on the library's CPU) and a ROM lifted into one unit per bank, with `program.c` | 2 |
| `relift-gb-analyze` | `guests/gb/analyze` | lib | `relift-cpu-sm83`, `relift-gb-formats`, `relift-proc` | Function discovery across mapper banks: code locations are (bank, address), bank-register writes are tracked along paths, bank-switch trampolines are found and resolved at their call sites, pointers stored in RAM and jump tables in ROM are followed along proven load and store paths, a computed jump that depends on one entry register is resolved by running the function for each of its 256 values, jumps into RAM are reported; decode and control flow only | 2 |
| `relift-gb-formats` | `guests/gb/formats` | lib |  | Game Boy and Game Boy Color cartridge format: header, mapper kinds, ROM and RAM size codes, both checksums, bank layout; no dependencies | 2 |
| `relift-gb-stage` | `guests/gb/stage` | lib | `relift-cache`, `relift-emit`, `relift-gb`, `relift-gb-analyze`, `relift-gb-formats`, `relift-info`, `relift-input`, `relift-proc`, `relift-progress`, `relift-stage` | The Game Boy and Game Boy Color stage of the `relift` command: the import of a cartridge ROM, the native and `wasm32-wasip1` builds with discovery, the learned file, ROM-hack patches, hook mods and the device library, and the run | 2 |
| `relift-gb-tools` | `guests/gb/tools` | lib, bin | `relift-cpu-sm83`, `relift-gb`, `relift-gb-analyze`, `relift-gb-formats`, `relift-guest`, `relift-ir` | `relift-gbrom`: prints a ROM's header as text or JSON and validates logo, checksums and size; `functions` runs `relift-gb-analyze`; `ir` prints the IR of SM83 instructions | 2 |
| `relift-gba` | `guests/gba/guest` | lib | `relift-cpu-arm32`, `relift-discover`, `relift-emit`, `relift-gba-analyze`, `relift-guest`, `relift-ir` | The Game Boy Advance guest: the ARMv4T frontend (every access through the machine's bus, fetch and refill costs, SWI as a trap, a sync point after every instruction), and a ROM, discovered by `relift-gba-analyze`, lifted into one unit with its RAM copies, with `program.c` | 2 |
| `relift-gba-analyze` | `guests/gba/analyze` | lib | `relift-cpu-arm32`, `relift-cpu-arm32-analyze`, `relift-gba-formats` | Game Boy Advance function discovery: `relift-cpu-arm32-analyze` with the GBA memory map, cartridge ROM mirrors, IRQ vector, BIOS calls (`CpuSet`, `CpuFastSet`, resets) and DMA, from the reset entry or a multiboot image in work RAM | 2 |
| `relift-gba-formats` | `guests/gba/formats` | lib |  | Game Boy Advance cartridge format: header, complement check, logo hash, size and mirror rules with the open-bus read, save library strings, the multiboot entry; reads bytes only | 2 |
| `relift-gba-stage` | `guests/gba/stage` | lib | `relift-cache`, `relift-emit`, `relift-gba`, `relift-gba-analyze`, `relift-gba-formats`, `relift-info`, `relift-input`, `relift-proc`, `relift-progress`, `relift-stage` | The Game Boy Advance stage of the `relift` command: the import of a cartridge ROM, the native and `wasm32-wasip1` builds with discovery, hook mods and ROM patches, the run, and the cartridge's identity and save | 2 |
| `relift-gba-tools` | `guests/gba/tools` | lib, bin | `relift-gba-analyze`, `relift-gba-formats` | `relift-gbarom`: prints a ROM header as text or JSON, validates logo hash, complement and size, lists the save library strings and the multiboot entry; `functions` runs `relift-gba-analyze`, as a cartridge or with `--multiboot` from work RAM | 2 |
| `relift-gc` | `guests/gc/guest` | lib | `relift-analyze`, `relift-cache`, `relift-cpu-ppc`, `relift-emit`, `relift-gc-formats`, `relift-gpu-flipper`, `relift-guest`, `relift-ir`, `relift-liftcache` | The GameCube guest: the Gekko frontend for the runtime's GameCube layer (plain memory in MEM1's cached window, every other access through the machine), HLE boot of a DOL into MEM1 as the IPL leaves it, a bus for the IR interpreter with MEM1 and the IPL chip's debug UART on EXI channel 0, and the build-time boot trace that lifts the code a DOL's start-up writes to the exception vectors at its destination | 2 |
| `relift-gc-formats` | `guests/gc/formats` | lib |  | GameCube and Wii executable formats: the DOL (text and data sections, BSS, entry); reads bytes only | 2 |
| `relift-gc-stage` | `guests/gc/stage` | lib | `relift-cache`, `relift-gc`, `relift-gc-formats`, `relift-guest`, `relift-liftcache`, `relift-proc`, `relift-progress`, `relift-stage` | The GameCube and Wii stage of the `relift` command: the import of a disc image or decrypted Wii partition with the Wii DSP coefficient table, the build of the DOL, apploader and modules with the Flipper command processor, and the run | 2 |
| `relift-genesis` | `guests/genesis/guest` | lib | `relift-cpu-m68k`, `relift-cpu-z80`, `relift-emit`, `relift-genesis-analyze`, `relift-guest`, `relift-ir` | Ahead-of-time Genesis code for the cartridge and recovered Z80 uploads. | 2 |
| `relift-genesis-analyze` | `guests/genesis/analyze` | lib | `relift-cpu-m68k`, `relift-cpu-z80`, `relift-discover`, `relift-genesis-formats`, `relift-ir` | Build-time Mega Drive and Genesis code discovery: 68000 code from the vectors over abstract values of the lifted IR (tables, pushed returns, RAM code pointers, halt stops), the Z80 driver images the 68000 uploads, recovered by running the writers, and Z80 discovery over them | 2 |
| `relift-genesis-formats` | `guests/genesis/formats` | lib |  | Genesis and Mega Drive cartridge format: raw and interleaved .smd images, the $100-$1FF header with its checksum, system detection (Genesis or 32X), the SRAM and EEPROM descriptor, region field, a static mapper guess; reads bytes only | 2 |
| `relift-genesis-stage` | `guests/genesis/stage` | lib | `relift-cache`, `relift-emit`, `relift-genesis`, `relift-genesis-formats`, `relift-guest`, `relift-input`, `relift-proc`, `relift-progress`, `relift-stage` | Genesis cartridge import and static dual-CPU builds for native and browser hosts | 2 |
| `relift-genesis-tools` | `guests/genesis/tools` | lib, bin | `relift-cache`, `relift-genesis-analyze`, `relift-genesis-formats` | `relift-mdrom`: `info` prints a Genesis or Mega Drive ROM's container, header, checksum, system, region and mapper guess as text or JSON; `functions` runs `relift-genesis-analyze` (68000 code, Z80 driver images) | 2 |
| `relift-gpu-amdgpu` | `gpus/amdgpu` | lib | `relift-gpu-nv`, `relift-gpu-softfloat` | AMD GCN and RDNA shader microcode: per-generation ISA tables generated from a neutral table (RDNA 2 from AMD's machine-readable ISA XML), decoder, a disassembler in LLVM's spelling and lowering to SPIR-V | 2 |
| `relift-gpu-apigen` | `gpus/apigen` | lib, bin | `relift-cache` | `relift-vkgen`: generates the GPU-API forwarding C (Vulkan for AArch64 and i386 guests, OpenGL, GLX and EGL for i386) from the pinned Khronos registries; nothing depends on it | 2 |
| `relift-gpu-flipper` | `gpus/flipper` | lib | `relift-gpu-nv` | The GameCube's Flipper and the Wii's Hollywood GPU: its command stream decoded into register loads and draws | 2 |
| `relift-gpu-latte` | `gpus/latte` | lib |  | The Wii U GPU (Latte, an AMD R7xx part): its register table from AMD's public R6xx/R7xx 3D register guide, and GX2 surface sizes and tiling | 2 |
| `relift-gpu-nv` | `gpus/nv` | lib | `relift-gpu-softfloat` | What the NVIDIA shader front ends share: decoded instructions with nvdisasm's text form, programs, and the translator from them to SPIR-V | 2 |
| `relift-gpu-nv40` | `gpus/nv40` | lib | `relift-gpu-nv` | NVIDIA NV40-family (PS3 RSX) vertex and fragment program microcode: decoder, listing, RSXS (.vpo/.fpo) container parser and translation to SPIR-V | 2 |
| `relift-gpu-pica` | `gpus/pica` | lib | `relift-gpu-nv` | DMP PICA200 (Nintendo 3DS) GPU: shader opcode tables from 3dbrew, decoder, picasso-style listing, SHBIN (DVLB/DVLP/DVLE) parser and vertex shaders to SPIR-V with exact 24-bit float arithmetic; the internal registers of texturing and the fragment stage, the texture combiners, fog, alpha test and fragment lighting as SPIR-V, the output merger as Vulkan state with a Rust reference, and the texture and framebuffer formats (Morton tiles, ETC1/ETC1A4) | 2 |
| `relift-gpu-r700` | `gpus/r700` | lib | `relift-gpu-nv` | AMD R600/R700 (Wii U Latte) shader microcode: ISA tables from AMD's R700-Family ISA document, decoder, GX2-style listing, GFD (.gsh) parser and translation to SPIR-V | 2 |
| `relift-gpu-sm53` | `gpus/sm53` | lib | `relift-gpu-nv` | NVIDIA SM53 (Maxwell GM20B, Switch) SASS: NVN programs, bundles and instruction forms; patterns from Ryujinx and envytools (MIT) | 2 |
| `relift-gpu-sm86` | `gpus/sm86` | lib | `relift-gpu-nv` | NVIDIA SM86 (Ampere, Switch 2) SASS decoder into relift-gpu-nv instructions with nvdisasm's text form; field positions from Mesa NAK (MIT) | 2 |
| `relift-gpu-softfloat` | `gpus/softfloat` | lib |  | Integer emitters for exact GPU floating-point arithmetic | 2 |
| `relift-gpu-spvi` | `gpus/spvi` | lib |  | A small SPIR-V interpreter for the compute programs relift's GPU translator emits: the known-answer tests and GPU replay run translations on the CPU with it | 2 |
| `relift-gpu-table` | `gpus/table` | lib | `relift-cache`, `relift-gpu-nv`, `relift-gpu-sm53`, `relift-gpu-sm86`, `relift-proc` | A Switch game's shader table: translates its recorded SM86 (Switch 2) or SM53 (Switch 1) programs for one device's capabilities into the tables the runtime reads, with the translator stamp; shared by relift and the on-device translator | 2 |
| `relift-gpu-xenos` | `gpus/xenos` | lib |  | ATI Xenos (Xbox 360 GPU) shader microcode: opcode tables, decoder, disassembly and reference interpreter | 2 |
| `relift-guest` | `core/guest` | lib | `relift-ir` | The guest contract and vocabulary, including the `Naming` trait a guest implements for its symbol scheme | 1 |
| `relift-http` | `core/http` | lib |  | Native HTTP client for relift downloads | 0 |
| `relift-info` | `core/info` | lib |  | The self-description of a built binary: the `--relift-info` JSON document in sections (identity, needs, settings, input, mods, save), its embedding in the binary and its reader; read by `relift info` and by launchers | 0 |
| `relift-input` | `core/input` | lib | `relift-info` | The input model: ports, controls, `bind.<port>.<control>` bindings, extra ports from `relift.toml` or a mod, the self-description `input` section and the C port declarations | 2 |
| `relift-intv` | `guests/intv/guest` | lib | `relift-cpu-cp1610`, `relift-emit`, `relift-guest`, `relift-intv-analyze`, `relift-ir` | Intellivision guest: the CP1610 frontend under the console's map and the lifted units of a cartridge's code (the system ROM when given and every cartridge instruction discovery found, through the pages and banks it reached, as one unit with every instruction a dispatch entry, the interrupt and reset entries as another) | 2 |
| `relift-intv-analyze` | `guests/intv/analyze` | lib | `relift-cpu-cp1610`, `relift-discover`, `relift-intv-formats`, `relift-ir` | Intellivision code discovery over the lifted CP1610 IR: constant values of registers, written words and stack slots from the system ROM's reset and interrupt entries (when the user gives one), the cartridge header's start address and code after the title, and the ISR addresses written to $100/$101, through the cartridge map with Mattel page flips and Intellicart banks a path selects; calls return only where the callee's link register leads, so inline argument words are never code; reports misses, never interprets | 2 |
| `relift-intv-formats` | `guests/intv/formats` | lib |  | Intellivision cartridge formats: BIN with or without a CFG (mapping, PAGE, preload, memattr, bankswitch, vars), Intellicart and CC3 .ROM with its access and fine tables, CRC-16 checks and metadata tags, and LUIGI with its tables, packed data hunks and metadata, all read into one memory map with the ECS, Intellivoice and JLP flags; reads bytes only and refuses encrypted LUIGI | 2 |
| `relift-intv-tools` | `guests/intv/tools` | lib, bin | `relift-intv-formats` | `relift-intvrom`: `info` prints an Intellivision cartridge's format, memory map, pages, bankswitched windows, RAM, features and notes as text or JSON | 2 |
| `relift-ios` | `guests/ios/guest` | lib | `relift-ios-formats`, `relift-macos`, `relift-macos-formats`, `relift-objfile` | The iOS guest: an iOS or Mac Catalyst app's image closure over the macOS shared cache, /System/iOSSupport and the app's embedded frameworks | 2 |
| `relift-ios-formats` | `guests/ios/formats` | lib | `relift-objfile` | iOS and iPadOS app files for the iOS guest: an IPA or extracted .app, its Info.plist, embedded frameworks and the Mach-O platform and encryption checks | 2 |
| `relift-ios-stage` | `guests/ios/stage` | lib | `relift-cache`, `relift-guest`, `relift-ios`, `relift-ios-formats`, `relift-macos`, `relift-macos-stage`, `relift-objfile`, `relift-progress`, `relift-stage` | The iOS stage of the command: import of an iOS or iPadOS app (an IPA, an extracted app folder or a Mach-O file) with the player's macOS shared cache, over the stage contract, and lift and link with the macOS stage | 2 |
| `relift-ir` | `core/ir` | lib |  | Guest-neutral IR: values, ops, explicit flags, memory ops with width, endianness and ordering; cycle ticks, I/O accesses, sync points and code banks for hardware-register guests | 0 |
| `relift-jaguar-formats` | `guests/jaguar/formats` | lib |  | Atari Jaguar image format: cartridge ROM at $800000 with entry and header area, DRI ABS and COFF homebrew executables, raw binaries with a load address; reads bytes only | 2 |
| `relift-jaguar-tools` | `guests/jaguar/tools` | lib, bin | `relift-jaguar-formats` | `relift-jagrom`: `info` prints an image's layout, headers and regions as text or JSON | 2 |
| `relift-java` | `guests/java/guest` | lib | `relift-cpu-jvm`, `relift-discover`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-java-formats`, `relift-jlink` | The Java ME guest's build-time linker: the closed class table, instance and static layouts, vtables, itables and string table of the shared Java object model, every method lifted by cpus/jvm with no interpreter fallback, emitted as C with the program's tables for runtime/cpus/jvm | 2 |
| `relift-java-formats` | `guests/java/formats` | lib |  | Java ME guest formats, read from bytes: the JAR zip container, JAR manifests and MIDP application descriptors (JAD), MIDlet suite attributes, class files (versions 45 to 49, with Code and the CLDC StackMap) and the inventory of a MIDlet suite; never verifies signatures | 2 |
| `relift-java-stage` | `guests/java/stage` | lib | `relift-cache`, `relift-guest`, `relift-input`, `relift-java`, `relift-java-formats`, `relift-proc`, `relift-progress`, `relift-stage` | The Java ME stage of the `relift` command: the import of a MIDlet suite (JAR with an optional JAD), the build of a native program from its classes and the bootstrap class library, every method lifted, with the runtime's core, object model and JVM layers, and the headless run of its first MIDlet | 2 |
| `relift-jlink` | `core/jlink` | lib |  | The build-time linker of the shared Java object model, for every Java bytecode guest: the closed class table, instance and static layouts, vtables, itables, method addresses, string and linkage-name tables from a format-neutral input per class, and the program's tables as C data for runtime/cpus/jobj | 0 |
| `relift-keyguard` | `relift/keyguard` | bin | `relift-proc` | Checks distribution files for forbidden Wii common-key fingerprints | 3 |
| `relift-liftcache` | `core/liftcache` | lib | `relift-analyze`, `relift-cache`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-proc` | What the analyzer and the emitter made, kept between builds for every guest: per-module outlines and the emit store | 2 |
| `relift-linux` | `guests/linux/guest` | lib | `relift-analyze`, `relift-cpu-arm32`, `relift-cpu-arm64`, `relift-cpu-mips`, `relift-cpu-ppc`, `relift-cpu-riscv`, `relift-cpu-x86`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-liftcache`, `relift-objfile`, `relift-proc` | The Linux guest: static and dynamically linked aarch64, i386 and x86-64 ELF programs and static 32-bit PowerPC and Arm EABI (armel) ones over `relift-objfile`, `relift-cpu-arm64`, `relift-cpu-x86`, `relift-cpu-ppc` and `relift-cpu-arm32` | 2 |
| `relift-linux-stage` | `guests/linux/stage` | lib | `relift-analyze`, `relift-cache`, `relift-cpu-arm64`, `relift-cpu-x86`, `relift-emit`, `relift-guest`, `relift-info`, `relift-liftcache`, `relift-linux`, `relift-objfile`, `relift-proc`, `relift-progress`, `relift-rtcode`, `relift-stage` | The Linux stage of the `relift` command: the import of an ELF program with its interpreter, libraries and data from a sysroot, the build of the program for this host or a cross target, its wasm32-wasip1 command, and the run | 2 |
| `relift-linux-thunkgen` | `guests/linux/thunkgen` | lib, bin | `relift-cache`, `relift-proc` | `relift-thunkgen`: generates the thunks that let lifted i386 Linux programs call the host's 64-bit libraries, from headers or API registries; standalone (nothing depends on it) | 2 |
| `relift-lynx-formats` | `guests/lynx/formats` | lib |  | Atari Lynx cartridge format: the `.lnx` header, headerless `.lyx` images by size, BLL homebrew `.o`/`.com` programs, and the located (never decrypted) boot loader block; reads bytes only | 2 |
| `relift-lynx-tools` | `guests/lynx/tools` | lib, bin | `relift-lynx-formats` | `relift-lynxrom`: `info` prints an image's layout, headers and regions as text or JSON | 2 |
| `relift-mac68k-formats` | `guests/mac68k/formats` | lib |  | Classic Macintosh (68k) containers and volumes: Disk Copy 4.2, DART, MacBinary, AppleSingle/Double, BinHex, Apple Partition Map, MFS and HFS, resource forks, CODE segments, boot blocks, vers and SIZE, ROM identification; reads bytes only | 2 |
| `relift-mac68k-tools` | `guests/mac68k/tools` | lib, bin | `relift-mac68k-formats` | `relift-mac68k`: `info`, `files`, `rsrc` and `code` read classic Macintosh images, files, resources and code segments as text or JSON | 2 |
| `relift-macos` | `guests/macos/guest` | lib | `relift-analyze`, `relift-cpu-arm64`, `relift-cpu-x86`, `relift-emit`, `relift-guest`, `relift-macos-formats`, `relift-objfile`, `relift-proc` | The macOS guest: Mach-O programs and the shared-cache images they load, lifted over `relift-objfile`, `relift-macos-formats` and the ARM64 and x86-64 frontends | 2 |
| `relift-macos-formats` | `guests/macos/formats` | lib | `relift-objfile` | macOS file formats beyond Mach-O itself: the dyld shared cache and its subcaches, slide info and the images inside | 2 |
| `relift-macos-stage` | `guests/macos/stage` | lib | `relift-analyze`, `relift-cache`, `relift-cpu-arm64`, `relift-emit`, `relift-guest`, `relift-info`, `relift-macos`, `relift-macos-formats`, `relift-objfile`, `relift-proc`, `relift-progress`, `relift-stage` | The macOS stage of the `relift` command: the import of an arm64 or x86_64 Mach-O program with the player's dyld shared cache, the build of the program, the cache's dyld and the images it reaches, and the run; its sysroot opening and build are shared with the iOS stage | 2 |
| `relift-macppc-formats` | `guests/macppc/formats` | lib |  | PowerPC Macintosh file formats: PEF containers (sections, pattern-initialized data, loader imports, relocations run to fixups, hashed exports), the 'cfrg' code fragment resource, data-fork containers, Old World ROM identification, the New World 'Mac OS ROM' boot script and parcels, and HFS+ and HFSX volumes (catalog, extents overflow, forks, hard links, HFS wrapper); reads bytes only | 2 |
| `relift-macppc-tools` | `guests/macppc/tools` | lib, bin | `relift-macppc-formats` | `relift-macppcrom`: `info` prints a PEF container, `cfrg` resource, Old World ROM or New World `Mac OS ROM` file as text or JSON; `hfsplus info`, `ls` and `cat` read an HFS+ or HFSX volume | 2 |
| `relift-manifest` | `core/manifest` | lib |  | `relift.toml` types: core keys plus a guest-owned section | 2 |
| `relift-n64` | `guests/n64/guest` | lib | `relift-cpu-mips`, `relift-cpu-rsp`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-n64-analyze`, `relift-n64-formats` | The Nintendo 64 guest: the VR4300 frontend for the runtime's N64 layer (RDRAM as plain memory and every other address through the machine, a conditional device access leaving through its guard, a cycle per instruction and a sync point after every block, calls that open host frames, Count reads, CP0 writes applied at the sync point, `ERET` through the runtime), and a ROM, discovered by `relift-n64-analyze`, lifted into one unit per segment linked in RDRAM with `program.c`, which lists every code run with its source, link address and hash for the runtime to bind | 2 |
| `relift-n64-analyze` | `guests/n64/analyze` | lib | `relift-cpu-mips`, `relift-cpu-rsp`, `relift-discover`, `relift-ir`, `relift-n64-formats` | Code discovery for VR4300 code: runs the lifted IR of each instruction (a branch with its delay slot) over abstract values from the boot code in DMEM and the entry the boot variant computes (or the segments of an ELF image an unknown boot code loads), the exception vectors and trampolines; follows calls, returns through the entry `ra`, tail calls, `ERET` to `EPC`, bounded jump and call tables and stored code addresses; tracks the PI and SP DMA registers along paths and through callee summaries, maps each constant PI DMA's cartridge bytes, and the words a constant copy loop moves, at their RDRAM address and runs again to a fixed point; scans the ROM and its Yay0, Yaz0 and MIO0 streams for dense code regions, links each at the address its own `JAL` targets vote for, roots frame allocations and the words after returns, and sweeps well-supported regions; reports code units keyed by source offset, link address and a hash with relocation fields cleared, function entries, unknown targets and RSP images (SP DMA uploads and RSP code by its vector instructions) | 2 |
| `relift-n64-formats` | `guests/n64/formats` | lib |  | Nintendo 64 cartridge format: the three byte orders and normalization to big-endian, the 0x40-byte header, the boot variant named by a CRC-32 of the boot code area (hashed here), CRC1/CRC2, Yay0, Yaz0 and MIO0 decoders and a scan for their streams; reads bytes only | 2 |
| `relift-n64-stage` | `guests/n64/stage` | lib | `relift-build`, `relift-cache`, `relift-emit`, `relift-info`, `relift-input`, `relift-n64`, `relift-n64-analyze`, `relift-n64-formats`, `relift-proc`, `relift-progress`, `relift-stage` | The Nintendo 64 stage of the `relift` command: the import of a cartridge ROM or 64DD disk, the native and `wasm32-wasip1` builds of the lifted CPU and RSP code with parallel-rdp and the picture settings, and the run | 2 |
| `relift-n64-tools` | `guests/n64/tools` | lib, bin | `relift-cache`, `relift-guest`, `relift-ir`, `relift-n64`, `relift-n64-analyze`, `relift-n64-formats` | `relift-n64rom`: `info` prints byte order, header, boot variant and checksum check as text or JSON, `streams` lists the compressed streams, `normalize` writes a big-endian image, `functions` runs `relift-n64-analyze`, `ir` prints the IR of MIPS and RSP words | 2 |
| `relift-names` | `core/names` | lib | `relift-guest` | Guest symbol names as host names: Itanium names remangled into `guest::<module>`, the address fallback, and the reverse map | 2 |
| `relift-native` | `core/native` | lib |  | Native execution's build-time patch table, for any guest and host of the same ISA: trap sites, the island of stubs beside a module, and the C a build links | 0 |
| `relift-nds` | `guests/nds/guest` | lib | `relift-cpu-arm32`, `relift-discover`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-nds-analyze`, `relift-nds-formats` | The Nintendo DS guest: the frontend of both CPUs over `relift-cpu-arm32` | 2 |
| `relift-nds-analyze` | `guests/nds/analyze` | lib | `relift-cpu-arm32-analyze`, `relift-nds-formats` | Nintendo DS function discovery: `relift-cpu-arm32-analyze` with the ARM9 (ARMv5TE) and ARM7 (ARMv4T) memory maps, BIOS calls, DMA and IRQ slots; one run per unit (each static binary with its code autoload blocks, each overlay, known by id and content hash, over its processor's static binary), calls into other overlays taken to return, and calls between units fed back as entries until no new one appears | 2 |
| `relift-nds-formats` | `guests/nds/formats` | lib |  | Nintendo DS cartridge format: header with its CRC16s and logo hash, the SDK module parameters (ARM9 footer, marker words, the ARM7 literal-pool search), the DSi extended header, BLZ compression, static binaries with their autoload blocks, overlay tables and overlay files, file allocation and name tables; decrypted images only, reads bytes only | 2 |
| `relift-nds-stage` | `guests/nds/stage` | lib | `relift-cache`, `relift-cpu-teak-frontend`, `relift-emit`, `relift-info`, `relift-input`, `relift-nds`, `relift-nds-analyze`, `relift-nds-formats`, `relift-proc`, `relift-progress`, `relift-stage` | The Nintendo DS stage of the `relift` command: the import of a decrypted cartridge image, the native and `wasm32-wasip1` builds of both processors' units with discovery, hook mods and Slot-1 initializers, the run, and the cartridge's identity and icon | 2 |
| `relift-nds-tools` | `guests/nds/tools` | lib, bin | `relift-cache`, `relift-nds-analyze`, `relift-nds-formats` | `relift-ndsrom`: `header` prints the header as text or JSON with its checks, `units` lists and hashes every decompressed static, autoload and overlay unit, `extract` writes them with a `units.json`, `files` lists the file system, `functions` finds the functions of every unit with `relift-nds-analyze` and writes a report per unit | 2 |
| `relift-neogeo-formats` | `guests/neogeo/formats` | lib |  | Neo Geo cartridge sets (TerraOnion .neo container and loose P/S/M1/V/C files, P byte order, refusal of encrypted sets) and Neo Geo CD (cue sheet, ISO 9660, IPL.TXT); decrypted data only, reads bytes only | 2 |
| `relift-neogeo-tools` | `guests/neogeo/tools` | lib, bin | `relift-neogeo-formats` | `relift-neorom`: `info` prints a Neo Geo cartridge set (.neo or a folder of loose ROMs) or a Neo Geo CD (cue sheet) as text or JSON | 2 |
| `relift-nes-formats` | `guests/nes/formats` | lib |  | NES, Famicom and Famicom Disk System image formats: iNES and NES 2.0 headers, UNIF chunks, FDS and QD disk sides, and the iNES mapper table; reads bytes only | 2 |
| `relift-nes-tools` | `guests/nes/tools` | lib, bin | `relift-nes-formats` | `relift-nesrom`: `info` prints an image's header or disk layout, mapper and sizes as text or JSON; `mappers` lists the mapper table | 2 |
| `relift-ngp` | `guests/ngp/guest` | lib | `relift-cpu-tlcs900h`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-ngp-analyze` | Neo Geo Pocket guest: the lifted units of a cartridge (one per flash chip, the interrupt entries and each form of the code in work RAM), their dispatch entries and the program file that runs them on the machine with the BIOS in C | 2 |
| `relift-ngp-analyze` | `guests/ngp/analyze` | lib | `relift-cpu-tlcs900h`, `relift-discover`, `relift-ir` | Neo Geo Pocket code discovery over the lifted TLCS-900/H IR: value sets of registers and memory from the cartridge entry, the user interrupt vectors, the BIOS tables, bounded jump tables and code copied to RAM; reports misses, never interprets | 2 |
| `relift-ngp-formats` | `guests/ngp/formats` | lib |  | Neo Geo Pocket and Pocket Color cartridge format: header, flash sizes and chip split, synthetic images; reads bytes only | 2 |
| `relift-ngp-stage` | `guests/ngp/stage` | lib | `relift-cache`, `relift-emit`, `relift-input`, `relift-ngp`, `relift-ngp-analyze`, `relift-ngp-formats`, `relift-proc`, `relift-progress`, `relift-stage` | The Neo Geo Pocket stage of the `relift` command: the import of a cartridge image, the build of a native program from it with discovery, lifting and the runtime's layers, and the run | 2 |
| `relift-ngp-tools` | `guests/ngp/tools` | lib, bin | `relift-ngp-formats` | `relift-ngprom`: `info` prints a Neo Geo Pocket cartridge's header and flash layout as text or JSON | 2 |
| `relift-objfile` | `core/objfile` | lib |  | Executable and library file formats (ELF now, PE and Mach-O later): segments, sections, symbols, relocations, dynamic tags, entry, TLS, unwind tables and the code addresses a file names | 1 |
| `relift-odyssey2` | `guests/odyssey2/guest` | lib | `relift-cpu-mcs48`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-odyssey2-analyze`, `relift-odyssey2-formats` | Odyssey 2 / Videopac guest: the MCS-48 frontend under the console's map, the lifted units of a console's code (the BIOS and cartridge pages as one unit, the external and timer interrupt entries as another) and the program file that runs them on the runtime's Odyssey 2 layer | 2 |
| `relift-odyssey2-analyze` | `guests/odyssey2/analyze` | lib | `relift-cpu-mcs48`, `relift-discover`, `relift-ir`, `relift-odyssey2-formats` | Odyssey 2 / Videopac code discovery over the lifted MCS-48 IR: constant values of registers, internal RAM, P1 and the A11 latch from the reset vector and both interrupt vectors through the BIOS and the cartridge windows as one program space, with the page P1 or the latch selects; calls, returns, JMPP and MOVP tables at known pages; reports misses, never interprets | 2 |
| `relift-odyssey2-formats` | `guests/odyssey2/formats` | lib |  | Odyssey 2 / Videopac cartridge format: no header, the board (standard 2 KiB pages on P1, 3 KiB pages, the Videopac+ latch board, the P2 data board) from the image size, an override and an ambiguity report, the 1 KiB 8048 BIOS and 512-byte 8244 character ROM size checks; reads bytes only | 2 |
| `relift-odyssey2-stage` | `guests/odyssey2/stage` | lib | `relift-cache`, `relift-emit`, `relift-input`, `relift-odyssey2`, `relift-odyssey2-analyze`, `relift-odyssey2-formats`, `relift-proc`, `relift-progress`, `relift-stage` | The Odyssey 2 / Videopac stage of the `relift` command: the import of a cartridge image with its board, the build of a native program from it and the user's BIOS and character ROM with discovery, lifting and the runtime's layers, and the run | 2 |
| `relift-odyssey2-tools` | `guests/odyssey2/tools` | lib, bin | `relift-odyssey2-formats` | `relift-odyssey2rom`: `info` prints a Odyssey 2 / Videopac cartridge's size, board, pages or RAM and the reasons and alternatives behind the choice as text or JSON; `bios` checks a user-supplied BIOS image's size | 2 |
| `relift-orbis` | `guests/orbis/guest` | lib | `relift-analyze`, `relift-cpu-x86`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-liftcache`, `relift-objfile`, `relift-orbis-formats` | The PlayStation 4 and PlayStation 5 guest: a decrypted Sony ELF (eboot or PRX, plain or in a fake SELF) as a program image (loaded segments, relocations applied, entry, init and fini arrays, exports, unwind table, system library imports by NID) lifted over the x86-64 frontend into C | 2 |
| `relift-orbis-formats` | `guests/orbis/formats` | lib |  | PlayStation 4 and PlayStation 5 file formats: decrypted Sony ELF64 executables and modules with their Sony segments, dynamic library data, NID imports and exports, relocations and process parameters, PS4 and PS5 fake SELF unwrapping (encrypted ones refused), param.sfo and param.json; reads bytes only | 2 |
| `relift-orbis-stage` | `guests/orbis/stage` | lib | `relift-cache`, `relift-emit`, `relift-gpu-amdgpu`, `relift-guest`, `relift-info`, `relift-input`, `relift-orbis`, `relift-orbis-formats`, `relift-proc`, `relift-progress`, `relift-stage` | Import, build and run decrypted PS4 and PS5 executables | 2 |
| `relift-palm-analyze` | `guests/palm/analyze` | lib | `relift-cpu-arm32-analyze`, `relift-cpu-m68k`, `relift-discover`, `relift-ir`, `relift-palm-formats` | Build-time Palm OS code discovery: 68k code segments from code 1 and the code 0 jump table over constant values of the lifted IR (jump table calls, PC-relative switch tables, callbacks passed to system traps, library dispatch tables), trap call sites by trap word, and ARMC/armc PNOlets through relift-cpu-arm32-analyze | 2 |
| `relift-palm-formats` | `guests/palm/formats` | lib |  | Palm OS database files: PDB, PRC and PQA headers, attributes, record and resource lists, app info, categories, dates and the 68k app resources (code 0, data 0, pref), bitmap families and fonts; reads bytes only | 2 |
| `relift-palm-tools` | `guests/palm/tools` | lib, bin | `relift-cache`, `relift-palm-analyze`, `relift-palm-formats` | `relift-palmdb`: `info`, `records`, `resources`, `code`, `bitmaps` and `fonts` print a Palm OS database's header, entries, 68k app resources, bitmap families and fonts as text or JSON; `functions` prints discovered code; `bitmap` writes one bitmap as a PNG | 2 |
| `relift-patch` | `core/patch` | lib |  | Binary patch formats IPS, IPS32, UPS and BPS applied to a byte image, with the ranges each patch wrote | 0 |
| `relift-pc98-formats` | `guests/pc98/formats` | lib | `relift-diskimg` | PC-98 disk and file formats on top of relift-diskimg: boot sector and partition table, FAT12 and FAT16 read-only volumes with NEC 2HD geometry, MZ EXE and COM headers, and FONT.ROM and font.bmp layout validation; reads bytes only | 2 |
| `relift-pc98-tools` | `guests/pc98/tools` | lib, bin | `relift-diskimg`, `relift-pc98-formats` | `relift-pc98disk`: `info`, `ls`, `cat`, `exe` and `font` print a PC-98 disk image's layout, partitions and BPB, list and extract FAT files, and show MZ, COM and font ROM headers as text or JSON | 2 |
| `relift-pce` | `guests/pce/guest` | lib | `relift-cpu-mos6502`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-pce-analyze`, `relift-pce-formats` | PC Engine and SuperGrafx guest: the HuC6280 frontend under the console's physical map, the lifted units of a HuCard's code (one per ROM bank and logical page, and per work RAM page and contents, dispatched by the bank the page's MPR shows at run time, and the five interrupt entries) and the program file that runs them on the runtime's PC Engine layer | 2 |
| `relift-pce-analyze` | `guests/pce/analyze` | lib | `relift-cpu-mos6502`, `relift-discover`, `relift-ir`, `relift-pce-formats` | PC Engine and SuperGrafx code discovery over the lifted HuC6280 IR: the eight MPRs tracked per path through TAM, the 21-bit physical address of each instruction with its MPR context, the five interrupt vectors, the Street Fighter II mapper window, bounded jump tables; reports misses, never interprets | 2 |
| `relift-pce-formats` | `guests/pce/formats` | lib |  | PC Engine / TurboGrafx-16 HuCard format: copier header, bit-reversed dumps, size and mirroring layout, the Street Fighter II mapper, SuperGrafx flag, system card size check; reads bytes only | 2 |
| `relift-pce-stage` | `guests/pce/stage` | lib | `relift-cache`, `relift-emit`, `relift-input`, `relift-pce`, `relift-pce-analyze`, `relift-pce-formats`, `relift-proc`, `relift-progress`, `relift-stage` | The PC Engine and SuperGrafx stage of the `relift` command: the import of a HuCard image (copier header and bit order through the formats crate), the build of a native program from it with MPR-aware discovery, lifting and the runtime's layers (no BIOS: a HuCard needs none), and the run | 2 |
| `relift-pce-tools` | `guests/pce/tools` | lib, bin | `relift-pce-formats` | `relift-pcerom`: `info` prints an image's layout, headers and regions as text or JSON | 2 |
| `relift-pcfx-formats` | `guests/pcfx/formats` | lib |  | PC-FX disc import: ISO, BIN/CUE and raw sector readers with the track table and TOC, and the boot record (title, program sectors, load and entry addresses) on the first data track marked PC-FX:Hu_CD-ROM; reads bytes only, CHD is not read | 2 |
| `relift-pcfx-tools` | `guests/pcfx/tools` | lib, bin | `relift-cache`, `relift-pcfx-formats` | `relift-pcfxdisc`: `info` prints a PC-FX disc's tracks and boot record as text or JSON; `program` writes the boot program the record names | 2 |
| `relift-pokemini` | `guests/pokemini/guest` | lib | `relift-cpu-s1c88`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-pokemini-analyze` | Pokémon Mini guest: the S1C88 frontend under the console's map, the lifted units of a cartridge (its code in every bank discovery reached, the exception entries and each form of the code in RAM), their dispatch entries and the program file that runs them on the runtime's Pokémon Mini layer | 2 |
| `relift-pokemini-analyze` | `guests/pokemini/analyze` | lib | `relift-cpu-s1c88`, `relift-discover`, `relift-ir`, `relift-pokemini-formats` | Pokémon Mini code discovery over the lifted S1C88 IR on relift-discover: from the cartridge's vector slots, the code banks through NB and CB as frame context, BIOS calls as HLE boundaries, jump tables and code copied to RAM; reports misses, never interprets | 2 |
| `relift-pokemini-formats` | `guests/pokemini/formats` | lib |  | Pokémon Mini cartridge format: the header at $2100 (marker, reset and interrupt vectors, maker string, game code, title), image size and mirroring, the bus map; synthetic images; reads bytes only | 2 |
| `relift-pokemini-stage` | `guests/pokemini/stage` | lib | `relift-cache`, `relift-emit`, `relift-input`, `relift-pokemini`, `relift-pokemini-analyze`, `relift-pokemini-formats`, `relift-proc`, `relift-progress`, `relift-stage` | The Pokémon Mini stage of the `relift` command: the import of a .min cartridge image checked by its header, the build of a native program from it with discovery that stops on misses, lifting and the runtime's layers, and the run | 2 |
| `relift-pokemini-tools` | `guests/pokemini/tools` | lib, bin | `relift-pokemini-formats` | `relift-minrom`: `info` prints a Pokémon Mini cartridge's header, vector slots and size as text or JSON | 2 |
| `relift-proc` | `core/proc` | lib |  | The one subprocess runner | 0 |
| `relift-progress` | `core/progress` | lib |  | Progress output for `build` and `import`: live lines on a terminal, throttled plain lines elsewhere, color rules (`--color`, `NO_COLOR`, `TERM=dumb`), time from an injected clock | 0 |
| `relift-prompts` | `core/prompts` | lib | `relift-input` | Button prompts for any guest: each controller family's glyph per host input (Kenney's Input Prompts, CC0, and relift's own for what Kenney lacks), the `[prompts]` table of relift.toml, the overlay a run picks from, and font backends that add the glyphs to a game's font | 2 |
| `relift-ps1` | `guests/ps1/guest` | lib | `relift-analyze`, `relift-cpu-mips`, `relift-emit`, `relift-guest`, `relift-ir` | The PlayStation guest: the R3000A frontend for the runtime's PS1 layer (RAM as plain memory and every other address through the machine, exact load delay with twin blocks only where a load leaves a block, calls that open host frames, a sync point after every block) and a PS-EXE lifted by discovery with twins at return addresses and jump-table targets | 2 |
| `relift-ps1-stage` | `guests/ps1/stage` | lib | `relift-analyze`, `relift-cache`, `relift-proc`, `relift-progress`, `relift-ps1`, `relift-stage` | The PlayStation stage of the `relift` command: the import of a PS-EXE or a disc's boot executable, the build of a native program from it with discovery, lifting and the runtime's layers, and the run | 2 |
| `relift-ps2` | `guests/ps2/guest` | lib | `relift-analyze`, `relift-cpu-mips`, `relift-emit`, `relift-guest`, `relift-ir` | The PlayStation 2 guest: the R5900 frontend for the runtime's EE layer (RAM and the scratchpad as plain memory, every other address through the machine, calls that open host frames, the kernel's system calls and exceptions through the runtime) and an EE ELF lifted by discovery | 2 |
| `relift-ps3` | `guests/ps3/guest` | lib | `relift-analyze`, `relift-cpu-ppc`, `relift-cpu-spu`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-ps3-formats` | The PlayStation 3 guest: decrypted PPU programs discovered and lifted to C over relift-ps3-formats and relift-cpu-ppc (the Cell PPE), and an SDK sample run on the IR interpreter | 2 |
| `relift-ps3-formats` | `guests/ps3/formats` | lib |  | PlayStation 3 executable format: decrypted PPU ELF64 files with their process and PRX parameters, import and export library tables, FNIDs, embedded SPU ELFs and the PARAM.SFO of a game tree; reads bytes only | 2 |
| `relift-ps3-stage` | `guests/ps3/stage` | lib | `relift-cache`, `relift-emit`, `relift-guest`, `relift-proc`, `relift-progress`, `relift-ps3`, `relift-ps3-formats`, `relift-stage` | The PlayStation 3 stage of the `relift` command: the import of a decrypted PPU ELF or an extracted game tree, the build of the program with its SPU images, the LV2 runtime and the NV40 shader translator, and the run | 2 |
| `relift-psp` | `guests/psp/guest` | lib | `relift-analyze`, `relift-cpu-mips`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-psp-formats` | The PlayStation Portable guest: the Allegrex frontend for the runtime's PSP layer (RAM, the scratchpad and VRAM as plain memory, calls that open host frames, import stubs as HLE calls by library and NID) and a decrypted ELF or PRX module relocated at a fixed base and lifted by discovery | 2 |
| `relift-psp-formats` | `guests/psp/formats` | lib | `relift-sfo` | PlayStation Portable file formats: EBOOT.PBP, PARAM.SFO, ELF and PRX modules (module info, import and export tables by NID, relocations), UMD ISO 9660 and extracted trees; reads decrypted bytes only | 2 |
| `relift-ql-formats` | `guests/ql/formats` | lib |  | Sinclair QL media formats: QLay microdrive images with their checksums, map and directory, QL5A and QL5B floppies, QDOS file headers (XTcc trailer, ZIP extra field), job and ROM headers with SuperBASIC procedure tables, system ROM vectors; reads bytes only | 2 |
| `relift-ql-tools` | `guests/ql/tools` | lib, bin | `relift-cache`, `relift-ql-formats` | `relift-qlimg`: `info` prints a QL microdrive, floppy, ROM or job as text or JSON, `files` lists a medium's files, `extract` writes one out, `build` makes a medium from host files | 2 |
| `relift-ramcode` | `core/ramcode` | lib |  | RAM code versions, CPU-neutral: code found in writable memory grouped into versions keyed by where the CPU fetches it (a guest source, a CPU mode, the offset) and a hash of the bytes the CPU's rule says must match, several per place; the build-time run's recording interface; the C tables the runtime's RAM code dispatch (relift/ramcode.h) reads | 2 |
| `relift-rtables` | `core/rtables` | lib | `relift-ir` | The data form of the Sail lifting templates and its interpreter: tables of builder and state operations that a CPU's lifter runs while relift lifts, in place of generated code. Lift time only; nothing in emitted code or the runtime uses it | 0 |
| `relift-rtcode` | `core/rtcode` | lib | `relift-guest`, `relift-ir` | Code written at run time: decodes guest code through a CPU frontend into the IR and runs it with the reference interpreter, with a block cache checked against code page generations; knows no CPU and no guest | 2 |
| `relift-rtjit` | `core/rtjit` | lib | `relift-ir` | The in-process code generator for code written at run time (`.work/design/guest-jit.md`): IR blocks to host machine code with Cranelift, into memory the runtime owns and keeps write-xor-execute; never built for iOS, where the interpreter is the only run-time tier | 2 |
| `relift-sail` | `core/sail` | lib |  | The shared Sail frontend of the template generators: parser, model tables and the staged evaluator that turns the semantics of one encoding into a lifting template body. A CPU implements `eval::Cpu` (the cut line, register setup) and `stage::Form` (its encodings and decode groups) in its generator crate; names no CPU and no guest | 0 |
| `relift-samcoupe-formats` | `guests/samcoupe/formats` | lib |  | SAM Coupé disk formats: MGT, IMG and SAD images, the SAMDOS and MasterDOS directory, file chains and headers, the boot sector, and SBT bootable files; reads bytes only | 2 |
| `relift-samcoupe-tools` | `guests/samcoupe/tools` | lib, bin | `relift-samcoupe-formats` | `relift-samfile`: `info` prints a SAM Coupé disk's layout, DOS, directory and boot sector, or an SBT file, as text or JSON | 2 |
| `relift-saturn-formats` | `guests/saturn/formats` | lib | `relift-cdimage` | Sega Saturn disc import: ISO, BIN/CUE and raw sector readers with the track table, the IP.BIN system area header, and the ISO 9660 tree with the 1st read file; reads bytes only, CHD is not read | 2 |
| `relift-saturn-tools` | `guests/saturn/tools` | bin | `relift-cache`, `relift-saturn-formats` | `relift-saturn`: prints a Saturn disc's IP.BIN header, track table and 1st read file as text or JSON, and lists or extracts the ISO 9660 files | 2 |
| `relift-segacd` | `guests/segacd/guest` | lib | `relift-emit`, `relift-genesis`, `relift-segacd-analyze` | Static units for both 68000s and any Z80 driver uploaded during Sega CD boot. | 2 |
| `relift-segacd-analyze` | `guests/segacd/analyze` | lib | `relift-cpu-m68k`, `relift-discover`, `relift-ir` | Build-time Mega-CD and Sega CD BIOS code discovery: main 68000 code of the user's boot ROM from its vectors, the sub 68000 BIOS image the boot code writes into PRG-RAM, recovered by running the writer, and sub 68000 code from its vectors and the $5F00 jump table, over abstract values of the lifted IR | 2 |
| `relift-segacd-formats` | `guests/segacd/formats` | lib |  | Sega CD disc images: CUE sheets, ISO and raw BIN, CHD, TOC and sector access, ISO 9660 files and the Sega boot header; reads bytes only | 2 |
| `relift-segacd-stage` | `guests/segacd/stage` | lib | `relift-cache`, `relift-emit`, `relift-guest`, `relift-input`, `relift-proc`, `relift-progress`, `relift-ramcode`, `relift-segacd`, `relift-segacd-formats`, `relift-stage` | Imports Sega CD discs and builds a native runner with the user's BIOS. | 2 |
| `relift-sfo` | `core/sfo` | lib |  | The PARAM.SFO container shared by the Sony handheld guests: header, key and data tables, string and integer values; reads bytes only | 0 |
| `relift-sms` | `guests/sms/guest` | lib | `relift-cpu-z80`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-sms-formats` | The Master System and Game Gear guest: the Z80 frontend for the | 2 |
| `relift-sms-analyze` | `guests/sms/analyze` | lib | `relift-cpu-z80-analyze`, `relift-sms-formats` |  | 2 |
| `relift-sms-formats` | `guests/sms/formats` | lib |  | Master System, Game Gear and SG-1000 cartridge format: size and bank layout with odd sizes and the copier header, the `TMR SEGA` header and export BIOS checksum, the Codemasters header and checksum, system detection, a static mapper guess; reads bytes only | 2 |
| `relift-sms-stage` | `guests/sms/stage` | lib | `relift-cache`, `relift-emit`, `relift-info`, `relift-input`, `relift-proc`, `relift-progress`, `relift-sms`, `relift-sms-analyze`, `relift-sms-formats`, `relift-stage` | The Master System stage of the `relift` command: the import of a Master System, Game Gear, SG-1000, ColecoVision or MSX1 cartridge, the build of a native program from it with discovery, hook mods and the console's BIOS, and the run | 2 |
| `relift-sms-tools` | `guests/sms/tools` | lib, bin | `relift-cache`, `relift-sms`, `relift-sms-analyze`, `relift-sms-formats` | `relift-smsrom`: `info` prints a ROM's layout, headers, checksums, system and mapper guess as text or JSON | 2 |
| `relift-snes-analyze` | `guests/snes/analyze` | lib | `relift-cpu-w65c816`, `relift-discover`, `relift-ir`, `relift-snes-formats` | Build-time SNES code discovery: 65C816 code from the cartridge vectors over abstract values of the lifted IR on the power-on address map, with E, M and X carried in block addresses, the data bank and direct page as frame context, jump tables, pushed returns and RAM code reported | 2 |
| `relift-snes-formats` | `guests/snes/formats` | lib |  | SNES / Super Famicom cartridge format: copier header, internal header found by scoring the LoROM, HiROM and ExHiROM locations, the extended header, chipset and region, checksum over mirrored sizes, the CPU address map of each board (LoROM, HiROM, ExHiROM, SA-1, Super FX, S-DD1, SPC7110) and its save RAM; reads bytes only | 2 |
| `relift-snes-tools` | `guests/snes/tools` | lib, bin | `relift-snes-formats` | `relift-snesrom`: `info` prints a cartridge image's header, chip, layout and address map as text or JSON | 2 |
| `relift-stage` | `core/stage` | lib | `relift-analyze`, `relift-build`, `relift-emit`, `relift-guest`, `relift-info`, `relift-input`, `relift-progress`, `relift-sysfiles` | The contract between the `relift` command and a guest's stage: what a guest imports, builds and runs, and the command's services it builds with | 2 |
| `relift-supervision` | `guests/supervision/guest` | lib | `relift-cpu-mos6502`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-ramcode`, `relift-supervision-analyze` | Watara Supervision guest: the 65SC02 frontend under the console's map, the lifted units of a cartridge's code (one per window bank and one for the fixed region, dispatched by the bank shown at run time, and the IRQ, NMI and RESET entries) and the program file that runs them on the runtime's Supervision layer | 2 |
| `relift-supervision-analyze` | `guests/supervision/analyze` | lib | `relift-cpu-mos6502`, `relift-discover`, `relift-ir` | Watara Supervision code discovery over the lifted 65SC02 IR: constant values of the registers, zero page, the stack page and the bank register from the RESET, NMI and IRQ entries over the cartridge as banked space (the window at 0x8000 under the bank 0x2026 selects, the last bank fixed at 0xC000); a window target under an unknown bank is found in every bank; reports misses, never interprets | 2 |
| `relift-supervision-formats` | `guests/supervision/formats` | lib |  | Watara Supervision cartridge format: no header, the 16 KiB bank layout (banked window at 0x8000, the last bank fixed at 0xC000, mirrors for small images) from the image size; reads bytes only | 2 |
| `relift-supervision-stage` | `guests/supervision/stage` | lib | `relift-cache`, `relift-emit`, `relift-input`, `relift-proc`, `relift-progress`, `relift-stage`, `relift-supervision`, `relift-supervision-analyze`, `relift-supervision-formats` | The Watara Supervision stage of the `relift` command: the import of a cartridge image, the build of a native program from it with banked discovery, lifting and the runtime's layers (no BIOS: the console has none), and the run | 2 |
| `relift-supervision-tools` | `guests/supervision/tools` | lib, bin | `relift-supervision-formats` | `relift-svrom`: `info` prints a Supervision cartridge's size, banks and vectors as text or JSON | 2 |
| `relift-switch` | `guests/switch/guest` | lib | `relift-cpu-arm64`, `relift-guest`, `relift-ir`, `relift-names`, `relift-native`, `relift-objfile`, `relift-switch-formats` | The Switch guest, over its formats and `relift-cpu-arm64` | 2 |
| `relift-switch-fonts` | `guests/switch/fonts` | lib |  | The open fallback for the console's shared fonts: Noto variable fonts subset to each font type's standard character set and instanced at regular weight | 2 |
| `relift-switch-formats` | `guests/switch/formats` | lib | `relift-cache` | Decrypted Switch formats (romfs, NSO, NRO, NPDM, NUP) and the import of a `.nup` or an extracted dump tree | 2 |
| `relift-switch-shaders` | `guests/switch/shaders` | lib, bin | `relift-cache`, `relift-gpu-nv`, `relift-gpu-sm53`, `relift-gpu-sm86`, `relift-proc`, `relift-switch-formats` | `relift-shaders scan`: finds every NVIDIA SM86 (Switch 2) or SM53 (Switch 1) shader program in a NUP, an extracted tree or an import folder, by content (zstd with the game's dictionaries, zlib and gzip streams at any offset, SARC, Yaz0, UnityFS, BNSH, agl BAHS, sead bin, NSO), deduplicated, cached per file and parallel | 2 |
| `relift-switch-tools` | `guests/switch/tools` | lib, bin | `relift-cache`, `relift-cpu-arm64`, `relift-ir`, `relift-switch-formats` | `relift-romfs`, `relift-nso`, `relift-npdm`, `relift-nro`, `relift-nup`: thin tools over the formats crate; `relift-ir` prints the IR of A64 words or NSO symbols | 2 |
| `relift-symbian-formats` | `guests/symbian/formats` | lib |  | Symbian OS files for the Symbian guest (EKA1, Symbian OS 6.0 to 8.0a; first device the Nokia N-Gage): E32 images with checksums, imports, exports and relocations, SIS installers of the pre-9.1 format with conditions and compressed file data, multi-bitmap files decoded to RGBA in every EKA1 display mode and compression, and extracted drive trees; EKA2 images and SISX installers are refused by name; reads bytes only | 2 |
| `relift-sysfiles` | `core/sysfiles` | lib | `relift-cache` | The system files a guest takes from the user's original console (BIOS, character ROM, font, OS ROM): one list of slots per guest, read by the command, the launchers and the stages | 0 |
| `relift-testguest` | `testguest` | lib | `relift-ir` | Tiny synthetic guest the core is tested against | 2 |
| `relift-ticalc-analyze` | `guests/ticalc/analyze` | lib | `relift-cpu-z80-analyze`, `relift-ticalc-formats` | Discovers the code of a Z80 TI calculator OS image from reset, following the flash and RAM pages ports 5, 6 and 7 select | 2 |
| `relift-ticalc-formats` | `guests/ticalc/formats` | lib |  | TI graphing calculator files: Z80-family and 68k variable files and groups, backups, TIFL flash files with Intel-hex pages, asm program kinds and ROM dump model detection; reads bytes only | 2 |
| `relift-ticalc-tools` | `guests/ticalc/tools` | lib, bin | `relift-ticalc-formats` | `relift-ticalc`: `info` prints a TI calculator file or ROM dump as text or JSON, `kinds` lists the file kinds | 2 |
| `relift-trs80-formats` | `guests/trs80/formats` | lib |  | TRS-80 file formats: CMD load modules, CAS cassette images (500 and 1500 baud, SYSTEM, BASIC and Level I), JV1, JV3 and DMK disk images with sector lookup and CRC checks; reads bytes only | 2 |
| `relift-trs80-tools` | `guests/trs80/tools` | lib, bin | `relift-trs80-formats` | `relift-trsfile`: `info` prints a TRS-80 CMD, CAS, JV1, JV3 or DMK file's records, blocks, sectors and checks as text or JSON | 2 |
| `relift-vb` | `guests/vb/guest` | lib | `relift-cpu-v810`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-vb-analyze` | Virtual Boy guest: the V810 (NVC) frontend under the console's address map, the lifted units of a cartridge (the code discovery found and the entry blocks) and the program file that runs them headless on runtime/guests/vb | 2 |
| `relift-vb-analyze` | `guests/vb/analyze` | lib | `relift-cpu-v810`, `relift-discover`, `relift-ir` | Virtual Boy code discovery over the lifted V810 (NVC) IR: value sets of registers and the bytes a path stored, from the reset vector and every vector slot through calls, branches, the ROM mirror and jump tables read with a bounded index; reports misses, never interprets | 2 |
| `relift-vb-formats` | `guests/vb/formats` | lib |  | Virtual Boy cartridge format: ROM size and mirroring, the header before the vector table (Shift-JIS title, maker, game code, version), the reset and interrupt vectors, synthetic images; reads bytes only | 2 |
| `relift-vb-stage` | `guests/vb/stage` | lib | `relift-cache`, `relift-emit`, `relift-input`, `relift-proc`, `relift-progress`, `relift-stage`, `relift-vb`, `relift-vb-analyze`, `relift-vb-formats` | The Virtual Boy stage of the `relift` command: the import of a cartridge image, the build of a native program from it with discovery, lifting and the runtime's layers, and the run | 2 |
| `relift-vb-tools` | `guests/vb/tools` | lib, bin | `relift-cache`, `relift-vb-formats` | `relift-vbrom`: `info` prints a Virtual Boy cartridge's header, ROM layout and vectors as text or JSON; `timing-cart` and `timing-read` write the console timing cart and read its results | 2 |
| `relift-vectrex` | `guests/vectrex/guest` | lib | `relift-cpu-m6809`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-vectrex-analyze` | Vectrex guest: the 6809 frontend under the console's map and the lifted units of a cartridge's code (one per bank, one for code run from RAM, one for a user's system ROM, one for the interrupt entries), from what discovery found | 2 |
| `relift-vectrex-analyze` | `guests/vectrex/analyze` | lib | `relift-cpu-m6809`, `relift-discover`, `relift-ir`, `relift-vectrex-formats` | Vectrex code discovery over the lifted 6809 IR: constant values of registers and RAM from the cartridge entry of each bank and the vectors of a user-supplied system ROM, calls, returns, SWI, jump tables, code the cartridge copies to RAM, the RAM vectors and PB6 bank writes; records calls into the system ROM's range when there is none, reports misses, never interprets | 2 |
| `relift-vectrex-formats` | `guests/vectrex/formats` | lib |  | Vectrex cartridge format: the "g GCE" copyright header, music pointer and title lines, the code start, plain images up to 32 KiB and 64 KiB images switched by VIA PB6, and the size and vector checks of a user-supplied system ROM; reads bytes only | 2 |
| `relift-vectrex-stage` | `guests/vectrex/stage` | lib | `relift-cache`, `relift-emit`, `relift-input`, `relift-proc`, `relift-progress`, `relift-stage`, `relift-vectrex`, `relift-vectrex-analyze`, `relift-vectrex-formats` | The Vectrex stage of the `relift` command: the import of a cartridge image, the build of a native program from it (and the user's system ROM when they supply one) with discovery, lifting and the runtime's layers, and the run | 2 |
| `relift-vectrex-tools` | `guests/vectrex/tools` | lib, bin | `relift-vectrex-formats` | `relift-vecrom`: `info` prints a Vectrex cartridge's size, banking, copyright, music pointer, title lines and code start as text or JSON; `rom` checks a user-supplied system ROM's size and vectors | 2 |
| `relift-vita` | `guests/vita/guest` | lib | `relift-cpu-arm32`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-vita-analyze`, `relift-vita-formats` | The PS Vita guest: the Cortex-A9 (ARMv7, ARM and Thumb-2 with IT blocks, VFPv3 and NEON) frontend for the runtime's Vita layer, with each import stub a function that calls the runtime by library and function NID, SVCs as traps, the TLS register read and exclusives through the runtime, and a decrypted module's discovered code lifted and emitted | 2 |
| `relift-vita-analyze` | `guests/vita/analyze` | lib | `relift-cpu-arm32-analyze`, `relift-vita-formats` | PS Vita function discovery: `relift-cpu-arm32-analyze` on the ARMv7 profile (ARM and Thumb-2) over a decrypted module mapped in the user range, with the module entry, module_start/stop/exit and every export as roots, SCE relocation targets in code and code addresses in data as seeds, and each import stub a call by library and function NID | 2 |
| `relift-vita-formats` | `guests/vita/formats` | lib | `relift-sfo` | PS Vita executable formats: the SCE header of a decrypted SELF, ELF32 ARM with SCE extensions, module info, NID exports and imports, SCE relocations and the load function, PARAM.SFO and the app tree; decrypted inputs only, reads bytes only | 2 |
| `relift-vita-nids` | `guests/vita/nids` | lib |  | PS Vita NID names: library NID to name and kernel flag, function and variable NIDs to names and names back to NIDs, over tables generated from the vita-headers NID database (MIT) for firmware 3.60 and the 3.63 kernel libraries | 2 |
| `relift-vita-nids-gen` | `guests/vita/nids/gen` | bin | `relift-cache` | Generates the PS Vita NID name tables (`guests/vita/nids/src/generated.rs`) from the vita-headers NID database files that `fetch.sh` downloads at the pinned commit; run by hand, linked by nothing | 3 |
| `relift-vita-stage` | `guests/vita/stage` | lib | `relift-cache`, `relift-emit`, `relift-info`, `relift-input`, `relift-proc`, `relift-progress`, `relift-stage`, `relift-vita`, `relift-vita-analyze`, `relift-vita-formats`, `relift-vita-nids` | The PS Vita stage of the `relift` command: the import of a decrypted eboot.bin, ELF or extracted app tree, the build of its module with discovery and the runtime's Vita layer, and the headless run | 2 |
| `relift-wasm` | `guests/wasm/guest` | lib | `relift-emit`, `relift-guest`, `relift-ir`, `relift-wasm-formats` | The WebAssembly guest: a validated module lifted ahead of time, one IR block per instruction at its module offset, operand stack and locals as a register window, traps as guards, emitted as C with call thunks, tables and instantiation for runtime/cpus/wasm | 2 |
| `relift-wasm-formats` | `guests/wasm/formats` | lib |  | WebAssembly module format: the binary parser and validator (Wasm 2.0 with SIMD, over wasmparser) and the module as relift reads it: types, imports, functions with their body ranges, tables, memories, globals, exports, start, element and data segments; reads bytes only | 2 |
| `relift-wasm-stage` | `guests/wasm/stage` | lib | `relift-build`, `relift-cache`, `relift-proc`, `relift-progress`, `relift-stage`, `relift-wasm`, `relift-wasm-formats` | The WebAssembly stage of the `relift` command: the import of a module, the build of a native program from it for this host or a standalone command target, with the WASI and WebGPU runtimes it imports, and the run | 2 |
| `relift-wiiu` | `guests/wiiu/guest` | lib | `relift-analyze`, `relift-cpu-ppc`, `relift-emit`, `relift-guest`, `relift-wiiu-formats` | The Wii U guest: Cafe OS RPX programs over relift-wiiu-formats and relift-cpu-ppc (the Espresso is a 750CL) | 2 |
| `relift-wiiu-formats` | `guests/wiiu/formats` | lib |  | Wii U executable format: RPX and RPL files (ELF with deflated sections, import and export sections, CRC table, file info), their relocations and imports; decrypted inputs only, reads bytes only | 2 |
| `relift-win16-formats` | `guests/win16/formats` | lib |  | 16-bit Windows NE executables: the MZ stub, NE header, segment table and data, relocations and their chains, entry table, name tables, module references and the resource table; reads bytes only | 2 |
| `relift-wince` | `guests/wince/guest` | lib | `relift-cpu-arm32`, `relift-cpu-arm32-analyze`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-wince-formats` | The Windows CE and Windows Mobile guest: a CE ARM program as a module loaded at its preferred base (sections, roots from the entry, exports, .pdata, TLS callbacks and base relocations, coredll and other imports as HLE ids) discovered and lifted over the ARMv4T and ARMv5TE frontend into C | 2 |
| `relift-wince-formats` | `guests/wince/formats` | lib | `relift-cache` | Windows CE and Windows Mobile program files for the Windows CE guest: CE PE32 images (ARM, MIPS and SH machines), CAB installers, the binary .000 and _setup.xml setup files and the replay of an install into an object store folder | 2 |
| `relift-windows` | `guests/windows/guest` | lib | `relift-analyze`, `relift-cpu-arm64`, `relift-cpu-x86`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-objfile`, `relift-proc` | The Windows guest: x86-64 and ARM64 PE programs lifted over `relift-objfile`, `relift-cpu-x86` and `relift-cpu-arm64`, written back as host PE images of the same layout that run against the real system DLLs | 2 |
| `relift-windows-thunkgen` | `guests/windows/thunkgen` | lib, bin | `relift-cache` | `relift-win-thunkgen`: reads the Win32 metadata (windows-rs's Windows.Win32.winmd, pinned by sha256) and writes the Windows guest's callback table; standalone (nothing depends on it) | 2 |
| `relift-ws` | `guests/ws/guest` | lib | `relift-cpu-x86-v30mz`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-ws-analyze` | WonderSwan guest: the V30MZ frontend under the machine's address map and the lifted units of a cartridge (one per 64 KiB ROM bank, the 256 interrupt entries and each form of the code in internal RAM) with their dispatch entries, over the C emitter | 2 |
| `relift-ws-analyze` | `guests/ws/analyze` | lib | `relift-cpu-x86-v30mz`, `relift-discover`, `relift-ir`, `relift-ws-formats` | WonderSwan code discovery over the lifted V30MZ IR: value sets of registers, the ROM bank registers and internal RAM from the footer's reset jump, near and far calls and jumps resolved through the bank windows, interrupt vectors stored to the vector table, bounded jump tables and code copied to internal RAM; reports misses, never interprets | 2 |
| `relift-ws-formats` | `guests/ws/formats` | lib |  | WonderSwan and WonderSwan Color cartridge format: the footer (entry jump, publisher, color flag, ROM size, save type, orientation, bus width, mapper, checksum) and synthetic images; reads bytes only | 2 |
| `relift-x68k-formats` | `guests/x68k/formats` | lib |  | Sharp X68000 media: XDF/HDM/2HD raw, DIM and D88 floppy images, HDF and HDS hard disks with the X68K partition table, the Human68k FAT12/FAT16 file system (18+3 names), HU .X executables with relocation, ROM roles by size and the boot sector entry; reads bytes only | 2 |
| `relift-x68k-tools` | `guests/x68k/tools` | lib, bin | `relift-x68k-formats` | `relift-x68k`: `info` describes a floppy, hard disk, executable or ROM image, `ls` lists a Human68k directory, `cat` writes a file, `x` prints an HU header and its relocation count | 2 |
| `relift-xbox` | `guests/xbox/guest` | lib | `relift-analyze`, `relift-cpu-x86`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-xbox-formats` | The original Xbox guest: an XBE as a program image (sections, entry, TLS callbacks, code pointers, kernel import slots by ordinal) lifted over the 32-bit x86 frontend into C | 2 |
| `relift-xbox-formats` | `guests/xbox/formats` | lib |  | Original Xbox file formats: the XBE executable (image header, sections, certificate, TLS, kernel thunks, the mapped image) and the XDVDFS disc file system; reads bytes only | 2 |
| `relift-xbox-stage` | `guests/xbox/stage` | lib | `relift-cache`, `relift-emit`, `relift-guest`, `relift-proc`, `relift-progress`, `relift-stage`, `relift-xbox` | The original Xbox stage of the `relift` command: the import of an XBE, the build of a native program from it with the CPL0 x86 frontend and the runtime's Xbox layer, and the run | 2 |
| `relift-xbox360` | `guests/xbox360/guest` | lib | `relift-analyze`, `relift-cpu-ppc`, `relift-emit`, `relift-guest`, `relift-xbox360-formats` | The Xbox 360 guest: decrypted XEX2 programs over relift-xbox360-formats and relift-cpu-ppc's Xenon profile, discovered ahead of time and lifted to C | 2 |
| `relift-xbox360-formats` | `guests/xbox360/formats` | lib |  | Xbox 360 executable format: XEX2 containers (headers, import libraries, basic compression) and their big-endian PowerPC PE basefiles; decrypted inputs only, reads bytes only | 2 |
| `relift-zx-formats` | `guests/zx/formats` | lib | `relift-diskimg` | ZX Spectrum and Amstrad CPC file formats: TAP, TZX/CDT pulse expansion, .z80 and .sna snapshots, DSK/EDSK disks, ROM identification, detection, synthetic files | 2 |
| `relift-zx-tools` | `guests/zx/tools` | lib, bin | `relift-zx-formats` | `relift-zxfile`: `info` prints a ZX Spectrum or Amstrad CPC tape, snapshot, disk or ROM's kind, machine and details as text or JSON | 2 |
<!-- /docgen:crates -->

## 2. Structural rules and the tests that enforce them

All of these run in `cargo test` and in CI's checks job.

| Rule | Enforced by |
|---|---|
| Every member has a charter row with a band and an exact list of declared normal, dev and build dependencies | `relift/tests/workspace_charter.rs`: `every_member_has_a_charter_row`, `every_declared_ceiling_holds` |
| No member declares a member in a higher band, by any kind of edge | `workspace_charter.rs`: `the_band_order_holds` |
| Nothing under `core/` reaches anything under `cpus/`, `guests/` or `testguest/` by any route | `workspace_charter.rs`: `core_reaches_no_cpu_and_no_guest` |
| `cpus/` crates reach only `core/ir` and `core/guest` (and `core/rtables`, `core/native`) | `workspace_charter.rs`: `cpus_reach_only_ir_and_guest` |
| No guest reaches another guest (each `guests/<name>/` is one guest, `testguest/` another) | `workspace_charter.rs`: `no_guest_reaches_another_guest` |
| `relift/src` names no guest: guests reach the command through `relift-stage` (a `Stage` in `guests/<name>/stage`) and the guest table; each file's count of guest words only falls; controls: planted words are found, a clean line is not | `workspace_charter.rs`: `relift_src_names_no_guest` |
| Nothing reaches `check/`; it stays its own workspace and is excluded | `workspace_charter.rs`: `nothing_reaches_check` |
| No crate of the separate conversion tool (`switch-formats`, `switch-io`, `switch-tools`) is in the resolved graph or declared by a member; controls: `sha2`, `digest` and `relift-switch-formats` are found. Crypto crates are not banned: a charter row states why one is allowed | `workspace_charter.rs`: `no_crate_of_the_separate_tool_is_in_the_graph` |
| No workspace source names key files or key material (`prod.keys`, `title.keys`, title keys, header keys, key area keys, `titlekek`, `eticket`, master keys) or the NCA, ticket and BKTR structures; the allow list is empty; controls: a fixture built at run time with each kind of word is found, a clean one is not | `relift/tests/decrypted_only.rs`: `no_workspace_source_handles_key_material`, `the_scan_finds_planted_words`, `the_allow_list_is_empty_or_names_real_files` |
| Import refuses NSP, NSZ, XCI, XCZ, NCA and NCZ by extension and by magic, an NCA with an encrypted header, and the removed `--keys` setting | `guests/switch/formats/tests/import.rs`: `encrypted_inputs_are_refused`, `an_encrypted_header_is_refused_without_a_key`; `relift/tests/cli.rs`: `import_refuses_encrypted_dumps_pointing_to_a_separate_tool` |
| No member reaches a generator (`cpus/*/gen`) | `workspace_charter.rs`: `no_member_reaches_a_generator` |
| No member links a test-only package (`wasmtime`, `cranelift-codegen`) through normal or build edges; controls: `relift-emit-wasm`'s tests reach both and its build reaches `wasm-encoder` | `workspace_charter.rs`: `test_only_packages_stay_out_of_every_build` |
| The charter reads this tree and its walk recurses | `workspace_charter.rs`: `the_reader_reads_this_workspace` |
| `unsafe_code = "forbid"` for the workspace; every member inherits it or is on the roster with its own `deny` pair | `relift/tests/unsafe_roster.rs`: `the_workspace_lint_table_forbids_unsafe_code`, `every_member_inherits_the_forbid_or_is_rostered` |
| No `unsafe` outside the roster; each rostered crate reads exactly its ceiling | `unsafe_roster.rs`: `no_unrostered_member_spells_unsafe`, `each_rostered_crate_holds_its_unsafe_ceiling` |
| `std::process::Command::new` only in `relift-proc`; `fs::write`, `File::create`, `OpenOptions::open`, `fs::copy`, `io::copy` only in `relift-cache` | `clippy.toml` (clippy, `-D warnings` in CI) |
| The funnel opt-out appears once per owning crate and nowhere else; no crate has its own `clippy.toml` | `relift/tests/funnels.rs` |
| No GPL, AGPL or LGPL crate; crates.io only | `deny.toml` (`cargo deny check` in CI) |
| The generated config table in `docs/reference/configuration.md` and `relift.example.toml` match the settings struct | CI step "generated config docs are current"; `relift/tests/cli.rs`: `the_example_config_loads` |
| The C runtime core (`runtime/core`) includes no header of `runtime/cpus` or `runtime/guests` and spells no guest OS or CPU word outside `runtime/charter/allow.txt` | `runtime/charter/check.py` (`make -C runtime charter`, the Runtime workflow's charter job); each layer's test binary links nothing above it |

The cut edges are folder rules read from each member's manifest path, so a
new crate under `core/` or `guests/` is covered without editing the test.
They walk the resolved graph from `cargo metadata` over every target: the
first hop may be any kind (a crate's tests compile what its dev-dependencies
reach), later hops are normal or build. A direct-name check would miss an
indirect route. Each absence rule asserts a presence control, so an empty
walk cannot pass.

Negative control: adding `relift-switch` as a dev-dependency of `relift-ir`
fails `every_declared_ceiling_holds`, `the_band_order_holds`,
`core_reaches_no_cpu_and_no_guest` (with the route
`relift-ir -> (dev) relift-switch -> (normal) relift-cpu-arm64`) and
`the_reader_reads_this_workspace`. As a normal dependency Cargo refuses it
outright as a cycle.

### Ratchets

A ceiling equals the count it measures. The change that sheds an occurrence
lowers the constant in the same commit; a ceiling is never raised without a
written plan amendment, and a needle is never hidden by re-spelling it.
No crate holds a roster seat, so every member inherits the forbid.

### The funnels

`clippy.toml` disallows the subprocess and file-write APIs everywhere. The
owning crate's single funnel function opts out with
`#[expect(clippy::disallowed_methods, reason = ...)]`: `relift_proc::command`
and `relift_cache::write_if_changed`. `expect` rather than `allow`, so a
funnel that stops calling the API fails the lint. Tests use the funnels too.

## 3. Conventions (not enforced by a test)

- Every registry dependency is pinned exactly (`=x.y.z`) in
  `[workspace.dependencies]`; members write `{ workspace = true }`. Patched
  upstream crates go in `vendor/` behind `[patch.crates-io]`.
- `cfg(target_*)` may select a value, dependency or type alias, never fork
  behavior inside a function body.
- No comments by default; rustdoc instead. At most six `//` comments per
  crate (`// SAFETY:` exempt). ASCII only.
- `cargo fmt` and clippy fixes are package-scoped (`-p`); only checks run
  workspace-wide.
- No game data, keys or anything derived from them (symbol lists included)
  in this repository. CI runs synthetic equivalents.

## 4. Builds and CI

`.github/workflows/ci.yaml`, GitHub-hosted runners only:

Every job sets `timeout-minutes: 15`; a job that needs longer is split or
sped up, never given more time.

- **checks** (ubuntu-latest, the pinned toolchain through rustup): fmt,
  clippy `--all-targets --all-features -D warnings` (main and `check/`
  workspaces), the structural tests, all tests, the generated config docs, the
  generated Vulkan forwarding (from the pinned `vk.xml`), `cargo deny check`.
- **gb-corpus**: builds `relift` and runs the cases of
  `runtime/guests/gb/devtests/ci_cases.toml` through `relift import`,
  `build` and the built program (`ci_corpus.py`; the ROMs are fetched from a
  pinned public release and are never in the repository).
- **z80-sst**: builds `relift-check` and runs every Z80 template on the IR
  interpreter against the 1,604,000 cases of the pinned SingleStepTests z80 v1
  set (fetched by commit and SHA-256, never in the repository), then again
  with every lifted block broken, which nearly every file must catch.
- **z80-zexdoc**: lifts Frank Cringle's ZEXDOC with the Z80 frontend, emits it
  as C, builds it with the runtime and runs it natively: all 67 groups must
  print OK (the .com is fetched by URL and SHA-256, never in the repository).
- **generated**: fetches the pinned Sail sources, reruns the A64, SM83 and
  ARMv4T template generators and fails on any difference.
- **ps4**: cross-compiles the [GameCube host](../guides/packaging.md#playstation-4-gamecube-host)
  and its opengnm renderer, and tests the adapter and command stream on Linux.
- **macos** (macos-latest): all tests.
- **Runtime** (`runtime.yaml`): the charter check, the generated Vulkan
  types on six host targets, and the C runtime tests on Linux and macOS.
- **cross**: `relift` built for `x86_64-unknown-linux-gnu`,
  `aarch64-unknown-linux-gnu`, `x86_64-pc-windows-gnullvm`,
  `aarch64-pc-windows-gnullvm`, `aarch64-apple-darwin` and
  `x86_64-apple-darwin` inside `ghcr.io/usa-reddragon/rust-cross`, pinned by
  digest. The job frees disk first and then uses `docker run`, since a
  job-level `container:` is pulled before any step can free space. It fails
  if the image's `RUST_VERSION` differs from `rust-toolchain.toml`.

Profiles: dev with `debug = "line-tables-only"` and dependencies at
`opt-level = 2`; release with `lto = true`, `codegen-units = 1`,
`panic = "abort"`, `strip = true`.

## 5. Before landing

```sh
cargo fmt --all --check
cargo clippy --workspace --all-targets --all-features -- -D warnings
cargo test --workspace
cargo deny check
```

`pre-commit install --hook-type pre-commit --hook-type pre-push` turns on the
hooks in `.pre-commit-config.yaml`: on commit, rustfmt and the generated
config docs; on push, the clippy gate.
