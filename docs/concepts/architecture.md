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
| `relift` | `relift` | lib, bin | `relift-3ds`, `relift-3ds-analyze`, `relift-3ds-formats`, `relift-analyze`, `relift-build`, `relift-cache`, `relift-cpu-arm64`, `relift-cpu-sm83`, `relift-cpu-x86`, `relift-diff`, `relift-emit`, `relift-gb`, `relift-gb-analyze`, `relift-gb-formats`, `relift-gba`, `relift-gba-analyze`, `relift-gba-formats`, `relift-gc`, `relift-gc-formats`, `relift-gpu-nv`, `relift-gpu-sm86`, `relift-gpu-table`, `relift-guest`, `relift-http`, `relift-info`, `relift-input`, `relift-ir`, `relift-liftcache`, `relift-linux`, `relift-macos`, `relift-macos-formats`, `relift-manifest`, `relift-n64`, `relift-n64-analyze`, `relift-n64-formats`, `relift-names`, `relift-native`, `relift-nds`, `relift-nds-analyze`, `relift-nds-formats`, `relift-ngp`, `relift-ngp-analyze`, `relift-ngp-formats`, `relift-objfile`, `relift-patch`, `relift-proc`, `relift-progress`, `relift-prompts`, `relift-ps1`, `relift-ps3`, `relift-ps3-formats`, `relift-rtcode`, `relift-sms`, `relift-sms-analyze`, `relift-sms-formats`, `relift-switch`, `relift-switch-fonts`, `relift-switch-formats`, `relift-switch-shaders`, `relift-wasm`, `relift-wasm-formats`, `relift-windows` | The binary: settings, command dispatch, guest registry | 3 |
| `relift-3do-formats` | `guests/3do/formats` | lib |  | 3DO disc format: Opera file system volume label and directory walk over 2048-byte and raw 2352-byte images, file reads by path, and the AIF executable header with its entry address; reads bytes only | 2 |
| `relift-3do-tools` | `guests/3do/tools` | lib, bin | `relift-3do-formats`, `relift-cache` | `relift-3dodisc`: prints the label and directory tree of an Opera file system image as text or JSON, extracts a file by path, and prints an AIF executable header | 2 |
| `relift-3ds` | `guests/3ds/guest` | lib | `relift-3ds-analyze`, `relift-3ds-formats`, `relift-cpu-arm32`, `relift-emit`, `relift-guest`, `relift-ir` | The Nintendo 3DS guest: the ARM11 (ARMv6K) frontend for the runtime's 3DS layer, with Horizon SVCs as traps, CP15 TLS reads as the thread's TLS pointer and exclusives through the runtime's monitor, and a 3DSX or CXI program's code lifted and emitted | 2 |
| `relift-3ds-analyze` | `guests/3ds/analyze` | lib | `relift-3ds-formats`, `relift-cpu-arm32-analyze` | Nintendo 3DS function discovery: `relift-cpu-arm32-analyze` on the ARMv6K profile with the ARM11 user memory map (code set at 0x00100000, heap, linear heap, shared page, config memory, TLS, stack), Horizon SVC numbers from the low byte, and the main executable's entry and relocation targets as seeds | 2 |
| `relift-3ds-formats` | `guests/3ds/formats` | lib |  | Nintendo 3DS formats: 3DSX homebrew executables with their loader and relocations, decrypted NCCH/CXI containers with the extended header, ExeFS (reverse-LZ .code) and RomFS (IVFC level 3 tree), SMDH icons and titles, and CRO/CRS module headers; decrypted inputs only, reads bytes only | 2 |
| `relift-a2600-formats` | `guests/a2600/formats` | lib |  | Atari 2600 cartridge format: no header, bankswitch scheme detected from the image size and the hotspot accesses in its code bytes, Superchip RAM, an explicit override and an ambiguity report; reads bytes only | 2 |
| `relift-a2600-tools` | `guests/a2600/tools` | lib, bin | `relift-a2600-formats` | `relift-a2600rom`: `info` prints a cartridge's size, bankswitch scheme, banks, RAM and the reasons and alternatives behind the choice as text or JSON | 2 |
| `relift-a5200-formats` | `guests/a5200/formats` | lib |  | Atari 5200 cartridge format: no header, layout from the image size, one- or two-chip 16 KiB images, the 40 KiB bank-switched board, the reset vector and a BIOS size check; reads bytes only | 2 |
| `relift-a5200-tools` | `guests/a5200/tools` | lib, bin | `relift-a5200-formats` | `relift-a5200rom`: `info` prints a cartridge's size, layout and mirroring, or a BIOS size check as text or JSON | 2 |
| `relift-a7800-formats` | `guests/a7800/formats` | lib |  | Atari 7800 cartridge format: the .a78 header (versions 1 to 4) and headerless images, with the load layout from the size and the cart-type bits; reads bytes only | 2 |
| `relift-a7800-tools` | `guests/a7800/tools` | lib, bin | `relift-a7800-formats` | `relift-a7800rom`: `info` prints an image's `.a78` header, layout, mapper and peripherals as text or JSON | 2 |
| `relift-a8-formats` | `guests/a8/formats` | lib |  | Atari 8-bit computer media: ATR and XFD disks (header, sector sizes, boot sectors, DOS 2.x/2.5 VTOC, directory and file chains), XEX binary loads (segments, RUNAD, INITAD), CAS tapes (chunks, SIO records, boot files), CAR cartridges (type table, checksum) and raw ROMs, ATX (VAPI) disks with timing, status and weak sectors; reads bytes only | 2 |
| `relift-a8-tools` | `guests/a8/tools` | lib, bin | `relift-a8-formats`, `relift-proc` | `relift-a8img`: `info` prints what an Atari 8-bit disk, tape, binary load file or cartridge image holds, as text or JSON; `kinds` lists the formats | 2 |
| `relift-analyze` | `core/analyze` | lib | `relift-guest`, `relift-ir`, `relift-proc` | Function boundaries, CFG, jump tables, indirect targets, generic over a CPU frontend | 2 |
| `relift-android-formats` | `guests/android/formats` | lib | `relift-objfile` | Android guest formats, read from bytes: the APK zip container, the manifest view over binary XML, resources.arsc tables, the native library inventory per ABI, and DEX files (classes, code items, tries, line tables, call sites) with bounds and checksum checks and a multidex index; never verifies signatures | 2 |
| `relift-build` | `core/build` | lib | `relift-cache`, `relift-proc` | Toolchain discovery and the Ninja writer | 2 |
| `relift-cache` | `core/cache` | lib |  | Content-addressed store, stage keys, and the one file writer | 0 |
| `relift-channelf-formats` | `guests/channelf/formats` | lib |  | Fairchild Channel F cartridge format: no header, the board (plain ROM at 0x0800, ROM with 3853 RAM at 0x2800, the 2102 bit-RAM boards on two port pairs, the 256 KiB multicart) from the image size, an override and an ambiguity report, and the two 1 KiB PSU BIOS size check; reads bytes only | 2 |
| `relift-channelf-tools` | `guests/channelf/tools` | lib, bin | `relift-channelf-formats` | `relift-channelfrom`: `info` prints a Channel F cartridge's size, board, pages or RAM and the reasons and alternatives behind the choice as text or JSON; `bios` checks a user-supplied BIOS image's size | 2 |
| `relift-coverage` | `core/coverage` | lib, bin | `relift-cache` | Spec coverage: the spec tables of docs/coverage, the status of every entry derived from relift's dispatch tables, the checker, and the Markdown of the coverage page and the README guest table | 0 |
| `relift-cpu-arm32` | `cpus/arm32` | lib | `relift-ir` | ARMv4T (Game Boy Advance and NDS ARM7TDMI) and ARMv5TE (NDS ARM946E-S) decoder and lifter to `relift-ir`, with templates generated from sail-arm AArch32 and one overlay per profile, checked against console records and qemu-arm | 2 |
| `relift-cpu-arm32-analyze` | `cpus/arm32/analyze` | lib | `relift-cpu-arm32`, `relift-ir` | Function discovery for ARM and Thumb code on a machine a guest describes (`Platform`: CPU profile, memory map, image bytes, BIOS calls, DMA, IRQ vector): runs the lifted IR of each instruction over abstract values, so the state of every instruction comes from the Thumb bit the code sets; follows calls, Thumb `BL` pairs, `BX` with known registers, returns through the saved link register, shared epilogues reached by `BL`, bounded jump tables, tables of code addresses in the image, pointers stored in RAM and the IRQ vector; lifts code copied to work RAM (BIOS copies, DMA, calls run with constant arguments) at its run address; constants read are data, unknown targets are listed | 2 |
| `relift-cpu-arm32-gen` | `cpus/arm32/gen` | bin | `relift-cpu-arm32`, `relift-sail` | Generates the ARMv4T and ARMv5TE decode tables and lifting templates from sail-arm and `cpus/arm32/gen/armv4t.sail` and `armv5te.sail`: the 32-bit Arm cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-arm64` | `cpus/arm64` | lib | `relift-guest`, `relift-ir`, `relift-native`, `relift-rtables` | ARM64 decoder and lifter to `relift-ir`; not tied to one guest | 2 |
| `relift-cpu-arm64-gen` | `cpus/arm64/gen` | bin | `relift-cpu-arm64`, `relift-ir`, `relift-sail` | Generates the A64 lifting templates from the sail-arm model: the A64 cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-f8` | `cpus/f8` | lib | `relift-guest`, `relift-ir` | Fairchild F8 (3850 with a 3851 PSU or 3853 SMI) decoder, lifter to `relift-ir` over the templates generated from our F8 Sail model (every defined opcode, the vectored interrupt entry and the clock of every memory, scratchpad and port access) and the `Frontend` for the C emitter; no guest uses it yet | 2 |
| `relift-cpu-f8-gen` | `cpus/f8/gen` | bin | `relift-cpu-f8`, `relift-sail` | Generates the F8 lifting templates (`cpus/f8/src/lift/generated.rs`) from our Sail model `cpus/f8/sail/f8.sail`: the F8 cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-m68k` | `cpus/m68k` | lib | `relift-guest`, `relift-ir`, `relift-rtables` | Motorola 68000 decoder and lifter to `relift-ir` over the templates generated from the m68k-sail model and our 68000 overlay (exception processing, address errors, prefetch and the clocks of every instruction) and the `Frontend` for the C emitter, with every bus access at its clock; no guest uses it yet | 2 |
| `relift-cpu-m68k-gen` | `cpus/m68k/gen` | bin | `relift-cache`, `relift-cpu-m68k`, `relift-sail` | Generates the 68000 lifting templates (`cpus/m68k/src/lift/generated/`) from the m68k-sail model and our overlay `cpus/m68k/sail/m68000.sail`: the 68000 cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-mcs48` | `cpus/mcs48` | lib | `relift-guest`, `relift-ir` | Intel MCS-48 (8048, 8049, 8035) decoder, lifter to `relift-ir` over the templates generated from our MCS-48 Sail model (every defined opcode, the external and timer interrupt entries, the timer prescaler and the machine cycle of every bus access) and the `Frontend` for the C emitter; no guest uses it yet | 2 |
| `relift-cpu-mcs48-gen` | `cpus/mcs48/gen` | bin | `relift-cpu-mcs48`, `relift-sail` | Generates the 8048 lifting templates (`cpus/mcs48/src/lift/generated.rs`) from our Sail model `cpus/mcs48/sail/mcs48.sail`: the 8048 cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-mips` | `cpus/mips` | lib | `relift-ir` | MIPS decoders and lifters to `relift-ir`, one profile per CPU (VR4300, the Nintendo 64 CPU; an R3000A stub, the PlayStation CPU), with templates generated from sail-cheri-mips and a per-profile overlay; a branch lifts with its delay slot | 2 |
| `relift-cpu-mips-gen` | `cpus/mips/gen` | bin | `relift-cpu-mips`, `relift-sail` | Generates each MIPS profile's decode table and lifting templates from sail-cheri-mips and the profile's overlay (`vr4300.sail`, `r3000a.sail`): the MIPS cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-mos6502` | `cpus/mos6502` | lib | `relift-guest`, `relift-ir` | MOS 6502 family (NMOS 6502, 65SC02, Synertek, Rockwell and WDC 65C02) decoder, lifter to `relift-ir` over the templates generated from our 6502 Sail model (all 256 opcodes, the undocumented ones included, the interrupt entries and every bus cycle, dummy reads and writes included) and the `Frontend` for the C emitter; no guest uses it yet | 2 |
| `relift-cpu-mos6502-gen` | `cpus/mos6502/gen` | bin | `relift-cpu-mos6502`, `relift-sail` | Generates the 6502 lifting templates (`cpus/mos6502/src/lift/generated.rs`) from our Sail model `cpus/mos6502/sail/mos6502.sail`: the 6502 cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-ppc` | `cpus/ppc` | lib | `relift-guest`, `relift-ir` | PowerPC decoder and lifter to `relift-ir` over templates generated from the Sail POWER model for the Xenon, Gekko and Broadway profiles, with its emitter frontend | 2 |
| `relift-cpu-ppc-gen` | `cpus/ppc/gen` | bin | `relift-cpu-ppc`, `relift-sail` | Generates the PowerPC decode table and lifting templates from `cpus/ppc/sail` (the rems-project Sail POWER model, ported, plus relift's prelude): the PowerPC cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-rsp` | `cpus/rsp` | lib | `relift-ir` | RSP (Nintendo 64 signal processor) decoder and lifter to `relift-ir`, with templates generated from sail-cheri-mips and an RSP overlay; the vector unit (COP2) is written over the IR's lane operations | 2 |
| `relift-cpu-rsp-gen` | `cpus/rsp/gen` | bin | `relift-cpu-rsp`, `relift-sail` | Generates the RSP decode table and lifting templates from sail-cheri-mips and `cpus/rsp/gen/rsp.sail`: the RSP cut (lane builtins, DMEM lines, the divider ROMs) and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-sh` | `cpus/sh` | lib | `relift-guest`, `relift-ir` | Hitachi SuperH decoder and lifter to `relift-ir` over the decode table and templates generated from our own Sail model (`cpus/sh/sail/sh2.sail`, the SH-2 of the SH7604; an SH-4 overlay adds its encodings) and the `Frontend` for the C emitter | 2 |
| `relift-cpu-sh-gen` | `cpus/sh/gen` | bin | `relift-cpu-sh`, `relift-sail` | Generates the SuperH decode table (`cpus/sh/src/decode/generated.rs`) and lifting templates (`cpus/sh/src/lift/generated.rs`) from our Sail models (`cpus/sh/sail/sh2.sail` and the per-variant overlays) over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-sm83` | `cpus/sm83` | lib | `relift-guest`, `relift-ir` | SM83 (Game Boy and Game Boy Color) decoder, opcode table (length, M-cycles taken and not taken, flags, bus access per cycle) and lifter to `relift-ir`, with templates generated from the SM83 Sail model | 2 |
| `relift-cpu-sm83-gen` | `cpus/sm83/gen` | bin | `relift-cpu-sm83`, `relift-sail` | Generates the SM83 lifting templates (`cpus/sm83/src/lift/sail/generated.rs`) from our Sail model `cpus/sm83/sail/sm83.sail`: the SM83 cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-spu` | `cpus/spu` | lib | `relift-ir` | Cell SPU decoder and lifter to `relift-ir` over templates generated from relift's Sail model of the SPU ISA (memory, constant, integer, logical, shift and rotate classes); no guest uses it yet | 2 |
| `relift-cpu-spu-gen` | `cpus/spu/gen` | bin | `relift-cpu-spu`, `relift-sail` | Generates the SPU decode table and lifting templates from `cpus/spu/sail` (relift's own Sail model of the SPU ISA): the SPU cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-cpu-tlcs900h` | `cpus/tlcs900h` | lib | `relift-guest`, `relift-ir` | TLCS-900/H decoder, lifter to `relift-ir` over the templates generated from the TLCS-900/H Sail model (every page by operand size, the register banks, the interrupt entries and the clock and width of every bus access) and the `Frontend` for the C emitter; no guest uses it yet | 2 |
| `relift-cpu-tlcs900h-gen` | `cpus/tlcs900h/gen` | bin | `relift-cpu-tlcs900h`, `relift-sail` | Generates the TLCS-900/H lifting templates (`cpus/tlcs900h/src/lift/generated.rs`) from our Sail model `cpus/tlcs900h/sail/tlcs900h.sail`: the TLCS-900/H cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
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
| `relift-cpu-z80` | `cpus/z80` | lib | `relift-guest`, `relift-ir` | Z80 (NMOS) decoder, lifter to `relift-ir` over the templates generated from the Z80 Sail model (every page, the interrupt entries, port intrinsics and the T-state of every bus access) and the `Frontend` for the C emitter; no guest uses it yet | 2 |
| `relift-cpu-z80-gen` | `cpus/z80/gen` | bin | `relift-cache`, `relift-cpu-z80`, `relift-sail` | Generates the Z80 lifting templates (`cpus/z80/src/lift/generated.rs`) from our Sail model `cpus/z80/sail/z80.sail`: the Z80 cut and `Form` over `relift-sail`; run by hand, linked by nothing | 3 |
| `relift-diff` | `core/diff` | lib |  | The wire protocol, page cache and comparison of `relift diff`: one guest function run in a reference engine from a live process's state and compared with the lifted code's registers and pages; no CPU | 0 |
| `relift-diskimg` | `core/diskimg` | lib, bin |  | Floppy and hard disk image formats as one track and sector model: D88, D77, FDI, HDM, NFD, 2D, DIM, XDF, raw IMG, DSK and Extended DSK floppies, HDI, NHD, THD and raw hard disks, each with a lossless writer, and the runtime's RLFLOPPY track file; reads bytes only | 0 |
| `relift-emit` | `core/emit` | lib | `relift-guest`, `relift-ir`, `relift-proc` | IR to C, shards, `#line` and listings, memory strategy per host target | 2 |
| `relift-emit-check` | `core/emit-check` | lib | `relift-ir` | Seeded differential test support for the C and WebAssembly emitters | 1 |
| `relift-emit-wasm` | `core/emit-wasm` | lib | `relift-guest`, `relift-ir` | IR to WebAssembly modules that share one memory and one funcref table (`docs/abi.md` section 15); not linked by `relift` yet; its tests run the modules in wasmtime against the IR interpreter | 2 |
| `relift-esp32-formats` | `guests/esp32/formats` | lib |  | ESP32 firmware formats: app and bootloader images (segments, checksum, SHA-256, app description), partition tables, otadata and raw flash dumps, synthetic images; reads plain bytes only | 2 |
| `relift-esp32-tools` | `guests/esp32/tools` | lib, bin | `relift-esp32-formats` | `relift-esp32`: `info` prints the kind and parsed fields of an ESP32 app image, bootloader, partition table, flash dump or ELF | 2 |
| `relift-gb` | `guests/gb/guest` | lib | `relift-cpu-sm83`, `relift-emit`, `relift-gb-analyze`, `relift-gb-formats`, `relift-guest`, `relift-ir` | The Game Boy guest: the exact-mode SM83 frontend (every access through the device library, a sync point after every instruction, `EI`, `DI`, `HALT` and `STOP` on the library's CPU) and a ROM lifted into one unit per bank, with `program.c` | 2 |
| `relift-gb-analyze` | `guests/gb/analyze` | lib | `relift-cpu-sm83`, `relift-gb-formats`, `relift-proc` | Function discovery across mapper banks: code locations are (bank, address), bank-register writes are tracked along paths, bank-switch trampolines are found and resolved at their call sites, pointers stored in RAM and jump tables in ROM are followed along proven load and store paths, a computed jump that depends on one entry register is resolved by running the function for each of its 256 values, jumps into RAM are reported; decode and control flow only | 2 |
| `relift-gb-formats` | `guests/gb/formats` | lib |  | Game Boy and Game Boy Color cartridge format: header, mapper kinds, ROM and RAM size codes, both checksums, bank layout; no dependencies | 2 |
| `relift-gb-tools` | `guests/gb/tools` | lib, bin | `relift-cpu-sm83`, `relift-gb`, `relift-gb-analyze`, `relift-gb-formats`, `relift-guest`, `relift-ir` | `relift-gbrom`: prints a ROM's header as text or JSON and validates logo, checksums and size; `functions` runs `relift-gb-analyze`; `ir` prints the IR of SM83 instructions | 2 |
| `relift-gba` | `guests/gba/guest` | lib | `relift-cpu-arm32`, `relift-emit`, `relift-gba-analyze`, `relift-guest`, `relift-ir` | The Game Boy Advance guest: the ARMv4T frontend (every access through the machine's bus, fetch and refill costs, SWI as a trap, a sync point after every instruction), and a ROM, discovered by `relift-gba-analyze`, lifted into one unit with its RAM copies, with `program.c` | 2 |
| `relift-gba-analyze` | `guests/gba/analyze` | lib | `relift-cpu-arm32`, `relift-cpu-arm32-analyze`, `relift-gba-formats` | Game Boy Advance function discovery: `relift-cpu-arm32-analyze` with the GBA memory map, cartridge ROM mirrors, IRQ vector, BIOS calls (`CpuSet`, `CpuFastSet`, resets) and DMA, from the reset entry or a multiboot image in work RAM | 2 |
| `relift-gba-formats` | `guests/gba/formats` | lib |  | Game Boy Advance cartridge format: header, complement check, logo hash, size and mirror rules with the open-bus read, save library strings, the multiboot entry; reads bytes only | 2 |
| `relift-gba-tools` | `guests/gba/tools` | lib, bin | `relift-gba-analyze`, `relift-gba-formats` | `relift-gbarom`: prints a ROM header as text or JSON, validates logo hash, complement and size, lists the save library strings and the multiboot entry; `functions` runs `relift-gba-analyze`, as a cartridge or with `--multiboot` from work RAM | 2 |
| `relift-gc` | `guests/gc/guest` | lib | `relift-analyze`, `relift-cache`, `relift-cpu-ppc`, `relift-emit`, `relift-gc-formats`, `relift-gpu-flipper`, `relift-guest`, `relift-ir`, `relift-liftcache` | The GameCube guest: the Gekko frontend for the runtime's GameCube layer (plain memory in MEM1's cached window, every other access through the machine), HLE boot of a DOL into MEM1 as the IPL leaves it, a bus for the IR interpreter with MEM1 and the IPL chip's debug UART on EXI channel 0, and the build-time boot trace that lifts the code a DOL's start-up writes to the exception vectors at its destination | 2 |
| `relift-gc-formats` | `guests/gc/formats` | lib |  | GameCube and Wii executable formats: the DOL (text and data sections, BSS, entry); reads bytes only | 2 |
| `relift-genesis-analyze` | `guests/genesis/analyze` | lib | `relift-cpu-m68k`, `relift-cpu-z80`, `relift-genesis-formats`, `relift-ir` | Build-time Mega Drive and Genesis code discovery: 68000 code from the vectors over abstract values of the lifted IR (tables, pushed returns, RAM code pointers, halt stops), the Z80 driver images the 68000 uploads, recovered by running the writers, and Z80 discovery over them | 2 |
| `relift-genesis-formats` | `guests/genesis/formats` | lib |  | Genesis and Mega Drive cartridge format: raw and interleaved .smd images, the $100-$1FF header with its checksum, system detection (Genesis or 32X), the SRAM and EEPROM descriptor, region field, a static mapper guess; reads bytes only | 2 |
| `relift-genesis-tools` | `guests/genesis/tools` | lib, bin | `relift-cache`, `relift-genesis-analyze`, `relift-genesis-formats` | `relift-mdrom`: `info` prints a Genesis or Mega Drive ROM's container, header, checksum, system, region and mapper guess as text or JSON; `functions` runs `relift-genesis-analyze` (68000 code, Z80 driver images) | 2 |
| `relift-gpu-apigen` | `gpus/apigen` | lib, bin | `relift-cache` | `relift-vkgen`: generates the GPU-API forwarding C (Vulkan for AArch64 and i386 guests, OpenGL, GLX and EGL for i386) from the pinned Khronos registries; nothing depends on it | 2 |
| `relift-gpu-flipper` | `gpus/flipper` | lib | `relift-gpu-nv` | The GameCube's Flipper and the Wii's Hollywood GPU: its command stream decoded into register loads and draws | 2 |
| `relift-gpu-latte` | `gpus/latte` | lib |  | The Wii U GPU (Latte, an AMD R7xx part): its register table from AMD's public R6xx/R7xx 3D register guide, and GX2 surface sizes and tiling | 2 |
| `relift-gpu-nv` | `gpus/nv` | lib |  | What the NVIDIA shader front ends share: decoded instructions with nvdisasm's text form, programs, and the translator from them to SPIR-V | 2 |
| `relift-gpu-nv40` | `gpus/nv40` | lib | `relift-gpu-nv` | NVIDIA NV40-family (PS3 RSX) vertex and fragment program microcode: decoder, listing, RSXS (.vpo/.fpo) container parser and translation to SPIR-V | 2 |
| `relift-gpu-pica` | `gpus/pica` | lib | `relift-gpu-nv` | DMP PICA200 (Nintendo 3DS) GPU: shader opcode tables from 3dbrew, decoder, picasso-style listing, SHBIN (DVLB/DVLP/DVLE) parser and vertex shaders to SPIR-V with exact 24-bit float arithmetic; the internal registers of texturing and the fragment stage, the texture combiners, fog, alpha test and fragment lighting as SPIR-V, the output merger as Vulkan state with a Rust reference, and the texture and framebuffer formats (Morton tiles, ETC1/ETC1A4) | 2 |
| `relift-gpu-r700` | `gpus/r700` | lib | `relift-gpu-nv` | AMD R600/R700 (Wii U Latte) shader microcode: ISA tables from AMD's R700-Family ISA document, decoder, GX2-style listing, GFD (.gsh) parser and translation to SPIR-V | 2 |
| `relift-gpu-sm53` | `gpus/sm53` | lib | `relift-gpu-nv` | NVIDIA SM53 (Maxwell GM20B, Switch) SASS: NVN programs, bundles and instruction forms; patterns from Ryujinx and envytools (MIT) | 2 |
| `relift-gpu-sm86` | `gpus/sm86` | lib | `relift-gpu-nv` | NVIDIA SM86 (Ampere, Switch 2) SASS decoder into relift-gpu-nv instructions with nvdisasm's text form; field positions from Mesa NAK (MIT) | 2 |
| `relift-gpu-spvi` | `gpus/spvi` | lib |  | A small SPIR-V interpreter for the compute programs relift's GPU translator emits: the known-answer tests and GPU replay run translations on the CPU with it | 2 |
| `relift-gpu-table` | `gpus/table` | lib | `relift-cache`, `relift-gpu-nv`, `relift-gpu-sm53`, `relift-gpu-sm86`, `relift-proc` | A Switch game's shader table: translates its recorded SM86 (Switch 2) or SM53 (Switch 1) programs for one device's capabilities into the tables the runtime reads, with the translator stamp; shared by relift and the on-device translator | 2 |
| `relift-guest` | `core/guest` | lib | `relift-ir` | The guest contract and vocabulary, including the `Naming` trait a guest implements for its symbol scheme | 1 |
| `relift-http` | `core/http` | lib |  | Native HTTP client for relift downloads | 0 |
| `relift-info` | `core/info` | lib |  | The self-description of a built binary: the `--relift-info` JSON document in sections (identity, needs, settings, input, mods, save), its embedding in the binary and its reader; read by `relift info` and by launchers | 0 |
| `relift-input` | `core/input` | lib | `relift-info` | The input model: ports, controls, `bind.<port>.<control>` bindings, extra ports from `relift.toml` or a mod, the self-description `input` section and the C port declarations | 2 |
| `relift-intv-formats` | `guests/intv/formats` | lib |  | Intellivision cartridge formats: BIN with or without a CFG (mapping, PAGE, preload, memattr, bankswitch, vars), Intellicart and CC3 .ROM with its access and fine tables, CRC-16 checks and metadata tags, and LUIGI with its tables, packed data hunks and metadata, all read into one memory map with the ECS, Intellivoice and JLP flags; reads bytes only and refuses encrypted LUIGI | 2 |
| `relift-intv-tools` | `guests/intv/tools` | lib, bin | `relift-intv-formats` | `relift-intvrom`: `info` prints an Intellivision cartridge's format, memory map, pages, bankswitched windows, RAM, features and notes as text or JSON | 2 |
| `relift-ios` | `guests/ios/guest` | lib | `relift-ios-formats`, `relift-macos`, `relift-macos-formats`, `relift-objfile` | The iOS guest: an iOS or Mac Catalyst app's image closure over the macOS shared cache, /System/iOSSupport and the app's embedded frameworks | 2 |
| `relift-ios-formats` | `guests/ios/formats` | lib | `relift-objfile` | iOS and iPadOS app files for the iOS guest: an IPA or extracted .app, its Info.plist, embedded frameworks and the Mach-O platform and encryption checks | 2 |
| `relift-ir` | `core/ir` | lib |  | Guest-neutral IR: values, ops, explicit flags, memory ops with width, endianness and ordering; cycle ticks, I/O accesses, sync points and code banks for hardware-register guests | 0 |
| `relift-jaguar-formats` | `guests/jaguar/formats` | lib |  | Atari Jaguar image format: cartridge ROM at $800000 with entry and header area, DRI ABS and COFF homebrew executables, raw binaries with a load address; reads bytes only | 2 |
| `relift-jaguar-tools` | `guests/jaguar/tools` | lib, bin | `relift-jaguar-formats` | `relift-jagrom`: `info` prints an image's layout, headers and regions as text or JSON | 2 |
| `relift-keyguard` | `relift/keyguard` | bin | `relift-proc` | Checks distribution files for forbidden Wii common-key fingerprints | 3 |
| `relift-liftcache` | `core/liftcache` | lib | `relift-analyze`, `relift-cache`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-proc` | What the analyzer and the emitter made, kept between builds for every guest: per-module outlines and the emit store | 2 |
| `relift-linux` | `guests/linux/guest` | lib | `relift-analyze`, `relift-cpu-arm64`, `relift-cpu-ppc`, `relift-cpu-x86`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-liftcache`, `relift-objfile`, `relift-proc` | The Linux guest: static and dynamically linked aarch64, i386 and x86-64 ELF programs and static 32-bit PowerPC ones over `relift-objfile`, `relift-cpu-arm64`, `relift-cpu-x86` and `relift-cpu-ppc` | 2 |
| `relift-linux-thunkgen` | `guests/linux/thunkgen` | lib, bin | `relift-cache`, `relift-proc` | `relift-thunkgen`: generates the thunks that let lifted i386 Linux programs call the host's 64-bit libraries, from headers or API registries; standalone (nothing depends on it) | 2 |
| `relift-lynx-formats` | `guests/lynx/formats` | lib |  | Atari Lynx cartridge format: the `.lnx` header, headerless `.lyx` images by size, BLL homebrew `.o`/`.com` programs, and the located (never decrypted) boot loader block; reads bytes only | 2 |
| `relift-lynx-tools` | `guests/lynx/tools` | lib, bin | `relift-lynx-formats` | `relift-lynxrom`: `info` prints an image's layout, headers and regions as text or JSON | 2 |
| `relift-macos` | `guests/macos/guest` | lib | `relift-analyze`, `relift-cpu-arm64`, `relift-cpu-x86`, `relift-emit`, `relift-guest`, `relift-macos-formats`, `relift-objfile`, `relift-proc` | The macOS guest: Mach-O programs and the shared-cache images they load, lifted over `relift-objfile`, `relift-macos-formats` and the ARM64 and x86-64 frontends | 2 |
| `relift-macos-formats` | `guests/macos/formats` | lib | `relift-objfile` | macOS file formats beyond Mach-O itself: the dyld shared cache and its subcaches, slide info and the images inside | 2 |
| `relift-manifest` | `core/manifest` | lib |  | `relift.toml` types: core keys plus a guest-owned section | 2 |
| `relift-n64` | `guests/n64/guest` | lib | `relift-cpu-mips`, `relift-cpu-rsp`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-n64-analyze`, `relift-n64-formats` | The Nintendo 64 guest: the VR4300 frontend for the runtime's N64 layer (RDRAM as plain memory and every other address through the machine, a conditional device access leaving through its guard, a cycle per instruction and a sync point after every block, calls that open host frames, Count reads, CP0 writes applied at the sync point, `ERET` through the runtime), and a ROM, discovered by `relift-n64-analyze`, lifted into one unit per segment linked in RDRAM with `program.c`, which lists every code run with its source, link address and hash for the runtime to bind | 2 |
| `relift-n64-analyze` | `guests/n64/analyze` | lib | `relift-cpu-mips`, `relift-cpu-rsp`, `relift-ir`, `relift-n64-formats` | Code discovery for VR4300 code: runs the lifted IR of each instruction (a branch with its delay slot) over abstract values from the boot code in DMEM and the entry the boot variant computes (or the segments of an ELF image an unknown boot code loads), the exception vectors and trampolines; follows calls, returns through the entry `ra`, tail calls, `ERET` to `EPC`, bounded jump and call tables and stored code addresses; tracks the PI and SP DMA registers along paths and through callee summaries, maps each constant PI DMA's cartridge bytes, and the words a constant copy loop moves, at their RDRAM address and runs again to a fixed point; scans the ROM and its Yay0, Yaz0 and MIO0 streams for dense code regions, links each at the address its own `JAL` targets vote for, roots frame allocations and the words after returns, and sweeps well-supported regions; reports code units keyed by source offset, link address and a hash with relocation fields cleared, function entries, unknown targets and RSP images (SP DMA uploads and RSP code by its vector instructions) | 2 |
| `relift-n64-formats` | `guests/n64/formats` | lib |  | Nintendo 64 cartridge format: the three byte orders and normalization to big-endian, the 0x40-byte header, the boot variant named by a CRC-32 of the boot code area (hashed here), CRC1/CRC2, Yay0, Yaz0 and MIO0 decoders and a scan for their streams; reads bytes only | 2 |
| `relift-n64-tools` | `guests/n64/tools` | lib, bin | `relift-cache`, `relift-guest`, `relift-ir`, `relift-n64`, `relift-n64-analyze`, `relift-n64-formats` | `relift-n64rom`: `info` prints byte order, header, boot variant and checksum check as text or JSON, `streams` lists the compressed streams, `normalize` writes a big-endian image, `functions` runs `relift-n64-analyze`, `ir` prints the IR of MIPS and RSP words | 2 |
| `relift-names` | `core/names` | lib | `relift-guest` | Guest symbol names as host names: Itanium names remangled into `guest::<module>`, the address fallback, and the reverse map | 2 |
| `relift-native` | `core/native` | lib |  | Native execution's build-time patch table, for any guest and host of the same ISA: trap sites, the island of stubs beside a module, and the C a build links | 0 |
| `relift-nds` | `guests/nds/guest` | lib | `relift-cpu-arm32`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-nds-analyze`, `relift-nds-formats` | The Nintendo DS guest: the frontend of both CPUs over `relift-cpu-arm32` | 2 |
| `relift-nds-analyze` | `guests/nds/analyze` | lib | `relift-cpu-arm32-analyze`, `relift-nds-formats` | Nintendo DS function discovery: `relift-cpu-arm32-analyze` with the ARM9 (ARMv5TE) and ARM7 (ARMv4T) memory maps, BIOS calls, DMA and IRQ slots; one run per unit (each static binary with its code autoload blocks, each overlay, known by id and content hash, over its processor's static binary), calls into other overlays taken to return, and calls between units fed back as entries until no new one appears | 2 |
| `relift-nds-formats` | `guests/nds/formats` | lib |  | Nintendo DS cartridge format: header with its CRC16s and logo hash, the SDK module parameters (ARM9 footer, marker words, the ARM7 literal-pool search), BLZ compression, static binaries with their autoload blocks, overlay tables and overlay files, file allocation and name tables; decrypted images only, reads bytes only | 2 |
| `relift-nds-tools` | `guests/nds/tools` | lib, bin | `relift-cache`, `relift-nds-analyze`, `relift-nds-formats` | `relift-ndsrom`: `header` prints the header as text or JSON with its checks, `units` lists and hashes every decompressed static, autoload and overlay unit, `extract` writes them with a `units.json`, `files` lists the file system, `functions` finds the functions of every unit with `relift-nds-analyze` and writes a report per unit | 2 |
| `relift-neogeo-formats` | `guests/neogeo/formats` | lib |  | Neo Geo cartridge sets (TerraOnion .neo container and loose P/S/M1/V/C files, P byte order, refusal of encrypted sets) and Neo Geo CD (cue sheet, ISO 9660, IPL.TXT); decrypted data only, reads bytes only | 2 |
| `relift-neogeo-tools` | `guests/neogeo/tools` | lib, bin | `relift-neogeo-formats` | `relift-neorom`: `info` prints a Neo Geo cartridge set (.neo or a folder of loose ROMs) or a Neo Geo CD (cue sheet) as text or JSON | 2 |
| `relift-ngp` | `guests/ngp/guest` | lib | `relift-cpu-tlcs900h`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-ngp-analyze` | Neo Geo Pocket guest: the lifted units of a cartridge (one per flash chip, the interrupt entries and each form of the code in work RAM), their dispatch entries and the program file that runs them on the machine with the BIOS in C | 2 |
| `relift-ngp-analyze` | `guests/ngp/analyze` | lib | `relift-cpu-tlcs900h`, `relift-ir` | Neo Geo Pocket code discovery over the lifted TLCS-900/H IR: value sets of registers and memory from the cartridge entry, the user interrupt vectors, the BIOS tables, bounded jump tables and code copied to RAM; reports misses, never interprets | 2 |
| `relift-ngp-formats` | `guests/ngp/formats` | lib |  | Neo Geo Pocket and Pocket Color cartridge format: header, flash sizes and chip split, synthetic images; reads bytes only | 2 |
| `relift-ngp-tools` | `guests/ngp/tools` | lib, bin | `relift-ngp-formats` | `relift-ngprom`: `info` prints a Neo Geo Pocket cartridge's header and flash layout as text or JSON | 2 |
| `relift-objfile` | `core/objfile` | lib |  | Executable and library file formats (ELF now, PE and Mach-O later): segments, sections, symbols, relocations, dynamic tags, entry, TLS, unwind tables and the code addresses a file names | 1 |
| `relift-odyssey2-formats` | `guests/odyssey2/formats` | lib |  | Odyssey 2 / Videopac cartridge format: no header, the board (standard 2 KiB pages on P1, 3 KiB pages, the Videopac+ latch board, the P2 data board) from the image size, an override and an ambiguity report, and the 1 KiB 8048 BIOS size check; reads bytes only | 2 |
| `relift-odyssey2-tools` | `guests/odyssey2/tools` | lib, bin | `relift-odyssey2-formats` | `relift-odyssey2rom`: `info` prints a Odyssey 2 / Videopac cartridge's size, board, pages or RAM and the reasons and alternatives behind the choice as text or JSON; `bios` checks a user-supplied BIOS image's size | 2 |
| `relift-palm-formats` | `guests/palm/formats` | lib |  | Palm OS database files: PDB, PRC and PQA headers, attributes, record and resource lists, app info, categories, dates and the 68k app resources (code 0, data 0, pref), bitmap families and fonts; reads bytes only | 2 |
| `relift-palm-tools` | `guests/palm/tools` | lib, bin | `relift-cache`, `relift-palm-formats` | `relift-palmdb`: `info`, `records`, `resources`, `code`, `bitmaps` and `fonts` print a Palm OS database's header, entries, 68k app resources, bitmap families and fonts as text or JSON; `bitmap` writes one bitmap as a PNG | 2 |
| `relift-patch` | `core/patch` | lib |  | Binary patch formats IPS, IPS32, UPS and BPS applied to a byte image, with the ranges each patch wrote | 0 |
| `relift-pc98-formats` | `guests/pc98/formats` | lib | `relift-diskimg` | PC-98 disk and file formats on top of relift-diskimg: boot sector and partition table, FAT12 and FAT16 read-only volumes with NEC 2HD geometry, MZ EXE and COM headers, and FONT.ROM and font.bmp layout validation; reads bytes only | 2 |
| `relift-pc98-tools` | `guests/pc98/tools` | lib, bin | `relift-diskimg`, `relift-pc98-formats` | `relift-pc98disk`: `info`, `ls`, `cat`, `exe` and `font` print a PC-98 disk image's layout, partitions and BPB, list and extract FAT files, and show MZ, COM and font ROM headers as text or JSON | 2 |
| `relift-pce-formats` | `guests/pce/formats` | lib |  | PC Engine / TurboGrafx-16 HuCard format: copier header, bit-reversed dumps, size and mirroring layout, the Street Fighter II mapper, SuperGrafx flag, system card size check; reads bytes only | 2 |
| `relift-pce-tools` | `guests/pce/tools` | lib, bin | `relift-pce-formats` | `relift-pcerom`: `info` prints an image's layout, headers and regions as text or JSON | 2 |
| `relift-proc` | `core/proc` | lib |  | The one subprocess runner | 0 |
| `relift-progress` | `core/progress` | lib |  | Progress output for `build` and `import`: live lines on a terminal, throttled plain lines elsewhere, color rules (`--color`, `NO_COLOR`, `TERM=dumb`), time from an injected clock | 0 |
| `relift-prompts` | `core/prompts` | lib | `relift-input` | Button prompts for any guest: each controller family's glyph per host input (Kenney's Input Prompts, CC0, and relift's own for what Kenney lacks), the `[prompts]` table of relift.toml, the overlay a run picks from, and font backends that add the glyphs to a game's font | 2 |
| `relift-ps1` | `guests/ps1/guest` | lib | `relift-analyze`, `relift-cpu-mips`, `relift-emit`, `relift-guest`, `relift-ir` | The PlayStation guest: the R3000A frontend for the runtime's PS1 layer (RAM as plain memory and every other address through the machine, exact load delay with twin blocks only where a load leaves a block, calls that open host frames, a sync point after every block) and a PS-EXE lifted by discovery with twins at return addresses and jump-table targets | 2 |
| `relift-ps2` | `guests/ps2/guest` | lib | `relift-analyze`, `relift-cpu-mips`, `relift-emit`, `relift-guest`, `relift-ir` | The PlayStation 2 guest: the R5900 frontend for the runtime's EE layer (RAM and the scratchpad as plain memory, every other address through the machine, calls that open host frames, the kernel's system calls and exceptions through the runtime) and an EE ELF lifted by discovery | 2 |
| `relift-ps3` | `guests/ps3/guest` | lib | `relift-analyze`, `relift-cpu-ppc`, `relift-cpu-spu`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-ps3-formats` | The PlayStation 3 guest: decrypted PPU programs discovered and lifted to C over relift-ps3-formats and relift-cpu-ppc (the Cell PPE), and an SDK sample run on the IR interpreter | 2 |
| `relift-ps3-formats` | `guests/ps3/formats` | lib |  | PlayStation 3 executable format: decrypted PPU ELF64 files with their process and PRX parameters, import and export library tables, FNIDs, embedded SPU ELFs and the PARAM.SFO of a game tree; reads bytes only | 2 |
| `relift-psp` | `guests/psp/guest` | lib | `relift-analyze`, `relift-cpu-mips`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-psp-formats` | The PlayStation Portable guest: the Allegrex frontend for the runtime's PSP layer (RAM, the scratchpad and VRAM as plain memory, calls that open host frames, import stubs as HLE calls by library and NID) and a decrypted ELF or PRX module relocated at a fixed base and lifted by discovery | 2 |
| `relift-psp-formats` | `guests/psp/formats` | lib | `relift-sfo` | PlayStation Portable file formats: EBOOT.PBP, PARAM.SFO, ELF and PRX modules (module info, import and export tables by NID, relocations), UMD ISO 9660 and extracted trees; reads decrypted bytes only | 2 |
| `relift-rtables` | `core/rtables` | lib | `relift-ir` | The data form of the Sail lifting templates and its interpreter: tables of builder and state operations that a CPU's lifter runs while relift lifts, in place of generated code. Lift time only; nothing in emitted code or the runtime uses it | 0 |
| `relift-rtcode` | `core/rtcode` | lib | `relift-guest`, `relift-ir` | Code written at run time: decodes guest code through a CPU frontend into the IR and runs it with the reference interpreter, with a block cache checked against code page generations; knows no CPU and no guest | 2 |
| `relift-rtjit` | `core/rtjit` | lib | `relift-ir` | The in-process code generator for code written at run time (`.work/design/guest-jit.md`): IR blocks to host machine code with Cranelift, into memory the runtime owns and keeps write-xor-execute; never built for iOS, where the interpreter is the only run-time tier | 2 |
| `relift-sail` | `core/sail` | lib |  | The shared Sail frontend of the template generators: parser, model tables and the staged evaluator that turns the semantics of one encoding into a lifting template body. A CPU implements `eval::Cpu` (the cut line, register setup) and `stage::Form` (its encodings and decode groups) in its generator crate; names no CPU and no guest | 0 |
| `relift-saturn-formats` | `guests/saturn/formats` | lib |  | Sega Saturn disc import: ISO, BIN/CUE and raw sector readers with the track table, the IP.BIN system area header, and the ISO 9660 tree with the 1st read file; reads bytes only, CHD is not read | 2 |
| `relift-saturn-tools` | `guests/saturn/tools` | bin | `relift-cache`, `relift-saturn-formats` | `relift-saturn`: prints a Saturn disc's IP.BIN header, track table and 1st read file as text or JSON, and lists or extracts the ISO 9660 files | 2 |
| `relift-sfo` | `core/sfo` | lib |  | The PARAM.SFO container shared by the Sony handheld guests: header, key and data tables, string and integer values; reads bytes only | 0 |
| `relift-sms` | `guests/sms/guest` | lib | `relift-cpu-z80`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-sms-formats` | The Master System and Game Gear guest: the Z80 frontend for the | 2 |
| `relift-sms-analyze` | `guests/sms/analyze` | lib | `relift-cpu-z80`, `relift-ir`, `relift-sms-formats` |  | 2 |
| `relift-sms-formats` | `guests/sms/formats` | lib |  | Master System, Game Gear and SG-1000 cartridge format: size and bank layout with odd sizes and the copier header, the `TMR SEGA` header and export BIOS checksum, the Codemasters header and checksum, system detection, a static mapper guess; reads bytes only | 2 |
| `relift-sms-tools` | `guests/sms/tools` | lib, bin | `relift-cache`, `relift-sms`, `relift-sms-analyze`, `relift-sms-formats` | `relift-smsrom`: `info` prints a ROM's layout, headers, checksums, system and mapper guess as text or JSON | 2 |
| `relift-supervision-formats` | `guests/supervision/formats` | lib |  | Watara Supervision cartridge format: no header, the 16 KiB bank layout (banked window at 0x8000, the last bank fixed at 0xC000, mirrors for small images) from the image size; reads bytes only | 2 |
| `relift-supervision-tools` | `guests/supervision/tools` | lib, bin | `relift-supervision-formats` | `relift-svrom`: `info` prints a Supervision cartridge's size, banks and vectors as text or JSON | 2 |
| `relift-switch` | `guests/switch/guest` | lib | `relift-cpu-arm64`, `relift-guest`, `relift-ir`, `relift-names`, `relift-native`, `relift-objfile`, `relift-switch-formats` | The Switch guest, over its formats and `relift-cpu-arm64` | 2 |
| `relift-switch-fonts` | `guests/switch/fonts` | lib |  | The open fallback for the console's shared fonts: Noto variable fonts subset to each font type's standard character set and instanced at regular weight | 2 |
| `relift-switch-formats` | `guests/switch/formats` | lib | `relift-cache` | Decrypted Switch formats (romfs, NSO, NRO, NPDM, NUP) and the import of a `.nup` or an extracted dump tree | 2 |
| `relift-switch-shaders` | `guests/switch/shaders` | lib, bin | `relift-cache`, `relift-gpu-nv`, `relift-gpu-sm53`, `relift-gpu-sm86`, `relift-proc`, `relift-switch-formats` | `relift-shaders scan`: finds every NVIDIA SM86 (Switch 2) or SM53 (Switch 1) shader program in a NUP, an extracted tree or an import folder, by content (zstd with the game's dictionaries, zlib and gzip streams at any offset, SARC, Yaz0, UnityFS, BNSH, agl BAHS, sead bin, NSO), deduplicated, cached per file and parallel | 2 |
| `relift-switch-tools` | `guests/switch/tools` | lib, bin | `relift-cache`, `relift-cpu-arm64`, `relift-ir`, `relift-switch-formats` | `relift-romfs`, `relift-nso`, `relift-npdm`, `relift-nro`, `relift-nup`: thin tools over the formats crate; `relift-ir` prints the IR of A64 words or NSO symbols | 2 |
| `relift-testguest` | `testguest` | lib | `relift-ir` | Tiny synthetic guest the core is tested against | 2 |
| `relift-vita-formats` | `guests/vita/formats` | lib | `relift-sfo` | PS Vita executable formats: the SCE header of a decrypted SELF, ELF32 ARM with SCE extensions, module info, NID exports and imports, SCE relocations and the load function, PARAM.SFO and the app tree; decrypted inputs only, reads bytes only | 2 |
| `relift-wasm` | `guests/wasm/guest` | lib | `relift-emit`, `relift-guest`, `relift-ir`, `relift-wasm-formats` | The WebAssembly guest: a validated module lifted ahead of time, one IR block per instruction at its module offset, operand stack and locals as a register window, traps as guards, emitted as C with call thunks, tables and instantiation for runtime/cpus/wasm | 2 |
| `relift-wasm-formats` | `guests/wasm/formats` | lib |  | WebAssembly module format: the binary parser and validator (Wasm 2.0 with SIMD, over wasmparser) and the module as relift reads it: types, imports, functions with their body ranges, tables, memories, globals, exports, start, element and data segments; reads bytes only | 2 |
| `relift-wiiu` | `guests/wiiu/guest` | lib | `relift-analyze`, `relift-cpu-ppc`, `relift-emit`, `relift-guest`, `relift-wiiu-formats` | The Wii U guest: Cafe OS RPX programs over relift-wiiu-formats and relift-cpu-ppc (the Espresso is a 750CL) | 2 |
| `relift-wiiu-formats` | `guests/wiiu/formats` | lib |  | Wii U executable format: RPX and RPL files (ELF with deflated sections, import and export sections, CRC table, file info), their relocations and imports; decrypted inputs only, reads bytes only | 2 |
| `relift-windows` | `guests/windows/guest` | lib | `relift-analyze`, `relift-cpu-x86`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-objfile`, `relift-proc` | The Windows guest: x86-64 PE programs lifted over `relift-objfile` and `relift-cpu-x86`, written back as host PE images of the same layout that run against the real system DLLs | 2 |
| `relift-windows-thunkgen` | `guests/windows/thunkgen` | lib, bin | `relift-cache` | `relift-win-thunkgen`: reads the Win32 metadata (windows-rs's Windows.Win32.winmd, pinned by sha256) and writes the Windows guest's callback table; standalone (nothing depends on it) | 2 |
| `relift-ws-formats` | `guests/ws/formats` | lib |  | WonderSwan and WonderSwan Color cartridge format: the footer (entry jump, publisher, color flag, ROM size, save type, orientation, bus width, mapper, checksum) and synthetic images; reads bytes only | 2 |
| `relift-xbox` | `guests/xbox/guest` | lib | `relift-analyze`, `relift-cpu-x86`, `relift-emit`, `relift-guest`, `relift-ir`, `relift-xbox-formats` | The original Xbox guest: an XBE as a program image (sections, entry, TLS callbacks, code pointers, kernel import slots by ordinal) lifted over the 32-bit x86 frontend into C | 2 |
| `relift-xbox-formats` | `guests/xbox/formats` | lib |  | Original Xbox file formats: the XBE executable (image header, sections, certificate, TLS, kernel thunks, the mapped image) and the XDVDFS disc file system; reads bytes only | 2 |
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
