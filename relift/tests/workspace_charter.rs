//! The workspace charter: every crate's dependency ceiling, its band read from
//! its manifest, and the folder cut edges, read from one `cargo metadata`.
//!
//! Ceilings are judged on DECLARED dependencies (`packages[].dependencies`),
//! which are feature- and platform-independent, so no feature selection or
//! host target can hide an entry. The cut edges are judged on the RESOLVED
//! graph (`resolve.nodes`) over every target, walked as closures: a check of
//! direct names would pass while an indirect route brings the whole of a
//! forbidden crate back. The first hop out of a member may be of any kind
//! (its tests compile what its dev-dependencies reach); later hops are normal
//! or build, which is what Cargo makes transitive.
//!
//! The cut edges are folder rules read from each member's manifest path, so a
//! new crate under `core/` or `guests/` is covered without editing this file.
//! Every absence rule has a presence control beside it, so an empty walk or a
//! reader that reads nothing cannot pass.

use std::collections::{BTreeMap, BTreeSet, VecDeque};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;

/// The workspace root: this test's manifest dir is `relift/`.
const ROOT: &str = concat!(env!("CARGO_MANIFEST_DIR"), "/..");

#[path = "../../launcher/src/guest_catalog.rs"]
mod launcher_guests;

#[test]
fn every_registered_guest_is_in_the_launcher_catalog() {
    let mut keys: BTreeSet<_> = launcher_guests::SOURCE_GUESTS.iter().copied().collect();
    for &(key, _) in launcher_guests::IMPORTED_ONLY_GUESTS {
        assert!(keys.insert(key), "duplicate launcher guest {key}");
    }
    for guest in relift::guests::GUESTS {
        assert!(keys.remove(guest.key), "launcher is missing {}", guest.key);
    }
    assert!(keys.is_empty(), "unregistered launcher guests: {keys:?}");
}

/// A dependency kind as `cargo metadata` spells it; `null` is normal.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
enum Kind {
    Normal,
    Dev,
    Build,
}

impl Kind {
    fn parse(value: &serde_json::Value) -> Kind {
        match value.as_str() {
            None => Kind::Normal,
            Some("dev") => Kind::Dev,
            Some("build") => Kind::Build,
            Some(other) => {
                panic!("cargo metadata spells a dependency kind this reader does not know: {other}")
            }
        }
    }

    fn label(self) -> &'static str {
        match self {
            Kind::Normal => "normal",
            Kind::Dev => "dev",
            Kind::Build => "build",
        }
    }
}

/// One crate's charter row. An empty list is a rule with no entries, not a
/// rule that is skipped: every declared dependency must be listed here.
struct Charter {
    member: &'static str,
    /// What the crate is, printed when its row breaks.
    why: &'static str,
    normal: &'static [&'static str],
    dev: &'static [&'static str],
    build: &'static [&'static str],
}

const NONE: &[&str] = &[];

/// Members in a folder under `cpus/<cpu>/` that are frontends of their own
/// (a variant with a separate build), not parts of the folder's frontend.
const OWN_FRONTEND: &[&str] = &["cpus/x86/v30mz"];

/// Members that ship their own binaries or are not wired into `relift` yet
/// (`relift-emit-wasm` until a browser build uses it), so the reachability controls skip them; the
/// absence walks still cover them.
const STANDALONE: &[&str] = &[
    "relift-testguest",
    "relift-cpu-arm32",
    "relift-cpu-mips",
    "relift-cpu-riscv",
    "relift-cpu-x86",
    "relift-cpu-z80",
    "relift-cpu-z80-analyze",
    "relift-cpu-avm2",
    "relift-cpu-dalvik",
    "relift-cpu-jvm-testkit",
    "relift-cpu-tlcs900h",
    "relift-cpu-x86-v30mz",
    "relift-cpu-mcs48",
    "relift-cpu-f8",
    "relift-cpu-f8-asm",
    "relift-cpu-v810",
    "relift-cpu-s1c88",
    "relift-cpu-m68k",
    "relift-cpu-mos6502",
    "relift-cpu-mos6502-analyze",
    "relift-cpu-m6809",
    "relift-cpu-w65c816",
    "relift-cpu-cp1610",
    "relift-cpu-spc700",
    "relift-cpu-sh",
    "relift-cpu-rsp",
    "relift-cpu-teak",
    "relift-cpu-spu",
    "relift-emit-wasm",
    "relift-wasm",
    "relift-wasm-formats",
    "relift-flash",
    "relift-flash-formats",
    "relift-dreamcast-formats",
    "relift-android-formats",
    "relift-android",
    "relift-gb-analyze",
    "relift-gb-tools",
    "relift-gba-tools",
    "relift-gpu-amdgpu",
    "relift-gpu-flipper",
    "relift-gpu-latte",
    "relift-gpu-pica",
    "relift-gpu-r700",
    "relift-gpu-nv40",
    "relift-gpu-xenos",
    "relift-linux-thunkgen",
    "relift-n64-tools",
    "relift-ps2",
    "relift-psp",
    "relift-wiiu-formats",
    "relift-rtjit",
    "relift-nds-tools",
    "relift-ps1",
    "relift-psp-formats",
    "relift-vita-formats",
    "relift-vita-nids",
    "relift-vita-analyze",
    "relift-vita",
    "relift-3do-formats",
    "relift-3do-tools",
    "relift-cdi-formats",
    "relift-cdi-tools",
    "relift-neogeo-formats",
    "relift-xbox360-formats",
    "relift-wince",
    "relift-wince-formats",
    "relift-neogeo-tools",
    "relift-symbian-formats",
    "relift-ngp-formats",
    "relift-ngp-tools",
    "relift-cdimage",
    "relift-diskimg",
    "relift-palm-analyze",
    "relift-palm-formats",
    "relift-palm-tools",
    "relift-pc98-formats",
    "relift-pc98-tools",
    "relift-win16-formats",
    "relift-amiga-formats",
    "relift-amiga-tools",
    "relift-zx-formats",
    "relift-zx-tools",
    "relift-dreamcast-analyze",
    "relift-genesis-analyze",
    "relift-discover",
    "relift-genesis-formats",
    "relift-genesis-tools",
    "relift-a2600-formats",
    "relift-a2600-tools",
    "relift-apple2-formats",
    "relift-apple2-tools",
    "relift-intv-analyze",
    "relift-intv",
    "relift-intv-formats",
    "relift-intv-tools",
    "relift-atarist-formats",
    "relift-atarist-analyze",
    "relift-atarist-tools",
    "relift-a5200-formats",
    "relift-a5200-tools",
    "relift-esp32-formats",
    "relift-esp32-tools",
    "relift-a7800-formats",
    "relift-a7800-tools",
    "relift-x68k-formats",
    "relift-x68k-tools",
    "relift-bbc-formats",
    "relift-bbc-analyze",
    "relift-bbc-tools",
    "relift-c64-formats",
    "relift-c64-tools",
    "relift-c64-analyze",
    "relift-c64",
    "relift-c64-stage",
    "relift-nes-formats",
    "relift-nes-tools",
    "relift-odyssey2-formats",
    "relift-odyssey2-tools",
    "relift-channelf-formats",
    "relift-channelf-tools",
    "relift-supervision-formats",
    "relift-supervision-tools",
    "relift-a8-formats",
    "relift-a8-tools",
    "relift-ql-formats",
    "relift-ql-tools",
    "relift-ticalc-analyze",
    "relift-ticalc-formats",
    "relift-ticalc-tools",
    "relift-lynx-formats",
    "relift-lynx-tools",
    "relift-ws-formats",
    "relift-ws-analyze",
    "relift-ws",
    "relift-vectrex-formats",
    "relift-vectrex-tools",
    "relift-vectrex-analyze",
    "relift-vectrex",
    "relift-trs80-formats",
    "relift-trs80-tools",
    "relift-samcoupe-formats",
    "relift-samcoupe-tools",
    "relift-enterprise-formats",
    "relift-enterprise-tools",
    "relift-jaguar-formats",
    "relift-jaguar-tools",
    "relift-pce-formats",
    "relift-pce-tools",
    "relift-mac68k-formats",
    "relift-mac68k-tools",
    "relift-macppc-formats",
    "relift-macppc-tools",
    "relift-snes-formats",
    "relift-snes-tools",
    "relift-snes-analyze",
    "relift-pcfx-formats",
    "relift-pcfx-tools",
    "relift-vb-formats",
    "relift-vb-tools",
    "relift-vb-analyze",
    "relift-vb",
    "relift-pokemini-analyze",
    "relift-pokemini-formats",
    "relift-pokemini-tools",
    "relift-sms-analyze",
    "relift-sms-tools",
    "relift-fmtowns-formats",
    "relift-fmtowns-tools",
    "relift-saturn-formats",
    "relift-saturn-tools",
    "relift-segacd-formats",
    "relift-segacd-analyze",
    "relift-switch-shaders",
    "relift-switch-tools",
    "relift-wiiu",
    "relift-wiiu-formats",
    "relift-windows-thunkgen",
    "relift-xbox360",
];

const CHARTERS: &[Charter] = &[
    Charter {
        member: "relift-sfo",
        why: "the PARAM.SFO container shared by the Sony handheld guests, a leaf",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-sysfiles",
        why: "the system-file slots of each guest, read by the command, the launchers and the stages, a leaf",
        normal: &["relift-cache", "sha2"],
        dev: &["tempfile"],
        build: NONE,
    },
    Charter {
        member: "relift-info",
        why: "the self-description types shared by the tool and launchers, a leaf",
        normal: &["serde", "serde_json"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-coverage",
        why: "spec coverage: the docs/coverage tables, the status derived from the dispatch tables (syn reads the Rust ones) and the pages and progress-bar SVGs made from them, writing through relift-cache",
        normal: &["proc-macro2", "relift-cache", "syn"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-ir",
        why: "the guest-neutral IR, a leaf",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cdimage",
        why: "read-only CUE, CloneCD and ISO 9660 images shared by disc guests",
        normal: &["iso9660", "rcue"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-diskimg",
        why: "floppy and hard disk image formats as one track and sector model for every disk-booting guest: D88, D77, FDI, HDM, NFD, 2D, DIM, XDF, raw IMG, DSK and Extended DSK, HDI, NHD, THD and raw hard disks with lossless writers, the runtime's RLFLOPPY track file and the `relift-diskimg` tool; reads bytes only, no CPU and no guest",
        normal: &["clap", "serde_json"],
        dev: &["relift-cache"],
        build: NONE,
    },
    Charter {
        member: "relift-patch",
        why: "IPS, IPS32, UPS and BPS patches, a leaf",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-native",
        why: "native execution's patch table for any same-ISA guest and host: sites, island layout, the C a build links; a leaf",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cache",
        why: "the content-addressed store and the one file writer, a leaf",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-http",
        why: "native HTTPS client configuration and bounded response reads",
        normal: &["rustls", "rustls-native-certs", "ureq"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-proc",
        why: "the one subprocess runner and worker count; nix wraps Unix process resource limits",
        normal: &["nix"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-progress",
        why: "live and plain progress lines, color rules and throttling; writes to a sink it is given, a leaf",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-rtables",
        why: "the data form of the Sail lifting templates and its interpreter, run while relift lifts; lift time only, over the IR",
        normal: &["relift-ir"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-sail",
        why: "the shared Sail frontend (parser, model tables, staged evaluator) for template generators; a leaf that knows no CPU and no guest",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-diff",
        why: "the differential check's wire protocol, page cache and comparison; knows no CPU, a leaf",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-emit-check",
        why: "test-only seeded IR generation, interpretation, and mutation for both emitters",
        normal: &["relift-ir"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-guest",
        why: "the guest contract and vocabulary, over the IR only",
        normal: &["relift-ir"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-objfile",
        why: "executable and library file formats (ELF now): segments, sections, symbols, relocations, dynamic tags, unwind tables and seeds; reads bytes only, no OS and no CPU",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-analyze",
        why: "analysis generic over a CPU frontend; knows no CPU and no guest",
        normal: &["relift-guest", "relift-ir", "relift-proc"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-discover",
        why: "build-time code discovery over abstract values of the lifted IR, generic over a CPU and its memory map; knows no CPU and no guest",
        normal: &["relift-ir"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-rtcode",
        why: "code written at run time: decodes through a CPU frontend into the IR and runs it with the reference interpreter; knows no CPU and no guest",
        normal: &["relift-guest", "relift-ir"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-rtjit",
        why: "the in-process code generator for code written at run time: IR to host code with Cranelift; never built for iOS",
        normal: &[
            "cranelift-codegen",
            "cranelift-frontend",
            "relift-ir",
            "target-lexicon",
        ],
        dev: &["relift-proc"],
        build: NONE,
    },
    Charter {
        member: "relift-emit",
        why: "IR to C per host target; knows no CPU and no guest",
        normal: &["relift-guest", "relift-ir", "relift-proc"],
        dev: &["relift-cache", "relift-emit-check"],
        build: NONE,
    },
    Charter {
        member: "relift-emit-wasm",
        why: "IR to WebAssembly modules; knows no CPU and no guest; wasmtime runs its differential tests only",
        normal: &["relift-guest", "relift-ir", "wasm-encoder"],
        dev: &["relift-emit-check", "wasmtime"],
        build: NONE,
    },
    Charter {
        member: "relift-liftcache",
        why: "what the analyzer and the emitter made, kept between builds for every guest: per-module outlines and the emit store, keyed on the lifting code's hash",
        normal: &[
            "relift-analyze",
            "relift-cache",
            "relift-emit",
            "relift-guest",
            "relift-ir",
            "relift-proc",
            "sha2",
            "zstd",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-build",
        why: "toolchains and Ninja: runs compilers through relift-proc, rewrites ELF relocatables through object, and writes through relift-cache",
        normal: &["object", "relift-cache", "relift-proc"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-input",
        why: "the input model: ports, controls, bindings; reads the runtime's name table and renders the self-description section",
        normal: &["relift-info", "toml"],
        dev: &["relift-cache"],
        build: NONE,
    },
    Charter {
        member: "relift-prompts",
        why: "button prompts for any guest: Kenney's glyphs and relift's own per controller family, the [prompts] table and icon styles (serde), the font writer and overlay; the icon example exports PNGs; knows no guest",
        normal: &[
            "read-fonts",
            "relift-input",
            "serde",
            "skrifa",
            "toml",
            "write-fonts",
        ],
        dev: &["png", "relift-cache"],
        build: NONE,
    },
    Charter {
        member: "relift-stage",
        why: "the contract between the command and a guest's stage, over the guest vocabulary, the emitter's hooks, the self-description, the input model and progress output",
        normal: &[
            "relift-analyze",
            "relift-build",
            "relift-emit",
            "relift-guest",
            "relift-info",
            "relift-input",
            "relift-progress",
            "relift-sysfiles",
            "sha2",
            "toml",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-manifest",
        why: "relift.toml types; the guest owns its own section",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-arm64",
        why: "the ARM64 frontend, over the IR and the guest contract only, and its native-execution patch table",
        normal: &[
            "relift-guest",
            "relift-ir",
            "relift-native",
            "relift-rtables",
        ],
        dev: &["relift-cache"],
        build: NONE,
    },
    Charter {
        member: "relift-cpu-arm32",
        why: "the ARMv4T (GBA ARM7TDMI) decoder and lifter, over the IR only; no guest uses it yet",
        normal: &["relift-ir"],
        dev: &["relift-cache"],
        build: NONE,
    },
    Charter {
        member: "relift-cpu-mips",
        why: "the VR4300 (N64 CPU) decoder and lifter, over the IR only; no guest uses it yet",
        normal: &["relift-ir"],
        dev: &["relift-cache"],
        build: NONE,
    },
    Charter {
        member: "relift-cpu-riscv",
        why: "the RISC-V (RV64I and RV32I with M, Zicsr, Zifencei) decoder and lifter over the templates generated from the official Sail RISC-V model, over the IR only; no guest uses it yet",
        normal: &["relift-ir"],
        dev: &["relift-cache"],
        build: NONE,
    },
    Charter {
        member: "relift-cpu-spu",
        why: "the Cell SPU (PS3) decoder and lifter over the templates generated from relift's own Sail model of the SPU ISA, over the IR only; its tests read a zstd-packed console fixture; no guest uses it yet",
        normal: &["relift-ir"],
        dev: &["relift-cache", "zstd"],
        build: NONE,
    },
    Charter {
        member: "relift-cpu-ppc",
        why: "the PowerPC (Xenon, Gekko, Broadway) decoder and lifter over the templates generated from the Sail POWER model, with its emitter frontend over relift-guest",
        normal: &["relift-guest", "relift-ir"],
        dev: &["relift-cache"],
        build: NONE,
    },
    Charter {
        member: "relift-cpu-teak",
        why: "shared TeakLite II decoder and ahead-of-time lifting templates over the IR",
        normal: &["relift-ir"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-teak-frontend",
        why: "prepare word-addressed Teak program images and shared frontend bindings for the handheld DSPs",
        normal: &["relift-cpu-teak", "relift-guest", "relift-ir"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-rsp",
        why: "the RSP (N64 signal processor) decoder and lifter, its vector unit over the IR's lane operations; no guest uses it yet",
        normal: &["relift-ir"],
        dev: &["relift-cache"],
        build: NONE,
    },
    Charter {
        member: "relift-cpu-arm32-analyze",
        why: "function discovery for 32-bit Arm code across ARM and Thumb, over the arm32 lifter; the machine comes from a platform the guest gives",
        normal: &["relift-cpu-arm32", "relift-ir"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-mos6502-analyze",
        why: "discovery for 6502 family code on a machine the guest describes (pages, sources, bus-cycle switching, interrupts) over the 6502 lifter, with a build-time concrete run and RAM code versions through relift-ramcode; analysis only",
        normal: &["relift-cpu-mos6502", "relift-ir", "relift-ramcode"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-sm83",
        why: "the SM83 decoder, opcode table and frontend, over the IR and the guest contract only",
        normal: &["relift-guest", "relift-ir"],
        dev: &["relift-cache"],
        build: NONE,
    },
    Charter {
        member: "relift-gpu-apigen",
        why: "generates the runtime's GPU-API forwarding C (Vulkan, OpenGL, GLX, EGL) from the pinned Khronos registries for each guest ABI; nothing depends on it; writes through relift-cache",
        normal: &["clap", "relift-cache", "roxmltree", "sha2", "toml"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-gpu-amdgpu",
        why: "AMD GCN and RDNA shader microcode: per-generation ISA tables, decoder and LLVM-style disassembler checked against llvm-mc, plus SPIR-V lowering using relift-gpu-nv's module builder and relift-gpu-softfloat's finite FP64 emitter; its lowering tests run on relift-gpu-spvi and decode compressed trigonometric tables with zstd",
        normal: &["relift-gpu-nv", "relift-gpu-softfloat"],
        dev: &[
            "relift-cache",
            "relift-gpu-spvi",
            "relift-proc",
            "sha2",
            "zstd",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-gpu-flipper",
        why: "the GameCube's and Wii's GPU command stream decoded into register loads and draws, a leaf shared by both guests; uses NV's SPIR-V builder, libm for transforms, SipHash for cache IDs and hashbrown for freestanding caches; its tests run the vertex programs on relift-gpu-spvi",
        normal: &["hashbrown", "libm", "relift-gpu-nv", "siphasher"],
        dev: &["relift-cache", "relift-gpu-spvi", "relift-proc"],
        build: NONE,
    },
    Charter {
        member: "relift-gpu-latte",
        why: "the Wii U GPU (Latte, an AMD R7xx part): its register table from AMD's public register guide and GX2 surface sizes and tiling; a leaf of tables and arithmetic",
        normal: NONE,
        dev: &["relift-cache"],
        build: NONE,
    },
    Charter {
        member: "relift-gpu-pica",
        why: "DMP PICA200 (Nintendo 3DS) GPU: shader decoder, picasso-style listing, SHBIN parser, vertex shaders and the fixed-function fragment stage with lighting to SPIR-V, the output merger as Vulkan state with relift-gpu-nv's module builder, and texture decoding with texture2ddecoder's ETC1 blocks; its tests run the programs on relift-gpu-spvi and assemble fixtures with picasso",
        normal: &["relift-gpu-nv", "texture2ddecoder"],
        dev: &["relift-cache", "relift-gpu-spvi", "relift-proc"],
        build: NONE,
    },
    Charter {
        member: "relift-gpu-r700",
        why: "AMD R600/R700 (Wii U Latte) shader microcode: decoder, GX2-style listing, GFD parser and translation to SPIR-V with relift-gpu-nv's module builder; its tests run the programs on relift-gpu-spvi",
        normal: &["relift-gpu-nv"],
        dev: &["relift-cache", "relift-gpu-spvi", "relift-proc"],
        build: NONE,
    },
    Charter {
        member: "relift-gpu-nv40",
        why: "NVIDIA NV40-family (PS3 RSX) vertex and fragment program microcode: decoder, listing, RSXS container parser and translation to SPIR-V with relift-gpu-nv's module builder; its tests run the programs on relift-gpu-spvi",
        normal: &["relift-gpu-nv"],
        dev: &["relift-cache", "relift-gpu-spvi", "relift-proc"],
        build: NONE,
    },
    Charter {
        member: "relift-gpu-xenos",
        why: "ATI Xenos (Xbox 360 GPU) shader microcode: opcode tables, decoder and listing; its tests check the decode against Mesa's vendored a2xx disassembler built with the system C compiler",
        normal: NONE,
        dev: &["relift-cache", "relift-proc"],
        build: NONE,
    },
    Charter {
        member: "relift-gpu-nv",
        why: "what the NVIDIA front ends share: decoded instructions, programs and the translator from them to SPIR-V; reads the target device's capabilities as JSON, writes the translation table zstd-compressed",
        normal: &["relift-gpu-softfloat", "serde_json", "zstd"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-gpu-sm53",
        why: "the SM53 (Maxwell GM20B) SASS of NVN programs: code header, shader program header, bundles and instruction forms, lowered straight to relift-gpu-nv instructions",
        normal: &["relift-gpu-nv"],
        dev: &["relift-cache"],
        build: NONE,
    },
    Charter {
        member: "relift-gpu-sm86",
        why: "the SM86 (Ampere) SASS decoder into relift-gpu-nv instructions; its tests run the translator on SM86 programs",
        normal: &["relift-gpu-nv"],
        dev: &[
            "relift-cache",
            "relift-gpu-spvi",
            "relift-gpu-sm53",
            "relift-proc",
            "serde_json",
            "zstd",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-gpu-softfloat",
        why: "GPU-neutral integer emitters for exact floating-point arithmetic",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-gpu-spvi",
        why: "a small SPIR-V interpreter for the translator's compute programs; the known-answer tests and GPU replay run translations on the CPU with it",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-gpu-table",
        why: "a Switch game's shader table: translates its SM86 (Switch 2) or SM53 (Switch 1) programs for one device description into the files the runtime reads, with the translator stamp; shared by relift and the on-device translator",
        normal: &[
            "relift-cache",
            "relift-gpu-nv",
            "relift-gpu-sm53",
            "relift-gpu-sm86",
            "relift-proc",
            "serde",
            "serde_json",
            "sha2",
            "zstd",
        ],
        dev: NONE,
        build: &["sha2"],
    },
    Charter {
        member: "relift-cpu-x86",
        why: "the IA-32 decoder, lifter and frontend over the templates generated from the MIT Sail x86 model; the i386 Linux guest wires it in",
        normal: &[
            "relift-cpu-x86-rt",
            "relift-cpu-x86-t32-base-0",
            "relift-cpu-x86-t32-base-1",
            "relift-cpu-x86-t32-base-2",
            "relift-cpu-x86-t32-m0f-0",
            "relift-cpu-x86-t32-m0f-1",
            "relift-cpu-x86-t32-m0f-2",
            "relift-cpu-x86-t32-m0f38-0",
            "relift-cpu-x86-t32-m0f3a-0",
            "relift-cpu-x86-t32-sys",
            "relift-cpu-x86-t32-v0f-0",
            "relift-cpu-x86-t32-v0f-1",
            "relift-cpu-x86-t32-v0f-2",
            "relift-cpu-x86-t32-v0f38-0",
            "relift-cpu-x86-t32-v0f38-1",
            "relift-cpu-x86-t32-v0f3a-0",
            "relift-cpu-x86-t64-base-0",
            "relift-cpu-x86-t64-base-1",
            "relift-cpu-x86-t64-base-2",
            "relift-cpu-x86-t64-base-3",
            "relift-cpu-x86-t64-m0f-0",
            "relift-cpu-x86-t64-m0f-1",
            "relift-cpu-x86-t64-m0f-2",
            "relift-cpu-x86-t64-m0f-3",
            "relift-cpu-x86-t64-m0f38-0",
            "relift-cpu-x86-t64-m0f3a-0",
            "relift-cpu-x86-t64-v0f-0",
            "relift-cpu-x86-t64-v0f-1",
            "relift-cpu-x86-t64-v0f-2",
            "relift-cpu-x86-t64-v0f38-0",
            "relift-cpu-x86-t64-v0f38-1",
            "relift-cpu-x86-t64-v0f3a-0",
            "relift-guest",
            "relift-ir",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-x86-rt",
        why: "what the x86 frontend shares with its generated template crates: the decoder, the register files and the template runtime",
        normal: &["relift-ir", "relift-rtables"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-x86-t32-shared",
        why: "the statements the generated 32-bit x86 templates share (cpus/x86/gen/src/outline.rs), over the template runtime only",
        normal: &["relift-cpu-x86-rt", "relift-ir"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-x86-t64-shared",
        why: "the statements the generated 64-bit mode x86 templates share (cpus/x86/gen/src/outline.rs), over the template runtime only",
        normal: &["relift-cpu-x86-rt", "relift-ir"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: X86_TEMPLATES_32,
        why: "a crate of generated 32-bit x86 templates (cpus/x86/templates), over the template runtime and their shared statements; the generator makes and names them",
        normal: &[
            "relift-cpu-x86-rt",
            "relift-cpu-x86-t32-shared",
            "relift-ir",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-x86-t32-sys",
        why: "the generated CPL 0 system templates of relift-cpu-x86 (cpus/x86/templates/32-sys), over the template runtime; one crate with its statements inline",
        normal: &["relift-cpu-x86-rt", "relift-ir"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: X86_TEMPLATES_64,
        why: "a crate of generated 64-bit mode x86 templates (cpus/x86/templates), over the template runtime and their shared statements; the generator makes and names them",
        normal: &[
            "relift-cpu-x86-rt",
            "relift-cpu-x86-t64-shared",
            "relift-ir",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-z80",
        why: "the Z80 decoder, lifter and frontend over the templates generated from our Sail model; no guest uses it yet",
        normal: &["relift-guest", "relift-ir"],
        dev: &["relift-cache"],
        build: NONE,
    },
    Charter {
        member: "relift-cpu-avm2",
        why: "the AVM2 frontend of the Flash guest: ABC verification, Sail-based lifting, and C lowering over the AVM2 method ABI",
        normal: &["relift-guest", "relift-ir", "swf"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-dalvik",
        why: "the Dalvik bytecode decoder, lifter and frontend over the templates generated from our Sail model; no guest uses it yet",
        normal: &["relift-guest", "relift-ir"],
        dev: &["relift-cache"],
        build: NONE,
    },
    Charter {
        member: "relift-cpu-jvm",
        why: "the JVM bytecode decoder, stack pass, lifter and frontend over the templates generated from our Sail model, resolving object references at build time through the guest's resolver; no guest uses it yet",
        normal: &["relift-guest", "relift-ir"],
        dev: &["relift-cache", "relift-cpu-jvm-testkit"],
        build: NONE,
    },
    Charter {
        member: "relift-cpu-tlcs900h",
        why: "the TLCS-900/H decoder, lifter and frontend over the templates generated from our Sail model; no guest uses it yet",
        normal: &["relift-guest", "relift-ir"],
        dev: &["relift-cache"],
        build: NONE,
    },
    Charter {
        member: "relift-cpu-f8",
        why: "the Fairchild F8 (3850) decoder, lifter and frontend over the templates generated from our Sail model; no guest uses it yet",
        normal: &["relift-guest", "relift-ir"],
        dev: &["relift-cache", "serde_json"],
        build: NONE,
    },
    Charter {
        member: "relift-cpu-s1c88",
        why: "the Epson S1C88 decoder, lifter and frontend over the templates generated from our Sail model; no guest uses it yet",
        normal: &["relift-guest", "relift-ir"],
        dev: &["relift-cache", "serde_json"],
        build: NONE,
    },
    Charter {
        member: "relift-cpu-mcs48",
        why: "the MCS-48 (8048) decoder, lifter and frontend over the templates generated from our Sail model; no guest uses it yet",
        normal: &["relift-guest", "relift-ir"],
        dev: &["relift-cache", "serde_json"],
        build: NONE,
    },
    Charter {
        member: "relift-cpu-v810",
        why: "the NEC V810 decoder, lifter and frontend over the decode table and templates generated from our Sail model; no guest uses it yet",
        normal: &["relift-guest", "relift-ir"],
        dev: &["relift-cache"],
        build: NONE,
    },
    Charter {
        member: "relift-cpu-x86-v30mz",
        why: "the NEC V30MZ decoder, lifter and frontend over the templates generated from our 16-bit x86 Sail base and V30MZ overlay; no guest uses it yet",
        normal: &["relift-guest", "relift-ir"],
        dev: &["relift-cache"],
        build: NONE,
    },
    Charter {
        member: "relift-cpu-m68k",
        why: "the 68000 decoder, lifter and frontend over the template tables generated from m68k-sail and our overlay; no guest uses it yet",
        normal: &["relift-guest", "relift-ir", "relift-rtables"],
        dev: &["flate2", "relift-cache"],
        build: NONE,
    },
    Charter {
        member: "relift-cpu-mos6502",
        why: "the 6502 (NMOS) decoder, lifter and frontend over the templates generated from our Sail model; no guest uses it yet",
        normal: &["relift-guest", "relift-ir"],
        dev: &["relift-cache", "serde_json"],
        build: NONE,
    },
    Charter {
        member: "relift-cpu-w65c816",
        why: "the 65C816 decoder, lifter and frontend over the templates generated from our Sail model; no guest uses it yet",
        normal: &["relift-guest", "relift-ir"],
        dev: &["serde_json"],
        build: NONE,
    },
    Charter {
        member: "relift-cpu-m6809",
        why: "the 6809 decoder, lifter and frontend over the templates generated from our Sail model; no guest uses it yet",
        normal: &["relift-guest", "relift-ir"],
        dev: &["relift-cache", "serde_json"],
        build: NONE,
    },
    Charter {
        member: "relift-cpu-cp1610",
        why: "the CP1610 decoder, lifter and frontend over the templates generated from our Sail model; no guest uses it yet",
        normal: &["relift-guest", "relift-ir"],
        dev: &["relift-cache", "serde_json"],
        build: NONE,
    },
    Charter {
        member: "relift-cpu-spc700",
        why: "the SPC700 decoder, lifter and frontend over the templates generated from our Sail model; no guest uses it yet",
        normal: &["relift-guest", "relift-ir"],
        dev: &["serde_json"],
        build: NONE,
    },
    Charter {
        member: "relift-cpu-sh",
        why: "the SuperH (SH-2) decoder, lifter and frontend over the decode table and templates generated from our Sail model; no guest uses it yet",
        normal: &["relift-guest", "relift-ir"],
        dev: &["relift-cache"],
        build: NONE,
    },
    Charter {
        member: "relift-gb-formats",
        why: "the Game Boy cartridge format: header, mapper kinds, size codes, checksums and bank layout; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-gb-analyze",
        why: "Game Boy function discovery across mapper banks, using the SM83 decoder and the device mapper state; decode and control flow only",
        normal: &[
            "relift-cpu-sm83",
            "relift-gb-formats",
            "relift-proc",
            "rustyboi-core",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-gb-tools",
        why: "single-purpose tools for Game Boy files, thin wrappers over relift-gb-formats and relift-gb-analyze, and `ir`, which prints blocks lifted by the guest's frontend",
        normal: &[
            "clap",
            "relift-cpu-sm83",
            "relift-gb",
            "relift-gb-analyze",
            "relift-gb-formats",
            "relift-guest",
            "relift-ir",
            "serde_json",
        ],
        dev: &[
            "relift-cache",
            "relift-gb-formats",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-gba-analyze",
        why: "Game Boy Advance function discovery: the GBA memory map, BIOS calls, DMA and roots over the shared arm32 discovery and the cartridge format; analysis only",
        normal: &[
            "relift-cpu-arm32",
            "relift-cpu-arm32-analyze",
            "relift-gba-formats",
        ],
        dev: &["relift-gba-formats"],
        build: NONE,
    },
    Charter {
        member: "relift-gc-stage",
        why: "the GameCube and Wii stage of the command: import of a disc with the Wii DSP table, build of its DOL, apploader and modules with the Flipper library and the run, over the stage contract, the guest and its formats, with the lift cache's hash and the blob emitter",
        normal: &[
            "relift-cache",
            "relift-gc",
            "relift-gc-formats",
            "relift-guest",
            "relift-liftcache",
            "relift-proc",
            "relift-progress",
            "relift-stage",
            "sha2",
            "toml",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-gc",
        why: "the GameCube guest: the Gekko frontend for the runtime's GameCube layer, HLE boot of a DOL into MEM1 and a bus with the EXI debug UART for the IR interpreter",
        normal: &[
            "relift-analyze",
            "relift-cache",
            "relift-cpu-ppc",
            "relift-emit",
            "relift-gc-formats",
            "relift-gpu-flipper",
            "relift-guest",
            "relift-ir",
            "relift-liftcache",
        ],
        dev: &["png", "relift-build", "relift-proc"],
        build: NONE,
    },
    Charter {
        member: "relift-gc-formats",
        why: "GameCube boot images, DOL, REL and disc containers",
        normal: &["nod"],
        dev: &["relift-cache"],
        build: NONE,
    },
    Charter {
        member: "relift-gba-formats",
        why: "the Game Boy Advance cartridge format: header, complement and logo hash, size and mirror rules, save library strings and multiboot detection; reads bytes only",
        normal: &["sha2"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-wasm-stage",
        why: "the WebAssembly stage of the command: import of a module and its build for this host or a standalone command target with the WASI and WebGPU runtimes, over the stage contract, the guest and its format, with the runtime's compile list",
        normal: &[
            "relift-build",
            "relift-cache",
            "relift-proc",
            "relift-progress",
            "relift-stage",
            "relift-wasm",
            "relift-wasm-formats",
            "toml",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-wasm",
        why: "the WebAssembly guest: modules lifted to IR per instruction, emitted as C with the module C the wasm runtime layer instantiates; not wired into relift yet",
        normal: &[
            "relift-emit",
            "relift-guest",
            "relift-ir",
            "relift-wasm-formats",
            "wasmparser",
        ],
        dev: &["relift-cache", "relift-proc", "serde_json"],
        build: NONE,
    },
    Charter {
        member: "relift-flash",
        why: "the Flash build-time AVM2 emitter, with method tables keyed by the SHA-256 of the ABC bytes and named stops for bodies that do not lift; not wired into relift yet",
        normal: &[
            "relift-cpu-avm2",
            "relift-emit",
            "relift-flash-formats",
            "relift-guest",
            "relift-ir",
            "sha2",
        ],
        dev: &["relift-cache", "relift-proc", "swf"],
        build: NONE,
    },
    Charter {
        member: "relift-flash-formats",
        why: "the Flash SWF format over Ruffle's swf crate: header, AVM1 action blocks with their owner, ABC files, embedded SWFs, imports and the census of run-time code loads; reads bytes only",
        normal: &["swf"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-wasm-formats",
        why: "the WebAssembly module format: binary parsing and validation over wasmparser, and the module relift lifts; reads bytes only",
        normal: &["wasmparser"],
        dev: &["serde_json"],
        build: NONE,
    },
    Charter {
        member: "relift-java-formats",
        why: "the Java ME guest formats: the JAR zip container, JAR manifests and MIDP application descriptors, MIDlet suite attributes, class files with Code and the CLDC stack map, and the inventory of a MIDlet suite; reads bytes only",
        normal: &["zip"],
        dev: &["relift-proc"],
        build: NONE,
    },
    Charter {
        member: "relift-java",
        why: "the Java ME guest's build-time linker: the closed class table, layouts, vtables, itables and string table of the shared Java object model, every method lifted by cpus/jvm with no interpreter, emitted as C with the program's tables, natives bound through cpus/jvm's table",
        normal: &[
            "relift-cpu-jvm",
            "relift-discover",
            "relift-emit",
            "relift-guest",
            "relift-ir",
            "relift-java-formats",
            "relift-jlink",
        ],
        dev: &["relift-cache", "relift-proc"],
        build: NONE,
    },
    Charter {
        member: "relift-jlink",
        why: "the build-time linker of the shared Java object model for every Java bytecode guest: class table, layouts, vtables, itables, statics, string and linkage-name tables from a format-neutral input, and the program's tables as C; knows no file format",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-java-stage",
        why: "the Java ME stage of the command: import, build and run of a MIDlet suite over the stage contract, the guest's linker and its formats",
        normal: &[
            "relift-cache",
            "relift-guest",
            "relift-input",
            "relift-java",
            "relift-java-formats",
            "relift-proc",
            "relift-progress",
            "relift-stage",
            "toml",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-android",
        why: "the Android guest's whole-DEX build: DEX classes linked by the shared Java object model linker, every method lifted by cpus/dalvik with no interpreter, emitted as C with the program's tables for the runtime's Java layer, natives bound through cpus/jvm's table; not wired into relift yet",
        normal: &[
            "relift-android-formats",
            "relift-cpu-dalvik",
            "relift-cpu-jvm",
            "relift-discover",
            "relift-emit",
            "relift-guest",
            "relift-ir",
            "relift-jlink",
        ],
        dev: &["relift-cache", "relift-proc"],
        build: NONE,
    },
    Charter {
        member: "relift-android-formats",
        why: "the Android application formats: the APK zip container, the manifest over binary XML, resources.arsc tables, the native library inventory per ABI and DEX files with bounds and checksum checks; reads bytes only; not wired into relift yet",
        normal: &[
            "adler2",
            "apk-info-axml",
            "apk-info-xml",
            "relift-objfile",
            "zip",
        ],
        dev: &["relift-proc"],
        build: NONE,
    },
    Charter {
        member: "relift-ps3-formats",
        why: "the PlayStation 3 executable format: decrypted PPU ELF64 files, process and PRX parameters, import and export tables, FNIDs, embedded SPU ELFs and PARAM.SFO; reads bytes only",
        normal: &["sha1"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-wiiu-formats",
        why: "the Wii U executable format: RPX and RPL files, their sections, imports, exports and relocations; reads bytes only",
        normal: &["flate2"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-wiiu",
        why: "the Wii U guest: an RPX lifted and emitted as one unit over the RPX reader, discovery, the C emitter and the PowerPC frontend (Espresso, a 750CL)",
        normal: &[
            "relift-analyze",
            "relift-cpu-ppc",
            "relift-emit",
            "relift-guest",
            "relift-wiiu-formats",
        ],
        dev: &["png", "relift-cache", "relift-proc"],
        build: NONE,
    },
    Charter {
        member: "relift-xbox360",
        why: "the Xbox 360 guest: a decrypted XEX discovered ahead of time and emitted as C over the XEX reader, discovery, the C emitter and the PowerPC frontend (Xenon, MSR[SF] = 0); not yet reached from the relift binary",
        normal: &[
            "relift-analyze",
            "relift-cpu-ppc",
            "relift-emit",
            "relift-guest",
            "relift-xbox360-formats",
        ],
        dev: &["relift-cache", "relift-proc"],
        build: NONE,
    },
    Charter {
        member: "relift-gba-tools",
        why: "single-purpose tools for Game Boy Advance files, thin wrappers over relift-gba-formats and relift-gba-analyze",
        normal: &[
            "clap",
            "relift-gba-analyze",
            "relift-gba-formats",
            "serde_json",
        ],
        dev: &[
            "relift-cache",
            "relift-gba-formats",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-xbox-formats",
        why: "the original Xbox formats: the XBE executable and its memory image, and the XDVDFS disc file system; decrypted bytes only, no dependencies",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-xbox",
        why: "the original Xbox guest: an XBE as a program image with kernel imports by ordinal, lifted by discovery over the 32-bit x86 frontend and emitted as C over the CPL0 system frontend",
        normal: &[
            "relift-analyze",
            "relift-cpu-x86",
            "relift-emit",
            "relift-guest",
            "relift-ir",
            "relift-xbox-formats",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-psp-formats",
        why: "the PlayStation Portable formats: EBOOT.PBP, PARAM.SFO, ELF and PRX modules with NID tables and relocations, UMD trees; decrypted bytes only",
        normal: &["object", "relift-sfo"],
        dev: &["relift-cache"],
        build: NONE,
    },
    Charter {
        member: "relift-vita-analyze",
        why: "PS Vita function discovery: a decrypted module mapped in the user range, its entries, exports and SCE relocation targets as roots and seeds and its import stubs as calls by NID, over the shared arm32 discovery on the ARMv7 profile; analysis only",
        normal: &["relift-cpu-arm32-analyze", "relift-vita-formats"],
        dev: &["relift-cache", "relift-proc"],
        build: NONE,
    },
    Charter {
        member: "relift-vita",
        why: "the PS Vita guest: the Cortex-A9 (ARMv7, Thumb-2, VFPv3, NEON) frontend with import stubs as calls by library and function NID into the runtime, and a module's discovered code lifted and emitted, over discovery and the C emitter",
        normal: &[
            "relift-cpu-arm32",
            "relift-emit",
            "relift-guest",
            "relift-ir",
            "relift-vita-analyze",
            "relift-vita-formats",
            "sha2",
        ],
        dev: &["relift-cache", "relift-proc"],
        build: NONE,
    },
    Charter {
        member: "relift-vita-formats",
        why: "the PS Vita formats: the SCE header of a decrypted SELF, ELF32 ARM with SCE types, module info with NID export and import tables, SCE relocations with the load function, PARAM.SFO through the shared reader and the app tree; decrypted bytes only",
        normal: &["object", "relift-sfo"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-vita-nids",
        why: "the PS Vita NID names: library, function and variable NIDs to names and back, over sorted tables generated from the vita-headers NID database; no dependencies",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-vita-nids-gen",
        why: "the PS Vita NID table generator over the pinned vita-headers NID database files, run by hand, writing the tables through relift-cache; nothing links it",
        normal: &["relift-cache"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-3do-formats",
        why: "the 3DO disc and program formats: the Opera file system over 2048-byte and raw 2352-byte Mode 1 images, and the ARM Image Format header; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-3do-tools",
        why: "`relift-3dodisc`: prints a 3DO disc's label and tree as text or JSON, extracts a file and prints an AIF header",
        normal: &["clap", "relift-3do-formats", "relift-cache", "serde_json"],
        dev: &["relift-3do-formats", "relift-proc", "serde_json"],
        build: NONE,
    },
    Charter {
        member: "relift-xbox360-formats",
        why: "the Xbox 360 formats: XEX2 headers, optional headers, security info, page descriptors, imports by ordinal and the big-endian PowerPC PE basefile with .pdata; decrypted, uncompressed or basic-compressed bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cdi-formats",
        why: "the Philips CD-i disc and module formats: Green Book sectors, the disc label, path table and directory records over raw 2352, stripped 2336 and cooked 2048-byte images, and OS-9/68K modules with parity and CRC checks; reads bytes only",
        normal: &["cdrom-xa", "crc"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cdi-tools",
        why: "`relift-cdidisc`: prints a CD-i disc's label, path table and tree as text or JSON, verifies its sectors, extracts a file and lists the OS-9 modules of a file",
        normal: &["clap", "relift-cache", "relift-cdi-formats", "serde_json"],
        dev: &["relift-cdi-formats", "relift-proc", "serde_json"],
        build: NONE,
    },
    Charter {
        member: "relift-neogeo-formats",
        why: "the Neo Geo AES, MVS and CD formats: the .neo container, loose cartridge sets by role, P ROM byte order, refusal of encrypted sets, CD cue sheets and IPL.TXT; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-neogeo-tools",
        why: "`relift-neorom`: `info` prints a Neo Geo cartridge set or CD image's layout as text or JSON",
        normal: &["clap", "relift-neogeo-formats", "serde_json"],
        dev: &[
            "relift-cache",
            "relift-neogeo-formats",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-zx-formats",
        why: "the ZX Spectrum and Amstrad CPC formats: TAP and TZX/CDT pulse expansion, .z80 and .sna snapshots, DSK/EDSK disks with AMSDOS and +3DOS headers, ROM identification and detection; format198x crates for the container framing",
        normal: &[
            "flate2",
            "format198x-sinclair-zx-spectrum-sna",
            "format198x-sinclair-zx-spectrum-tap",
            "format198x-sinclair-zx-spectrum-z80",
            "format198x-tzx",
            "relift-diskimg",
            "sha2",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-zx-tools",
        why: "`relift-zxfile`: `info` prints a ZX Spectrum or Amstrad CPC tape, snapshot, disk or ROM's kind, machine and details as text or JSON",
        normal: &["clap", "relift-zx-formats", "serde_json"],
        dev: &[
            "relift-cache",
            "relift-proc",
            "relift-zx-formats",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-ngp-formats",
        why: "the Neo Geo Pocket and Pocket Color cartridge format: the SNK header, entry point, software id, color flag, title and flash size; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-ngp-tools",
        why: "`relift-ngprom`: `info` prints a Neo Geo Pocket cartridge's header and layout as text or JSON",
        normal: &["clap", "relift-ngp-formats", "serde_json"],
        dev: &[
            "relift-cache",
            "relift-ngp-formats",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-orbis-formats",
        why: "PlayStation 4 and PlayStation 5 file formats: decrypted Sony ELF64 executables and modules, their Sony segments, dynamic tables, NID imports and exports, relocations and process parameter, fake SELF unwrap (encrypted SELF refused), param.sfo and param.json; reads bytes only",
        normal: &["serde_json", "sha1"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-orbis",
        why: "the PlayStation 4 and PlayStation 5 guest: a decrypted Sony ELF (plain or in a fake SELF) as a program image with relocations applied and system library imports by NID, lifted by discovery over the x86-64 frontend for the AMD Jaguar and emitted as C; not yet reached from the relift binary",
        normal: &[
            "relift-analyze",
            "relift-cpu-x86",
            "relift-emit",
            "relift-guest",
            "relift-ir",
            "relift-liftcache",
            "relift-objfile",
            "relift-orbis-formats",
            "serde",
            "serde_json",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-palm-analyze",
        why: "build-time Palm OS code discovery: 68k code segments from code 1 and the code 0 jump table over constant values of the lifted IR, trap call sites, library dispatch tables, and ARMC/armc PNOlets through relift-cpu-arm32-analyze",
        normal: &[
            "relift-cpu-arm32-analyze",
            "relift-cpu-m68k",
            "relift-discover",
            "relift-ir",
            "relift-palm-formats",
            "serde_json",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-palm-formats",
        why: "Palm OS database files: the PDB, PRC and PQA header, attributes, record and resource lists, app info, categories, dates and the 68k app resources (code 0, data 0, pref), bitmap families and fonts; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-palm-tools",
        why: "`relift-palmdb`: `info`, `records`, `resources`, `code`, `bitmaps` and `fonts` print a Palm OS database's header, entries, 68k app resources, bitmap families and fonts as text or JSON; `functions` prints discovered code; `bitmap` writes one bitmap as a PNG",
        normal: &[
            "clap",
            "png",
            "relift-cache",
            "relift-palm-analyze",
            "relift-palm-formats",
            "serde_json",
        ],
        dev: &[
            "relift-cache",
            "relift-palm-analyze",
            "relift-palm-formats",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-win16-formats",
        why: "16-bit Windows NE executables: the MZ stub, NE header, segment table and data, relocations and their chains, entry table, name tables, module references and the resource table; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-a2600-formats",
        why: "the Atari 2600 cartridge format: bankswitch scheme from the image size and static hotspot evidence, Superchip RAM, override and ambiguity report; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-a2600-tools",
        why: "`relift-a2600rom`: `info` prints a 2600 cartridge's size, scheme, banks, RAM and the reasons behind the choice as text or JSON",
        normal: &["clap", "relift-a2600-formats", "serde_json"],
        dev: &[
            "relift-cache",
            "relift-a2600-formats",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-apple2-formats",
        why: "the Apple II disk and ROM formats: DSK, DO, PO, D13, NIB, WOZ 1 and 2, 2IMG, sector order detection, 6-and-2 and 5-and-3 nibblizing to bit tracks, DOS 3.3 and ProDOS catalogs, ROM size checks; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-apple2-tools",
        why: "`relift-apple2disk`: `info`, `catalog`, `tracks` and `rom` print an Apple II image's container, order, tracks, catalog and model as text or JSON",
        normal: &["clap", "relift-apple2-formats", "serde_json"],
        dev: &[
            "relift-cache",
            "relift-apple2-formats",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-intv-analyze",
        why: "build-time Intellivision code discovery over the lifted CP1610 IR: the system ROM entries when given, the cartridge header's start and code after the title, ISR addresses written to $100/$101, calls returning where the link register leads, Mattel page flips and Intellicart banks with known values; analysis only",
        normal: &[
            "relift-cpu-cp1610",
            "relift-discover",
            "relift-intv-formats",
            "relift-ir",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-intv",
        why: "the Intellivision guest: the CP1610 frontend under the console's map and a cartridge's code lifted and emitted as one unit for the system ROM and the cartridge pages and banks discovery reached and one for the interrupt and reset entries, over the C emitter",
        normal: &[
            "relift-cpu-cp1610",
            "relift-emit",
            "relift-guest",
            "relift-intv-analyze",
            "relift-ir",
        ],
        dev: &["relift-intv-formats"],
        build: NONE,
    },
    Charter {
        member: "relift-intv-formats",
        why: "the Intellivision cartridge formats: BIN with or without a CFG, Intellicart and CC3 .ROM, LUIGI, read into one memory map with the ECS, Intellivoice and JLP flags; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-intv-tools",
        why: "`relift-intvrom`: `info` prints an Intellivision cartridge's format, map, pages, RAM and features as text or JSON",
        normal: &["clap", "relift-intv-formats", "serde_json"],
        dev: &[
            "relift-cache",
            "relift-intv-formats",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-atarist-formats",
        why: "Atari ST and STE inputs: the boot sector and its parameter block, a read-only FAT12 view over any sector source, GEMDOS executables and relocation, TOS ROM and cartridge headers; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-atarist-analyze",
        why: "build-time Atari ST code discovery: 68000 functions and blocks of GEMDOS executables, executable boot sectors and AUTO programs over the shared discovery, the vectors and handlers the code installs, the system calls it makes, and the places that need a concrete run",
        normal: &[
            "relift-analyze",
            "relift-atarist-formats",
            "relift-cpu-m68k",
            "relift-guest",
            "relift-ir",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-atarist-tools",
        why: "`relift-atarist`: `info` describes a FAT12 volume, executable, cartridge or TOS ROM as text or JSON, `files` lists a volume, `extract` copies a file out",
        normal: &[
            "clap",
            "relift-atarist-analyze",
            "relift-atarist-formats",
            "relift-cache",
            "serde_json",
        ],
        dev: &[
            "relift-cache",
            "relift-atarist-formats",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-a5200-formats",
        why: "the Atari 5200 cartridge format: size layouts, one- or two-chip 16 KiB judgement, the 40 KiB banked board, BIOS size check; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-a5200-tools",
        why: "`relift-a5200rom`: `info` prints a 5200 cartridge's layout as text or JSON, `bios` checks a BIOS size",
        normal: &["clap", "relift-a5200-formats", "serde_json"],
        dev: &[
            "relift-cache",
            "relift-a5200-formats",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-esp32-formats",
        why: "the ESP32 firmware formats: app and bootloader images, app description, partition tables, otadata, flash dumps; reads plain bytes only",
        normal: &["crc32fast", "md-5", "sha2"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-esp32-tools",
        why: "`relift-esp32`: `info` prints an ESP32 firmware file's kind and parsed fields as text or JSON",
        normal: &["clap", "relift-esp32-formats", "serde_json"],
        dev: &[
            "relift-cache",
            "relift-esp32-formats",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-ql-formats",
        why: "the Sinclair QL media formats: QLay microdrive images, QL5A and QL5B floppies, QDOS file headers and their XTcc and ZIP carriers, job and ROM headers; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-ql-tools",
        why: "`relift-qlimg`: `info` prints a QL microdrive, floppy, ROM or job as text or JSON, `files` lists a medium's files, `extract` writes one out, `build` makes a medium",
        normal: &["clap", "relift-cache", "relift-ql-formats", "serde_json"],
        dev: &[
            "relift-cache",
            "relift-ql-formats",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-a7800-formats",
        why: "the Atari 7800 cartridge format: the .a78 header versions 1 to 4, headerless images, mapper and bank layout; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-a7800-tools",
        why: "`relift-a7800rom`: `info` prints a 7800 image's header, mapper and layout as text or JSON",
        normal: &["clap", "relift-a7800-formats", "serde_json"],
        dev: &[
            "relift-cache",
            "relift-a7800-formats",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-nes-formats",
        why: "the NES, Famicom and FDS image formats: iNES and NES 2.0 headers, UNIF chunks, FDS and QD disk sides, the iNES mapper table; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-nes-tools",
        why: "`relift-nesrom`: `info` prints an image's header or disk layout, mapper and sizes as text or JSON; `mappers` lists the mapper table",
        normal: &["clap", "relift-nes-formats", "serde_json"],
        dev: &[
            "relift-cache",
            "relift-nes-formats",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-a8-formats",
        why: "the Atari 8-bit computer media: ATR and XFD disks with DOS 2 files, ATX disks, XEX binary loads, CAS tapes, CAR cartridges and raw ROMs; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-a8-tools",
        why: "`relift-a8img`: `info` prints what an Atari 8-bit disk, tape, program or cartridge image holds as text or JSON",
        normal: &[
            "clap",
            "relift-a8-formats",
            "relift-proc",
            "serde_json",
            "sha2",
        ],
        dev: &[
            "relift-cache",
            "relift-a8-formats",
            "relift-proc",
            "serde_json",
            "sha2",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-c64-formats",
        why: "the Commodore 64 and 1541 media: PRG, P00, T64, TAP, D64 with BAM, directory and chains, G64 with the 1541 GCR code, and CRT cartridges; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-c64-tools",
        why: "`relift-c64img`: `info` prints a C64 image's kind and contents as text or JSON",
        normal: &["clap", "relift-c64-formats", "serde_json"],
        dev: &[
            "relift-cache",
            "relift-c64-formats",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-c64-analyze",
        why: "build-time Commodore 64 code discovery over the lifted 6510 IR: the PLA's banked space (RAM, BASIC, KERNAL, ROML, ROMH) under the mode the CPU port's stores set, from the vectors, a program's SYS target, a cartridge's autostart and the KERNAL jump table, through stored RAM vectors, a target under an unknown mode found in every source that can show there; analysis only",
        normal: &[
            "relift-c64-formats",
            "relift-cpu-mos6502",
            "relift-discover",
            "relift-ir",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-c64",
        why: "the Commodore 64 guest: the 6510 frontend under the console's map and the discovered code lifted and emitted as one unit per source (BASIC, KERNAL, ROML, ROMH and RAM code) and one for the interrupt entries, over the C emitter, for the runtime's C64 layer",
        normal: &[
            "relift-c64-analyze",
            "relift-cpu-mos6502",
            "relift-emit",
            "relift-guest",
            "relift-ir",
        ],
        dev: &["relift-c64-formats"],
        build: NONE,
    },
    Charter {
        member: "relift-ws-formats",
        why: "the WonderSwan and WonderSwan Color cartridge format: the footer's entry jump, publisher, color flag, ROM size, save type, orientation, bus width, mapper and checksum, and the bank map; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-odyssey2-formats",
        why: "the Odyssey 2 / Videopac cartridge format: board from the image size (standard, 3 KiB pages, latch board, P2 data board), override and ambiguity report, 1 KiB BIOS size check; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-odyssey2-tools",
        why: "`relift-odyssey2rom`: `info` prints an Odyssey 2 cartridge's board and pages as text or JSON, `bios` checks a BIOS size",
        normal: &["clap", "relift-odyssey2-formats", "serde_json"],
        dev: &[
            "relift-cache",
            "relift-odyssey2-formats",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-channelf-formats",
        why: "the Channel F cartridge format: board from the image size (ROM, 3853 RAM, 2102 bit-RAM boards, multicart), override and ambiguity report, PSU BIOS size check; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-channelf-bios",
        why: "relift's own MIT Channel F BIOS image assembled from bios.s, with its entry points; tests reassemble it and run it through the F8 lifter and the IR interpreter",
        normal: NONE,
        dev: &["relift-cpu-f8", "relift-cpu-f8-asm", "relift-ir"],
        build: NONE,
    },
    Charter {
        member: "relift-channelf-tools",
        why: "`relift-channelfrom`: `info` prints a Channel F cartridge's board and RAM as text or JSON, `bios` checks a BIOS size",
        normal: &["clap", "relift-channelf-formats", "serde_json"],
        dev: &[
            "relift-cache",
            "relift-channelf-formats",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-supervision-formats",
        why: "the Supervision cartridge format: 16 KiB banks, the fixed last bank and the vectors from the image size; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-supervision-tools",
        why: "`relift-svrom`: `info` prints a Supervision cartridge's banks and vectors as text or JSON",
        normal: &["clap", "relift-supervision-formats", "serde_json"],
        dev: &[
            "relift-cache",
            "relift-supervision-formats",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-bbc-analyze",
        why: "BBC Micro discovery inputs for the shared 6502 discovery: entry points of the user's MOS and sideways ROMs, the indirection vector table, the bank and page model of the B, B+ and Master, and the stop report",
        normal: &["relift-bbc-formats"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-bbc-formats",
        why: "the BBC Micro media formats: SSD and DSD discs with the DFS and Watford catalogues, UEF tapes and their CFS files, sideways ROM headers; reads bytes only",
        normal: &["flate2"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-bbc-tools",
        why: "`relift-bbcimg`: `info` prints a BBC disc, tape or ROM image as text or JSON, `cat` lists its files, `extract` writes one out",
        normal: &["clap", "relift-bbc-formats", "relift-cache", "serde_json"],
        dev: &[
            "relift-cache",
            "relift-bbc-formats",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-x68k-formats",
        why: "the Sharp X68000 media: raw, DIM and D88 floppies, HDF and HDS hard disks, the Human68k file system, HU executables with relocation, ROM roles by size and the boot record; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-x68k-tools",
        why: "`relift-x68k`: `info` describes an X68000 image, `ls` and `cat` read a Human68k volume, `x` prints an HU header and its relocation count",
        normal: &["clap", "relift-x68k-formats", "serde_json"],
        dev: &["relift-cache", "relift-proc", "relift-x68k-formats"],
        build: NONE,
    },
    Charter {
        member: "relift-lynx-formats",
        why: "the Atari Lynx formats: the .lnx header, headerless images, BLL programs, the location of the encrypted loader block (never decrypted); reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-lynx-tools",
        why: "`relift-lynxrom`: `info` prints a Lynx image's header, banks and loader block as text or JSON",
        normal: &["clap", "relift-lynx-formats", "serde_json"],
        dev: &[
            "relift-cache",
            "relift-lynx-formats",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-vectrex-formats",
        why: "the Vectrex cartridge format: the g GCE header, music pointer, title lines and code start, plain and PB6-banked 64 KiB images, the shape check of a user-supplied system ROM; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-vectrex-analyze",
        why: "build-time Vectrex code discovery over the lifted 6809 IR: the cartridge banks, RAM and a user's system ROM as one 64 KiB space from the cartridge entries and the system vectors, calls, returns, jump tables, code copied to RAM, the RAM vectors and PB6 bank writes; analysis only",
        normal: &[
            "relift-cpu-m6809",
            "relift-discover",
            "relift-ir",
            "relift-vectrex-formats",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-vectrex",
        why: "the Vectrex guest: the 6809 frontend under the console's map and a cartridge's code lifted and emitted as one unit per bank, one for code run from RAM, one for a user's system ROM and one for the interrupt entries, over the C emitter",
        normal: &[
            "relift-cpu-m6809",
            "relift-emit",
            "relift-guest",
            "relift-ir",
            "relift-vectrex-analyze",
        ],
        dev: &["relift-vectrex-formats"],
        build: NONE,
    },
    Charter {
        member: "relift-vectrex-tools",
        why: "`relift-vecrom`: `info` prints a Vectrex cartridge's banking and header as text or JSON, `rom` checks a system ROM's size and vectors",
        normal: &["clap", "relift-vectrex-formats", "serde_json"],
        dev: &[
            "relift-cache",
            "relift-proc",
            "relift-vectrex-formats",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-trs80-formats",
        why: "the TRS-80 Model I, III and 4 formats: CMD load modules, CAS tapes, JV1, JV3 and DMK disk images; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-trs80-tools",
        why: "`relift-trsfile`: `info` prints a TRS-80 file's records, blocks or disk sectors as text or JSON",
        normal: &["clap", "relift-trs80-formats", "serde_json"],
        dev: &[
            "relift-cache",
            "relift-proc",
            "relift-trs80-formats",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-samcoupe-formats",
        why: "the SAM Coupé formats: MGT, IMG and SAD disk images, the SAMDOS directory, file chains and SBT files; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-samcoupe-tools",
        why: "`relift-samfile`: `info` prints a SAM Coupé disk's layout, DOS and directory, or an SBT file, as text or JSON",
        normal: &["clap", "relift-samcoupe-formats", "serde_json"],
        dev: &[
            "relift-cache",
            "relift-proc",
            "relift-samcoupe-formats",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-enterprise-formats",
        why: "the Enterprise 64/128 formats: EXOS modules, the relocatable bit stream and EXDOS FAT12 volumes; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-enterprise-tools",
        why: "`relift-epfile`: `info` prints an EXOS file's modules or an EXDOS disk's files as text or JSON",
        normal: &["clap", "relift-enterprise-formats", "serde_json"],
        dev: &[
            "relift-cache",
            "relift-enterprise-formats",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-jaguar-formats",
        why: "the Atari Jaguar formats: cartridge ROMs, DRI ABS, COFF and raw binaries; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-jaguar-tools",
        why: "`relift-jagrom`: `info` prints a Jaguar image's kind, entry and headers as text or JSON",
        normal: &["clap", "relift-jaguar-formats", "serde_json"],
        dev: &[
            "relift-cache",
            "relift-jaguar-formats",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-pce-analyze",
        why: "build-time PC Engine and SuperGrafx code discovery over the lifted HuC6280 IR: the MPRs through TAM, physical addresses with their MPR contexts, the interrupt vectors, the SF2 window, bounded jump tables and code in work RAM; analysis only",
        normal: &[
            "relift-cpu-mos6502",
            "relift-discover",
            "relift-ir",
            "relift-pce-formats",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-pce",
        why: "the PC Engine and SuperGrafx guest: the HuC6280 frontend under the console's physical map and a HuCard's code lifted and emitted as one unit per ROM bank and logical page and one per work RAM page and contents, dispatched by the bank the page's MPR shows at run time, and one for the five interrupt entries, over the C emitter, for the runtime's PC Engine run layer",
        normal: &[
            "relift-cpu-mos6502",
            "relift-emit",
            "relift-guest",
            "relift-ir",
            "relift-pce-analyze",
            "relift-pce-formats",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-pce-stage",
        why: "the PC Engine and SuperGrafx stage of the command: import, build and run of a HuCard (no BIOS: a HuCard needs none) over the stage contract, the guest, its discovery and its format",
        normal: &[
            "relift-cache",
            "relift-emit",
            "relift-input",
            "relift-pce",
            "relift-pce-analyze",
            "relift-pce-formats",
            "relift-proc",
            "relift-progress",
            "relift-stage",
            "toml",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-mac68k-formats",
        why: "classic Macintosh (68k) containers, volumes and code formats: Disk Copy 4.2, DART, MacBinary, AppleSingle/Double, BinHex, Apple Partition Map, MFS and HFS over fs-mac, resource forks, CODE segments, boot blocks, vers, SIZE and ROM identification; reads bytes only",
        normal: &["disk-core", "dsk-apple", "fs-mac", "part-tables"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-mac68k-tools",
        why: "`relift-mac68k`: `info`, `files`, `rsrc` and `code` print a classic Macintosh image, file, resource fork or application's layout as text or JSON",
        normal: &["clap", "relift-mac68k-formats", "serde_json"],
        dev: &[
            "relift-cache",
            "relift-mac68k-formats",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-pce-formats",
        why: "the PC Engine and TurboGrafx-16 HuCard format: copier header, bit-reversed dumps, bank map and mirroring, the SF2 mapper, SuperGrafx flag, system card size check; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-pc98-formats",
        why: "PC-98 disk and file formats on top of relift-diskimg: boot sector and partition table, FAT12 and FAT16 read-only volumes with NEC 2HD geometry, MZ EXE and COM headers, and FONT.ROM and font.bmp layout validation; reads bytes only",
        normal: &["relift-diskimg"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-pc98-tools",
        why: "`relift-pc98disk`: `info`, `ls`, `cat`, `exe` and `font` print a PC-98 disk image's layout, partitions and BPB, list and extract FAT files, and show MZ, COM and font ROM headers as text or JSON",
        normal: &[
            "clap",
            "relift-diskimg",
            "relift-pc98-formats",
            "serde_json",
        ],
        dev: &[
            "relift-cache",
            "relift-pc98-formats",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-pce-tools",
        why: "`relift-pcerom`: `info` prints a HuCard's layout as text or JSON, `syscard` checks a system card size",
        normal: &["clap", "relift-pce-formats", "serde_json"],
        dev: &[
            "relift-cache",
            "relift-pce-formats",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-pokemini-analyze",
        why: "build-time Pokémon Mini code discovery over the lifted S1C88 IR on relift-discover: the cartridge's vector slots, the code banks through NB and CB, BIOS calls as HLE boundaries, jump tables and code copied to RAM; analysis only",
        normal: &[
            "relift-cpu-s1c88",
            "relift-discover",
            "relift-ir",
            "relift-pokemini-formats",
        ],
        dev: &["relift-pokemini-formats"],
        build: NONE,
    },
    Charter {
        member: "relift-pokemini-formats",
        why: "the Pokémon Mini cartridge format: the header at $2100 (marker, vector slots, maker string, game code, title), image size, mirroring and the bus map; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-pokemini-tools",
        why: "`relift-minrom`: `info` prints a Pokémon Mini cartridge's header, vector slots and size as text or JSON",
        normal: &["clap", "relift-pokemini-formats", "serde_json"],
        dev: &[
            "relift-cache",
            "relift-pokemini-formats",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-ticalc-analyze",
        why: "build-time discovery under the Z80 calculator flash and RAM mapper",
        normal: &["relift-cpu-z80-analyze", "relift-ticalc-formats"],
        dev: &[
            "relift-cache",
            "relift-cpu-z80",
            "relift-emit",
            "relift-ir",
            "relift-proc",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-ticalc-formats",
        why: "the TI calculator file formats: Z80-family and 68k variable files, groups and backups, TIFL flash files with Intel-hex pages, program kinds and ROM model detection; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-ticalc-tools",
        why: "`relift-ticalc`: `info` prints a TI calculator file or ROM dump as text or JSON, `kinds` lists the file kinds and models",
        normal: &["clap", "relift-ticalc-formats", "serde_json"],
        dev: &[
            "relift-cache",
            "relift-proc",
            "relift-ticalc-formats",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-amiga-formats",
        why: "the Amiga and CD32 import formats: ADF and extended ADF floppies, Amiga MFM tracks, OFS and FFS, the bootblock, hunk executables, hard disk images with the Rigid Disk Block, Kickstart ROM identification; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-amiga-tools",
        why: "`relift-amiga`: `info` prints what an Amiga or CD32 input is (floppy, extended ADF, hard disk, hunk executable, ROM) as text or JSON; `files`, `cat` and `hunks` read a volume's files and a load file's hunks",
        normal: &["clap", "relift-amiga-formats", "serde_json"],
        dev: &[
            "relift-amiga-formats",
            "relift-cache",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-pcfx-formats",
        why: "the PC-FX disc format: BIN/CUE, ISO and raw BIN readers, track table and TOC, and the boot record with its program; reads bytes only",
        normal: &["encoding_rs", "rcue"],
        dev: &["relift-cache"],
        build: NONE,
    },
    Charter {
        member: "relift-pcfx-tools",
        why: "`relift-pcfxdisc`: `info` prints a PC-FX disc's tracks and boot record as text or JSON, `program` writes the boot program",
        normal: &["clap", "relift-cache", "relift-pcfx-formats", "serde_json"],
        dev: &[
            "relift-cache",
            "relift-pcfx-formats",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-vb-formats",
        why: "the Virtual Boy cartridge format: ROM size and mirroring, the header before the vector table, the vector slots; reads bytes only",
        normal: &["encoding_rs"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-vb-analyze",
        why: "build-time Virtual Boy code discovery over the lifted V810 (NVC) IR: the reset vector and every vector slot, the ROM mirror and bounded jump tables; analysis only",
        normal: &["relift-cpu-v810", "relift-discover", "relift-ir"],
        dev: &["relift-vb-formats"],
        build: NONE,
    },
    Charter {
        member: "relift-vb",
        why: "the Virtual Boy guest: the V810 frontend for the runtime's Virtual Boy layer and the cartridge and entry-block units over the C emitter",
        normal: &[
            "relift-cpu-v810",
            "relift-emit",
            "relift-guest",
            "relift-ir",
            "relift-vb-analyze",
        ],
        dev: &[
            "relift-build",
            "relift-cache",
            "relift-proc",
            "relift-vb-formats",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-xbox-stage",
        why: "the original Xbox stage of the command: import, build and run of an XBE over the stage contract and the guest",
        normal: &[
            "relift-cache",
            "relift-emit",
            "relift-guest",
            "relift-proc",
            "relift-progress",
            "relift-stage",
            "relift-xbox",
            "toml",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-vb-stage",
        why: "the Virtual Boy stage of the command: import, build and run of a cartridge over the stage contract, the guest, its discovery and its format",
        normal: &[
            "relift-cache",
            "relift-emit",
            "relift-input",
            "relift-proc",
            "relift-progress",
            "relift-stage",
            "relift-vb",
            "relift-vb-analyze",
            "relift-vb-formats",
            "toml",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-vb-tools",
        why: "`relift-vbrom`: `info` prints a Virtual Boy cartridge's header, layout and vectors as text or JSON; `timing-cart` writes the console timing cart through relift-cache and `timing-read` reads its results",
        normal: &["clap", "relift-cache", "relift-vb-formats", "serde_json"],
        dev: &[
            "relift-cache",
            "relift-proc",
            "relift-vb-formats",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-snes-formats",
        why: "the SNES and Super Famicom cartridge format: copier header, internal header by score, extended header, chip, region, checksum, the power-on address map of each board; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-snes-analyze",
        why: "build-time SNES code discovery: 65C816 code from the cartridge vectors over abstract values of the lifted IR, with the mode in block addresses, DB and D as frame context, jump tables, pushed returns and RAM code reported",
        normal: &[
            "relift-cpu-w65c816",
            "relift-discover",
            "relift-ir",
            "relift-snes-formats",
        ],
        dev: &["relift-cpu-w65c816", "relift-snes-formats"],
        build: NONE,
    },
    Charter {
        member: "relift-snes-tools",
        why: "`relift-snesrom`: `info` prints a cartridge image's header, chip, layout and map as text or JSON",
        normal: &["clap", "relift-snes-formats", "serde_json"],
        dev: &[
            "relift-cache",
            "relift-proc",
            "relift-snes-formats",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-macppc-formats",
        why: "the PowerPC Macintosh formats: PEF containers (sections, pattern data, loader imports, relocations run to fixups, hashed exports), the cfrg resource, data-fork containers, Old World ROM identification, the New World Mac OS ROM script and parcels; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-macppc-tools",
        why: "`relift-macppcrom`: `info` prints a PEF container, cfrg resource or ROM file as text or JSON",
        normal: &["clap", "relift-macppc-formats", "serde_json"],
        dev: &[
            "relift-cache",
            "relift-macppc-formats",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-genesis",
        why: "lift discovered Mega Drive cartridge code and uploaded sound drivers to separate 68000 and Z80 units",
        normal: &[
            "relift-cpu-m68k",
            "relift-cpu-z80",
            "relift-emit",
            "relift-genesis-analyze",
            "relift-guest",
            "relift-ir",
            "sha2",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-genesis-formats",
        why: "the Genesis and Mega Drive cartridge format: raw and interleaved .smd images, the $100-$1FF header and checksum, Genesis or 32X, the SRAM and EEPROM descriptor, region, a static mapper guess; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-genesis-analyze",
        why: "build-time Mega Drive and Genesis code discovery: 68000 code from the vectors over abstract values of the lifted IR, the Z80 driver images the 68000 uploads and Z80 discovery over them",
        normal: &[
            "relift-cpu-m68k",
            "relift-cpu-z80",
            "relift-discover",
            "relift-genesis-formats",
            "relift-ir",
            "sha2",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-dreamcast-analyze",
        why: "build-time Dreamcast boot ROM code discovery: SH-4 code from the reset vector over abstract values of the lifted IR, the code the ROM copies to RAM recovered by running its writers, the device registers it touches and the GD-ROM SPI 0x71 reply trace",
        normal: &["relift-cpu-sh", "relift-discover", "relift-ir"],
        dev: &["relift-dreamcast-formats"],
        build: NONE,
    },
    Charter {
        member: "relift-genesis-tools",
        why: "`relift-mdrom`: `info` prints a Genesis or Mega Drive ROM's container, header, checksum, system, region and mapper guess as text or JSON; `functions` runs the code discovery",
        normal: &[
            "clap",
            "relift-cache",
            "relift-genesis-analyze",
            "relift-genesis-formats",
            "serde_json",
        ],
        dev: &[
            "relift-cache",
            "relift-genesis-formats",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-fmtowns-formats",
        why: "FM Towns IPL and executable inventory over the shared CD image reader",
        normal: &["relift-cdimage"],
        dev: &["relift-cache"],
        build: NONE,
    },
    Charter {
        member: "relift-fmtowns-tools",
        why: "`relift-fmtowns`: prints an FM Towns disc's format, tracks, IPL and volume as text or JSON, lists and extracts its ISO 9660 files, dumps executable headers and inventories the executables",
        normal: &[
            "clap",
            "relift-cache",
            "relift-fmtowns-formats",
            "serde_json",
        ],
        dev: &[
            "relift-cache",
            "relift-fmtowns-formats",
            "relift-proc",
            "serde_json",
            "tempfile",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-saturn-formats",
        why: "Saturn IP.BIN header and first read file over the shared CD image reader",
        normal: &["relift-cdimage"],
        dev: &["relift-cache"],
        build: NONE,
    },
    Charter {
        member: "relift-saturn-tools",
        why: "`relift-saturn`: prints a Saturn disc's header, tracks and 1st read file as text or JSON, and lists or extracts its ISO 9660 files",
        normal: &[
            "clap",
            "relift-cache",
            "relift-saturn-formats",
            "serde_json",
        ],
        dev: &[
            "relift-cache",
            "relift-proc",
            "relift-saturn-formats",
            "serde_json",
            "tempfile",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-dreamcast-formats",
        why: "the Dreamcast disc and boot formats: GDI and cue sheets, raw and cooked sectors, the GD-ROM address map, ISO9660, the IP.BIN meta area, the boot program with MIL-CD descrambling, and SH-4 ELF; reads bytes only",
        normal: &["chd", "object", "rcue"],
        dev: &["chd"],
        build: NONE,
    },
    Charter {
        member: "relift-segacd-formats",
        why: "the Sega CD disc format: CUE sheets (rcue), ISO and raw BIN, CHD (chd), the track table and sector access, the ISO 9660 tree (iso9660) and the Sega boot header; reads bytes only",
        normal: &["chd", "iso9660", "rcue"],
        dev: &["relift-cache"],
        build: NONE,
    },
    Charter {
        member: "relift-segacd",
        why: "ahead-of-time Sega CD BIOS emission; Sega CD is a hardware add-on to the Genesis and uses its 68000 emitter with distinct main and sub CPU bus calls",
        normal: &[
            "relift-emit",
            "relift-genesis",
            "relift-segacd-analyze",
            "sha2",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-segacd-analyze",
        why: "build-time Mega-CD BIOS code discovery for the user's own boot ROM: main 68000 code from its vectors, the sub BIOS image the boot code writes into PRG-RAM recovered by running the writer, and sub 68000 code from its vectors and the $5F00 jump table, over abstract values of the lifted IR; analysis only",
        normal: &["relift-cpu-m68k", "relift-discover", "relift-ir", "sha2"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-sms-formats",
        why: "the Master System, Game Gear and SG-1000 cartridge format: size and bank layout, TMR SEGA and Codemasters headers and checksums, system and mapper detection; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-nds-analyze",
        why: "Nintendo DS function discovery: the DS memory map, BIOS calls, DMA and the unit runs (static binaries, overlays, seeds between them) over the shared arm32 discovery and the cartridge format; analysis only",
        normal: &["relift-cpu-arm32-analyze", "relift-nds-formats"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-3ds-analyze",
        why: "Nintendo 3DS function discovery: the ARM11 user memory map, Horizon SVC numbers, VFP stand-ins and the main executable's entry, relocation and tail-call seeds over the shared arm32 discovery and the 3DS formats; analysis only",
        normal: &["relift-3ds-formats", "relift-cpu-arm32-analyze"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-3ds-formats",
        why: "the Nintendo 3DS formats: 3DSX with its relocating loader, decrypted NCCH with the extended header, ExeFS and RomFS, SMDH and CRO; reads bytes only",
        normal: &["sha2"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-nds-formats",
        why: "the Nintendo DS cartridge format: header with CRC16 and logo hash, module parameters, BLZ, static binaries with autoload blocks, overlays and file tables; reads bytes only",
        normal: &["sha2"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-n64-analyze",
        why: "Nintendo 64 code discovery: the VR4300 lifter's IR run over abstract values, the PI DMA fixed point, the ROM-wide region scan with the link address vote and the RSP image list, over the cartridge format; analysis only",
        normal: &[
            "relift-cpu-mips",
            "relift-cpu-rsp",
            "relift-discover",
            "relift-ir",
            "relift-n64-formats",
        ],
        dev: &["relift-n64-formats"],
        build: NONE,
    },
    Charter {
        member: "relift-n64-formats",
        why: "the Nintendo 64 cartridge format: byte orders, header, boot variant by hash, checksum, Yay0, Yaz0 and MIO0 decoders and their scan; reads bytes only",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-channelf-analyze",
        why: "build-time Channel F code discovery over the lifted F8 IR: the BIOS and cartridge as one 64 KiB space from the reset vector and the cartridge entry, calls, returns, PK and LR P0,Q through known values and the 3853 vectors; analysis only",
        normal: &[
            "relift-channelf-formats",
            "relift-cpu-f8",
            "relift-discover",
            "relift-ir",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-channelf",
        why: "the Channel F guest: the F8 frontend under the board's map and a console's code lifted and emitted as one unit for the BIOS and cartridge and one for the interrupt entry, over the C emitter, for the runtime's Channel F run layer",
        normal: &[
            "relift-channelf-analyze",
            "relift-channelf-formats",
            "relift-cpu-f8",
            "relift-emit",
            "relift-guest",
            "relift-ir",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-odyssey2-analyze",
        why: "build-time Odyssey 2 code discovery over the lifted MCS-48 IR: the BIOS and the cartridge windows as one program space with the page P1 or the latch selects and the A11 latch, from the reset and interrupt vectors, calls, returns, JMPP and MOVP through known pages; analysis only",
        normal: &[
            "relift-cpu-mcs48",
            "relift-discover",
            "relift-ir",
            "relift-odyssey2-formats",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-odyssey2",
        why: "the Odyssey 2 guest: the MCS-48 frontend under the console's map and a console's code lifted and emitted as one unit for the BIOS and cartridge pages and one for the interrupt entries, over the C emitter, for the runtime's Odyssey 2 run layer",
        normal: &[
            "relift-cpu-mcs48",
            "relift-emit",
            "relift-guest",
            "relift-ir",
            "relift-odyssey2-analyze",
            "relift-odyssey2-formats",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-supervision-analyze",
        why: "build-time Supervision code discovery over the lifted 65SC02 IR: the cartridge as banked space with the bank 0x2026 selects, from the RESET, NMI and IRQ entries, calls, returns and jump tables through known banks, window targets under an unknown bank found in every bank; analysis only",
        normal: &["relift-cpu-mos6502", "relift-discover", "relift-ir"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-supervision",
        why: "the Supervision guest: the 65SC02 frontend under the console's map and a cartridge's code lifted and emitted as one unit per window bank and one for the fixed region, dispatched by the bank shown at run time, one for the interrupt entries and versioned RAM code through relift-ramcode, over the C emitter, for the runtime's Supervision run layer",
        normal: &[
            "relift-cpu-mos6502",
            "relift-emit",
            "relift-guest",
            "relift-ir",
            "relift-ramcode",
            "relift-supervision-analyze",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-ngp-analyze",
        why: "build-time Neo Geo Pocket code discovery over the lifted TLCS-900/H IR: the entry, the user interrupt vectors, BIOS exits, bounded jump tables and code copied to work RAM; analysis only",
        normal: &["relift-cpu-tlcs900h", "relift-discover", "relift-ir"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-channelf-stage",
        why: "the Channel F stage of the command: import, build and run of a cartridge and the bundled or user-supplied BIOS over the stage contract, the guest, its discovery and its format",
        normal: &[
            "relift-cache",
            "relift-channelf",
            "relift-channelf-analyze",
            "relift-channelf-bios",
            "relift-channelf-formats",
            "relift-emit",
            "relift-input",
            "relift-proc",
            "relift-progress",
            "relift-stage",
            "toml",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-vectrex-stage",
        why: "the Vectrex stage of the command: import, build and run of a cartridge and the user's own system ROM over the stage contract, the guest, its discovery and its format",
        normal: &[
            "relift-cache",
            "relift-emit",
            "relift-input",
            "relift-proc",
            "relift-progress",
            "relift-stage",
            "relift-vectrex",
            "relift-vectrex-analyze",
            "relift-vectrex-formats",
            "toml",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-odyssey2-stage",
        why: "the Odyssey 2 stage of the command: import, build and run of a cartridge and the user's BIOS and character ROM over the stage contract, the guest, its discovery and its format",
        normal: &[
            "relift-cache",
            "relift-emit",
            "relift-input",
            "relift-odyssey2",
            "relift-odyssey2-analyze",
            "relift-odyssey2-formats",
            "relift-proc",
            "relift-progress",
            "relift-stage",
            "toml",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-pokemini",
        why: "the Pokémon Mini guest: the S1C88 frontend under the console's map and a cartridge's code lifted and emitted as one unit for the cartridge banks, one for the exception entries and one per form of the code in RAM, over the C emitter, for the runtime's Pokémon Mini run layer",
        normal: &[
            "relift-cpu-s1c88",
            "relift-emit",
            "relift-guest",
            "relift-ir",
            "relift-pokemini-analyze",
        ],
        dev: &["relift-pokemini-formats"],
        build: NONE,
    },
    Charter {
        member: "relift-pokemini-stage",
        why: "the Pokémon Mini stage of the command: import, build and run of a .min cartridge (no BIOS shipped; discovery misses stop the build) over the stage contract, the guest, its discovery and its format",
        normal: &[
            "relift-cache",
            "relift-emit",
            "relift-input",
            "relift-pokemini",
            "relift-pokemini-analyze",
            "relift-pokemini-formats",
            "relift-proc",
            "relift-progress",
            "relift-stage",
            "toml",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-segacd-stage",
        why: "Sega CD disc import, original BIOS binding, staged sectors, RAM program versions, and native two-CPU build",
        normal: &[
            "relift-cache",
            "relift-emit",
            "relift-guest",
            "relift-input",
            "relift-proc",
            "relift-progress",
            "relift-ramcode",
            "relift-segacd",
            "relift-segacd-formats",
            "relift-stage",
            "sha2",
            "tempfile",
            "toml",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-genesis-stage",
        why: "Genesis cartridge import and static native and browser builds over the dual-CPU guest and the stage contract",
        normal: &[
            "relift-cache",
            "relift-emit",
            "relift-genesis",
            "relift-genesis-formats",
            "relift-guest",
            "relift-input",
            "relift-proc",
            "relift-progress",
            "relift-stage",
            "toml",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-supervision-stage",
        why: "the Supervision stage of the command: import, build and run of a cartridge (the console has no BIOS) over the stage contract, the guest, its discovery and its format",
        normal: &[
            "relift-cache",
            "relift-emit",
            "relift-input",
            "relift-proc",
            "relift-progress",
            "relift-stage",
            "relift-supervision",
            "relift-supervision-analyze",
            "relift-supervision-formats",
            "toml",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-c64-stage",
        why: "the Commodore 64 CLI stage: import, build and run of an image with user-supplied firmware",
        normal: &[
            "relift-c64",
            "relift-c64-analyze",
            "relift-c64-formats",
            "relift-cache",
            "relift-emit",
            "relift-guest",
            "relift-input",
            "relift-proc",
            "relift-progress",
            "relift-stage",
            "toml",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-ngp-stage",
        why: "the Neo Geo Pocket stage of the command: import, build and run of a cartridge over the stage contract, the guest, its discovery and its format",
        normal: &[
            "relift-cache",
            "relift-emit",
            "relift-input",
            "relift-ngp",
            "relift-ngp-analyze",
            "relift-ngp-formats",
            "relift-proc",
            "relift-progress",
            "relift-stage",
            "toml",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-ngp",
        why: "the Neo Geo Pocket guest: the TLCS-900/H frontend for the runtime's NGP run layer and code lifted and emitted one unit per flash chip, per RAM group and for the interrupt entries, over the C emitter",
        normal: &[
            "relift-cpu-tlcs900h",
            "relift-emit",
            "relift-guest",
            "relift-ir",
            "relift-ngp-analyze",
        ],
        dev: &["relift-ngp-formats"],
        build: NONE,
    },
    Charter {
        member: "relift-ws-analyze",
        why: "build-time WonderSwan code discovery over the lifted V30MZ IR: the reset jump, near and far calls through the ROM bank windows and their bank registers, vectors stored to the interrupt vector table, bounded jump tables and code copied to internal RAM; analysis only",
        normal: &[
            "relift-cpu-x86-v30mz",
            "relift-discover",
            "relift-ir",
            "relift-ws-formats",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-ws",
        why: "the WonderSwan guest: the V30MZ frontend under the machine's address map and code lifted and emitted one unit per 64 KiB ROM bank, per internal RAM group and for the interrupt entries, over the C emitter",
        normal: &[
            "relift-cpu-x86-v30mz",
            "relift-emit",
            "relift-guest",
            "relift-ir",
            "relift-ws-analyze",
        ],
        dev: &["relift-cache", "relift-ws-formats"],
        build: NONE,
    },
    Charter {
        member: "relift-cpu-z80-analyze",
        why: "build-time Z80 code discovery over the lifted IR with caller-provided memory mapping and interrupt policy",
        normal: &["relift-cpu-z80", "relift-ir"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-sms-analyze",
        why: "build-time Master System and Game Gear code discovery over the mapper, work RAM and stack",
        normal: &["relift-cpu-z80-analyze", "relift-sms-formats"],
        dev: &["relift-sms-formats"],
        build: NONE,
    },
    Charter {
        member: "relift-sms-tools",
        why: "single-purpose tools for Master System, Game Gear and SG-1000 files, including build-time code discovery",
        normal: &[
            "clap",
            "relift-cache",
            "relift-sms",
            "relift-sms-analyze",
            "relift-sms-formats",
            "serde_json",
        ],
        dev: &[
            "relift-cache",
            "relift-proc",
            "relift-sms-formats",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-n64-tools",
        why: "single-purpose tools for Nintendo 64 files, thin wrappers over relift-n64-formats and relift-n64-analyze, and `ir`, which prints blocks lifted by the guest's frontends",
        normal: &[
            "clap",
            "relift-cache",
            "relift-guest",
            "relift-ir",
            "relift-n64",
            "relift-n64-analyze",
            "relift-n64-formats",
            "serde_json",
        ],
        dev: &[
            "relift-cache",
            "relift-n64-formats",
            "relift-proc",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-nds-tools",
        why: "single-purpose tools for decrypted Nintendo DS files, thin wrappers over relift-nds-formats and relift-nds-analyze",
        normal: &[
            "clap",
            "relift-cache",
            "relift-nds-analyze",
            "relift-nds-formats",
            "serde_json",
        ],
        dev: &["relift-proc", "serde_json"],
        build: NONE,
    },
    Charter {
        member: "relift-switch-fonts",
        why: "the open fallback for the shared fonts: Noto variable fonts subset with the fontations subsetter and instanced with skrifa and write-fonts; national character sets from encoding_rs",
        normal: &[
            "encoding_rs",
            "read-fonts",
            "skera",
            "skrifa",
            "write-fonts",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-symbian-formats",
        why: "the Symbian OS files (first device the Nokia N-Gage): EKA1 E32 images with checksums, imports, exports and relocations, pre-9.1 SIS installers with conditions and zlib file data, and extracted drive trees, refusing EKA2 images and SISX installers by name; reads bytes only; not wired into relift yet",
        normal: &["flate2"],
        dev: &["relift-cache", "relift-proc"],
        build: NONE,
    },
    Charter {
        member: "relift-switch-formats",
        why: "decrypted Switch formats and the import; extraction writes through relift-cache",
        normal: &["lz4_flex", "relift-cache", "sha2", "zstd"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-switch-tools",
        why: "single-purpose tools for decrypted Switch files, thin wrappers over relift-switch-formats, and the IR dump over relift-cpu-arm64",
        normal: &[
            "clap",
            "relift-cache",
            "relift-cpu-arm64",
            "relift-ir",
            "relift-switch-formats",
            "serde_json",
        ],
        dev: &[
            "relift-cache",
            "relift-proc",
            "relift-switch-formats",
            "serde_json",
        ],
        build: NONE,
    },
    Charter {
        member: "relift-switch-shaders",
        why: "finds the SM86 shader programs of a Switch 2 dump and the SM53 programs of a Switch 1 dump (carving, containers, zlib and gzip streams found by content, Yaz0, UnityFS); reads decrypted dumps through relift-switch-formats, decodes candidate lines with relift-gpu-sm86 and relift-gpu-sm53 and writes through relift-cache",
        normal: &[
            "clap",
            "lz4_flex",
            "lzma-rs",
            "relift-cache",
            "relift-gpu-nv",
            "relift-gpu-sm53",
            "relift-gpu-sm86",
            "relift-proc",
            "relift-switch-formats",
            "serde_json",
            "zstd",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-linux-thunkgen",
        why: "generates the i386 Linux guest's library thunks from headers (zig's clang) and registries; writes through relift-cache, runs clang through relift-proc",
        normal: &[
            "clap",
            "relift-cache",
            "relift-proc",
            "roxmltree",
            "serde",
            "serde_json",
            "sha2",
            "toml",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-windows-thunkgen",
        why: "generates the Windows guest's callback table from the Win32 metadata (a pinned winmd file it reads itself)",
        normal: &["relift-cache", "sha2"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-windows",
        why: "the Windows guest: x86-64 and ARM64 PE images lifted and written back as host PE images, over the PE reader, the x86 and A64 frontends, discovery and the C emitter",
        normal: &[
            "relift-analyze",
            "relift-cpu-arm64",
            "relift-cpu-x86",
            "relift-emit",
            "relift-guest",
            "relift-ir",
            "relift-objfile",
            "relift-proc",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-macos-stage",
        why: "the macOS stage of the command: import of a Mach-O program with the player's shared cache, build of the program, dyld and the reached images, and the run, over the stage contract, the guest, its formats, discovery, the ARM64 frontend and the object reader, with the emitter's prelude and the self-description",
        normal: &[
            "relift-analyze",
            "relift-cache",
            "relift-cpu-arm64",
            "relift-emit",
            "relift-guest",
            "relift-info",
            "relift-macos",
            "relift-macos-formats",
            "relift-objfile",
            "relift-proc",
            "relift-progress",
            "relift-stage",
            "toml",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-macos",
        why: "the macOS guest: Mach-O programs and shared-cache images lifted per image, over the Mach-O and cache readers, the ARM64 and x86-64 frontends and discovery",
        normal: &[
            "relift-analyze",
            "relift-cpu-arm64",
            "relift-cpu-x86",
            "relift-emit",
            "relift-guest",
            "relift-macos-formats",
            "relift-objfile",
            "relift-proc",
        ],
        dev: &["relift-cache"],
        build: NONE,
    },
    Charter {
        member: "relift-ios-stage",
        why: "the iOS stage of the command: import of an iOS or iPadOS app with the player's shared cache over the stage contract, the iOS guest and its formats; lift and link its closure with the macOS stage",
        normal: &[
            "relift-cache",
            "relift-guest",
            "relift-ios",
            "relift-ios-formats",
            "relift-macos",
            "relift-macos-stage",
            "relift-objfile",
            "relift-progress",
            "relift-stage",
            "sha2",
            "toml",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-ios",
        why: "the iOS guest: an iOS or Mac Catalyst app's image closure over the shared cache, /System/iOSSupport and the app's embedded frameworks",
        normal: &[
            "relift-ios-formats",
            "relift-macos",
            "relift-macos-formats",
            "relift-objfile",
        ],
        dev: &["relift-cache", "zip"],
        build: NONE,
    },
    Charter {
        member: "relift-ios-formats",
        why: "an iOS or iPadOS app: the IPA or extracted .app, its Info.plist, embedded frameworks and the Mach-O platform and encryption checks, over the Mach-O reader",
        normal: &["plist", "relift-objfile", "zip"],
        dev: &["relift-cache"],
        build: NONE,
    },
    Charter {
        member: "relift-wince-formats",
        why: "the Windows CE and Windows Mobile program files: CE PE32 images, CAB installers, the .000 and _setup.xml setup files and the replay of an install into an object store folder; reads bytes only",
        normal: &["cab", "object", "relift-cache", "roxmltree"],
        dev: &["relift-proc"],
        build: NONE,
    },
    Charter {
        member: "relift-wince",
        why: "the Windows CE guest: a CE ARM program as a module at its preferred base with its imports bound to HLE ids, discovered over the ARMv4T and ARMv5TE function discovery and lifted over the 32-bit Arm frontend into C; not yet reached from the relift binary",
        normal: &[
            "relift-cpu-arm32",
            "relift-cpu-arm32-analyze",
            "relift-emit",
            "relift-guest",
            "relift-ir",
            "relift-wince-formats",
        ],
        dev: &["relift-cache", "relift-proc", "serde_json"],
        build: NONE,
    },
    Charter {
        member: "relift-macos-formats",
        why: "the dyld shared cache of a player's Mac: its files, mappings, images and slide info, over the Mach-O reader",
        normal: &["relift-objfile"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-ramcode",
        why: "RAM code versions for every lifter, CPU-neutral: versions by fetch place and content hash under the CPU's match rule, the build-time run's recording interface and the runtime dispatch tables; no dependencies",
        normal: NONE,
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-names",
        why: "guest symbols as host names (Switch today, any Itanium C++ guest), over the guest contract's naming trait only",
        normal: &["relift-guest"],
        dev: &["cpp_demangle"],
        build: NONE,
    },
    Charter {
        member: "relift-switch",
        why: "the Switch guest over its formats and the ARM64 frontend, and the native-execution patch table its native-only programs link",
        normal: &[
            "relift-cpu-arm64",
            "relift-guest",
            "relift-ir",
            "relift-objfile",
            "relift-switch-formats",
            "relift-names",
            "relift-native",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-linux-stage",
        why: "the Linux stage of the command: import of an ELF program with its sysroot closure, build for this host or a cross target with the cold copy, mods and the run-time code engine, its wasm32-wasip1 command and the run, over the stage contract, the guest, discovery, the CPU frontends, the emitter and its cache, and the self-description",
        normal: &[
            "relift-analyze",
            "relift-cache",
            "relift-cpu-arm64",
            "relift-cpu-x86",
            "relift-emit",
            "relift-guest",
            "relift-info",
            "relift-liftcache",
            "relift-linux",
            "relift-objfile",
            "relift-proc",
            "relift-progress",
            "relift-rtcode",
            "relift-stage",
            "toml",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-linux",
        why: "the Linux guest: ELF loading and CPU frontends feeding discovery and the C emitter",
        normal: &[
            "relift-analyze",
            "relift-cpu-arm32",
            "relift-cpu-arm64",
            "relift-cpu-mips",
            "relift-cpu-ppc",
            "relift-cpu-riscv",
            "relift-cpu-x86",
            "relift-emit",
            "relift-guest",
            "relift-ir",
            "relift-liftcache",
            "relift-objfile",
            "relift-proc",
        ],
        dev: &["relift-cache"],
        build: NONE,
    },
    Charter {
        member: "relift-gb-stage",
        why: "the Game Boy stage of the command: import, native and WASI builds and run of a cartridge over the stage contract, the guest, its discovery and its format, with the device library, the emitter's prelude and the self-description",
        normal: &[
            "relift-cache",
            "relift-emit",
            "relift-gb",
            "relift-gb-analyze",
            "relift-gb-formats",
            "relift-info",
            "relift-input",
            "relift-proc",
            "relift-progress",
            "relift-stage",
            "toml",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-gb",
        why: "the Game Boy guest: the exact-mode SM83 frontend and a ROM lifted and emitted one unit per bank, over discovery and the C emitter",
        normal: &[
            "relift-cpu-sm83",
            "relift-emit",
            "relift-gb-analyze",
            "relift-gb-formats",
            "relift-guest",
            "relift-ir",
        ],
        dev: &["relift-build", "relift-cache", "relift-proc"],
        build: NONE,
    },
    Charter {
        member: "relift-gba-stage",
        why: "the Game Boy Advance stage of the command: import, native and WASI builds and run of a cartridge over the stage contract, the guest, its discovery and its format, with the emitter's hook type and the self-description",
        normal: &[
            "relift-cache",
            "relift-emit",
            "relift-gba",
            "relift-gba-analyze",
            "relift-gba-formats",
            "relift-info",
            "relift-input",
            "relift-proc",
            "relift-progress",
            "relift-stage",
            "toml",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-gba",
        why: "the Game Boy Advance guest: the ARMv4T frontend for the runtime's GBA layer and a ROM lifted and emitted as one unit, over discovery and the C emitter",
        normal: &[
            "relift-cpu-arm32",
            "relift-discover",
            "relift-emit",
            "relift-gba-analyze",
            "relift-guest",
            "relift-ir",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-sms-stage",
        why: "the Master System stage of the command: import, native and WASI builds and run of a Sega 8-bit, ColecoVision or MSX1 cartridge with its BIOS over the stage contract, the guest, its discovery and its format, with the emitter's prelude, ROM patch identity and the self-description's JSON",
        normal: &[
            "relift-cache",
            "relift-emit",
            "relift-info",
            "relift-input",
            "relift-proc",
            "relift-progress",
            "relift-sms",
            "relift-sms-analyze",
            "relift-sms-formats",
            "relift-stage",
            "serde_json",
            "toml",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-sms",
        why: "the Master System and Game Gear guest: the Z80 frontend for the runtime's SMS run layer and code lifted and emitted one unit per ROM bank and slot and per RAM group, over the C emitter",
        normal: &[
            "relift-cpu-z80",
            "relift-emit",
            "relift-guest",
            "relift-ir",
            "relift-sms-formats",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-n64-stage",
        why: "the Nintendo 64 stage of the command: import, native and WASI builds and run of a cartridge or 64DD disk over the stage contract, the guest, its discovery and its format, with parallel-rdp's runtime compiles, the emitter's prelude and the picture settings' JSON",
        normal: &[
            "relift-build",
            "relift-cache",
            "relift-emit",
            "relift-info",
            "relift-input",
            "relift-n64",
            "relift-n64-analyze",
            "relift-n64-formats",
            "relift-proc",
            "relift-progress",
            "relift-stage",
            "serde_json",
            "toml",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-n64",
        why: "the Nintendo 64 guest: the VR4300 and RSP frontends for the runtime's N64 and RSP layers and a ROM lifted and emitted as one unit per segment and per RSP image, over discovery and the C emitter",
        normal: &[
            "relift-cpu-mips",
            "relift-cpu-rsp",
            "relift-emit",
            "relift-guest",
            "relift-ir",
            "relift-n64-analyze",
            "relift-n64-formats",
        ],
        dev: &["relift-cache"],
        build: NONE,
    },
    Charter {
        member: "relift-orbis-stage",
        why: "the PS4 and PS5 command stage, over the shared Orbis loader and x86-64 lifter; its checked math tests locate clang through relift-build",
        normal: &[
            "relift-cache",
            "relift-emit",
            "relift-gpu-amdgpu",
            "relift-guest",
            "relift-info",
            "relift-input",
            "relift-orbis",
            "relift-orbis-formats",
            "relift-proc",
            "relift-progress",
            "relift-stage",
            "serde",
            "serde_json",
            "sha2",
            "toml",
        ],
        dev: &["relift-build"],
        build: NONE,
    },
    Charter {
        member: "relift-vita-stage",
        why: "the PS Vita stage of the command: import, build and run of a decrypted eboot.bin, ELF or app folder over the stage contract, the guest, its discovery, its formats and the NID names of its imports, with the emitter's prelude and the self-description",
        normal: &[
            "relift-cache",
            "relift-emit",
            "relift-info",
            "relift-input",
            "relift-proc",
            "relift-progress",
            "relift-stage",
            "relift-vita",
            "relift-vita-analyze",
            "relift-vita-formats",
            "relift-vita-nids",
            "toml",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-3ds-stage",
        why: "the Nintendo 3DS stage of the command: import, build and run of a 3DSX or CXI over the stage contract, the guest, its discovery and its formats, with the emitter's prelude and the self-description",
        normal: &[
            "relift-3ds",
            "relift-3ds-analyze",
            "relift-3ds-formats",
            "relift-cache",
            "relift-emit",
            "relift-info",
            "relift-proc",
            "relift-progress",
            "relift-stage",
            "toml",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-3ds",
        why: "the Nintendo 3DS guest: the ARM11 frontend for the runtime's 3DS layer (SVC traps, TLS, exclusives) and a 3DSX or CXI program's code lifted and emitted, over discovery and the C emitter",
        normal: &[
            "relift-3ds-analyze",
            "relift-3ds-formats",
            "relift-cpu-arm32",
            "relift-cpu-teak-frontend",
            "relift-emit",
            "relift-guest",
            "relift-ir",
            "sha2",
        ],
        dev: &["relift-cache"],
        build: NONE,
    },
    Charter {
        member: "relift-nds-stage",
        why: "the Nintendo DS stage of the command: import, native and WASI builds and run of a cartridge over the stage contract, the guest, its discovery and its format, with the emitter's prelude and the self-description",
        normal: &[
            "relift-cache",
            "relift-cpu-teak-frontend",
            "relift-emit",
            "relift-info",
            "relift-input",
            "relift-nds",
            "relift-nds-analyze",
            "relift-nds-formats",
            "relift-proc",
            "relift-progress",
            "relift-stage",
            "toml",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-nds",
        why: "the Nintendo DS guest: the frontend of both CPUs for the runtime's NDS layer and a cartridge's units lifted and emitted, over discovery and the C emitter",
        normal: &[
            "relift-cpu-arm32",
            "relift-discover",
            "relift-emit",
            "relift-guest",
            "relift-ir",
            "relift-nds-analyze",
            "relift-nds-formats",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-ps3-stage",
        why: "the PlayStation 3 stage of the command: import of a decrypted PPU ELF or a game tree, build of the program with its SPU images, the LV2 runtime and the NV40 shader translator, and the run, over the stage contract, the guest and its formats, with the blob emitter",
        normal: &[
            "relift-cache",
            "relift-emit",
            "relift-guest",
            "relift-proc",
            "relift-progress",
            "relift-ps3",
            "relift-ps3-formats",
            "relift-stage",
            "toml",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-ps3",
        why: "the PlayStation 3 guest: a decrypted PPU program discovered and emitted as C over the PPU ELF reader, discovery, the C emitter and the PowerPC frontend (the Cell PPE), and an SDK sample run on the IR interpreter; not yet reached from the relift binary",
        normal: &[
            "relift-analyze",
            "relift-cpu-ppc",
            "relift-cpu-spu",
            "relift-emit",
            "relift-guest",
            "relift-ir",
            "relift-ps3-formats",
        ],
        dev: &["relift-cache", "relift-proc"],
        build: NONE,
    },
    Charter {
        member: "relift-psp",
        why: "the PlayStation Portable guest: the Allegrex frontend for the runtime's PSP layer and a decrypted ELF or PRX relocated at a fixed base, lifted by discovery with import stubs as HLE calls; not yet reached from the relift binary",
        normal: &[
            "relift-analyze",
            "relift-cpu-mips",
            "relift-emit",
            "relift-guest",
            "relift-ir",
            "relift-psp-formats",
        ],
        dev: &["relift-cache", "relift-proc"],
        build: NONE,
    },
    Charter {
        member: "relift-ps2",
        why: "the PlayStation 2 guest: the R5900 frontend for the runtime's EE layer and an EE ELF lifted by discovery and emitted as C; not yet reached from the relift binary",
        normal: &[
            "relift-analyze",
            "relift-cpu-mips",
            "relift-emit",
            "relift-guest",
            "relift-ir",
        ],
        dev: &["relift-cache", "relift-proc"],
        build: NONE,
    },
    Charter {
        member: "relift-ps1-stage",
        why: "the PlayStation stage of the command: import, build and run of a PS-EXE or disc over the stage contract, the guest and discovery progress",
        normal: &[
            "relift-analyze",
            "relift-cache",
            "relift-proc",
            "relift-progress",
            "relift-ps1",
            "relift-stage",
            "sha2",
            "toml",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-ps1",
        why: "the PlayStation guest: the R3000A frontend for the runtime's PS1 layer and a PS-EXE lifted by discovery and emitted as C",
        normal: &[
            "relift-analyze",
            "relift-cpu-mips",
            "relift-emit",
            "relift-guest",
            "relift-ir",
        ],
        dev: &["relift-cache", "relift-proc"],
        build: NONE,
    },
    Charter {
        member: "relift-testguest",
        why: "the synthetic guest the core is tested against",
        normal: &["relift-ir"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-arm64-gen",
        why: "the Arm64 template generator over the decoder, the IR and the Sail frontend, run by hand; nothing links it",
        normal: &["relift-cpu-arm64", "relift-ir", "relift-sail"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-arm32-gen",
        why: "the ARMv4T decode table and template generator over the lifter's register file and the Sail frontend, run by hand; nothing links it",
        normal: &["relift-cpu-arm32", "relift-sail"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-mips-gen",
        why: "the VR4300 decode table and template generator over the lifter's register file and the Sail frontend, run by hand; nothing links it",
        normal: &["relift-cpu-mips", "relift-sail"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-riscv-gen",
        why: "the RISC-V decode table and template generator over the official Sail RISC-V model, the lifter's profiles and the Sail frontend, run by hand; nothing links it",
        normal: &["relift-cpu-riscv", "relift-sail"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-teak-gen",
        why: "TeakLite II decoder generator over the shared Sail frontend",
        normal: &["relift-sail"],
        dev: &["relift-cpu-teak"],
        build: NONE,
    },
    Charter {
        member: "relift-cpu-rsp-gen",
        why: "the RSP decode table and template generator over the lifter's register file and the Sail frontend, run by hand; nothing links it",
        normal: &["relift-cpu-rsp", "relift-sail"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-sm83-gen",
        why: "the SM83 template generator over the opcode table and the Sail frontend, run by hand; nothing links it",
        normal: &["relift-cpu-sm83", "relift-sail"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-x86-gen",
        why: "the IA-32 template generator and known-answer recorder over the Sail x86 model and the Sail frontend, run by hand; nothing links it",
        normal: &[
            "relift-cache",
            "relift-cpu-x86",
            "relift-ir",
            "relift-proc",
            "relift-sail",
        ],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-spu-gen",
        why: "the SPU template generator over the lifter's register file and the Sail frontend, run by hand; nothing links it",
        normal: &["relift-cpu-spu", "relift-sail"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-ppc-gen",
        why: "the PowerPC template generator over the lifter's profiles and the Sail frontend, run by hand; nothing links it",
        normal: &["relift-cpu-ppc", "relift-sail"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-m68k-gen",
        why: "the 68000 template generator over m68k-sail, our overlay and the Sail frontend, run by hand, writing the templates' tables through relift-cache; nothing links it",
        normal: &["relift-cache", "relift-cpu-m68k", "relift-sail"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-mos6502-gen",
        why: "the 6502 template generator over our Sail model and the Sail frontend, run by hand; nothing links it",
        normal: &["relift-cpu-mos6502", "relift-sail"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-w65c816-gen",
        why: "the 65C816 template generator over our Sail model and the Sail frontend, run by hand; nothing links it",
        normal: &["relift-cpu-w65c816", "relift-sail"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-avm2-gen",
        why: "the AVM2 template generator over our Sail model and the Sail frontend, run by hand; nothing links it",
        normal: &["relift-cpu-avm2", "relift-sail"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-m6809-gen",
        why: "the 6809 template generator over our Sail model and the Sail frontend, run by hand; nothing links it",
        normal: &["relift-cpu-m6809", "relift-sail"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-cp1610-gen",
        why: "the CP1610 template generator over our Sail model and the Sail frontend, run by hand; nothing links it",
        normal: &["relift-cpu-cp1610", "relift-sail"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-spc700-gen",
        why: "the SPC700 template generator over our Sail model and the Sail frontend, run by hand; nothing links it",
        normal: &["relift-cpu-spc700", "relift-sail"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-sh-gen",
        why: "the SuperH decode table and template generator over our Sail models and the Sail frontend, run by hand; nothing links it",
        normal: &["relift-cpu-sh", "relift-sail"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-z80-gen",
        why: "the Z80 template generator over the lifter's template groups and the Sail frontend, run by hand, writing the templates' tables through relift-cache; nothing links it",
        normal: &["relift-cache", "relift-cpu-z80", "relift-sail"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-dalvik-gen",
        why: "the Dalvik template generator over the lifter's template groups and the Sail frontend, run by hand, with the dexdump decode oracle test (which starts dexdump through relift-proc); nothing links it",
        normal: &["relift-cpu-dalvik", "relift-sail"],
        dev: &["relift-proc"],
        build: NONE,
    },
    Charter {
        member: "relift-cpu-jvm-gen",
        why: "the JVM template generator over the lifter's template groups and the Sail frontend, and the writer of runtime/cpus/jvm's native-method table through relift-cache, run by hand; nothing links it",
        normal: &["relift-cache", "relift-cpu-jvm", "relift-sail"],
        dev: &["relift-cpu-jvm-testkit", "relift-proc"],
        build: NONE,
    },
    Charter {
        member: "relift-cpu-jvm-testkit",
        why: "test support for the JVM frontend's oracles: the fixture class tables and a fake resolver, shared by the semantics test of relift-cpu-jvm and the javap test of relift-cpu-jvm-gen; a dev-dependency only",
        normal: &["relift-cpu-jvm"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-tlcs900h-gen",
        why: "the TLCS-900/H template generator over the lifter's template groups and the Sail frontend, run by hand; nothing links it",
        normal: &["relift-cpu-tlcs900h", "relift-sail"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-x86-v30mz-gen",
        why: "the 16-bit x86 template generator (V30MZ variant) over the lifter's template groups and the Sail frontend, run by hand; nothing links it",
        normal: &["relift-cpu-x86-v30mz", "relift-sail"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-f8-asm",
        why: "our own F8 assembler for test cartridges and firmware, run by hand or by tests; its encodings are checked against the lifter's templates",
        normal: &["relift-cache"],
        dev: &["relift-cpu-f8", "relift-ir"],
        build: NONE,
    },
    Charter {
        member: "relift-cpu-f8-gen",
        why: "the F8 template generator over the lifter's template groups and the Sail frontend, run by hand; nothing links it",
        normal: &["relift-cpu-f8", "relift-sail"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-v810-gen",
        why: "the NEC V810 decode table and template generator over the Sail frontend, run by hand; nothing links it",
        normal: &["relift-cpu-v810", "relift-sail"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-s1c88-gen",
        why: "the S1C88 template generator over the lifter's template groups and the Sail frontend, run by hand; nothing links it",
        normal: &["relift-cpu-s1c88", "relift-sail"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift-cpu-mcs48-gen",
        why: "the MCS-48 template generator over the lifter's template groups and the Sail frontend, run by hand; nothing links it",
        normal: &["relift-cpu-mcs48", "relift-sail"],
        dev: NONE,
        build: NONE,
    },
    Charter {
        member: "relift",
        why: "the binary: settings, dispatch and the guest registry",
        normal: &[
            "bzip2",
            "clap",
            "cms",
            "configulator-rs",
            "der",
            "flate2",
            "image-webp",
            "jpeg-decoder",
            "lzma-rust2",
            "png",
            "relift-analyze",
            "relift-build",
            "relift-cache",
            "relift-cpu-arm64",
            "relift-cpu-x86",
            "relift-cpu-sm83",
            "relift-diff",
            "relift-emit",
            "relift-3ds-stage",
            "relift-gb-stage",
            "relift-gc-stage",
            "relift-gba-stage",
            "relift-genesis-stage",
            "relift-segacd-stage",
            "relift-gpu-nv",
            "relift-gpu-sm86",
            "relift-gpu-table",
            "relift-guest",
            "relift-http",
            "relift-info",
            "relift-input",
            "relift-ir",
            "relift-liftcache",
            "relift-linux",
            "relift-linux-stage",
            "relift-manifest",
            "relift-native",
            "relift-ios-stage",
            "relift-macos-stage",
            "relift-n64-stage",
            "relift-nds-stage",
            "relift-ngp-stage",
            "relift-channelf-stage",
            "relift-vectrex-stage",
            "relift-odyssey2-stage",
            "relift-supervision-stage",
            "relift-c64-stage",
            "relift-pce-stage",
            "relift-vb-stage",
            "relift-pokemini-stage",
            "relift-xbox-stage",
            "relift-java-stage",
            "relift-vita-stage",
            "relift-objfile",
            "relift-patch",
            "relift-proc",
            "relift-rtcode",
            "relift-progress",
            "relift-prompts",
            "relift-ps1-stage",
            "relift-orbis-stage",
            "relift-ps3-stage",
            "relift-sms-stage",
            "relift-stage",
            "relift-sysfiles",
            "relift-switch",
            "relift-switch-fonts",
            "relift-switch-formats",
            "relift-names",
            "relift-switch-shaders",
            "relift-wasm",
            "relift-wasm-stage",
            "relift-windows",
            "rsa",
            "rustix",
            "serde",
            "serde_json",
            "sha2",
            "tar",
            "toml",
            "uds_windows",
            "x509-cert",
            "zip",
            "zstd",
        ],
        dev: &[
            "lzma-rust2",
            "nod",
            "relift-3ds-formats",
            "relift-cpu-arm32-analyze",
            "relift-cpu-cp1610",
            "relift-cpu-f8",
            "relift-cpu-m6809",
            "relift-cpu-m68k",
            "relift-cpu-mcs48",
            "relift-cpu-mos6502",
            "relift-cpu-ppc",
            "relift-cpu-s1c88",
            "relift-cpu-spc700",
            "relift-cpu-tlcs900h",
            "relift-cpu-w65c816",
            "relift-cpu-x86",
            "relift-cpu-z80",
            "relift-gb-formats",
            "relift-gba-formats",
            "relift-gpu-pica",
            "relift-n64-formats",
            "relift-nds",
            "relift-nds-formats",
            "relift-orbis-formats",
            "relift-ps3-formats",
            "relift-sms",
            "relift-sms-formats",
            "relift-testguest",
            "relift-vb-formats",
            "relift-vita-analyze",
            "sha1",
        ],
        build: &["relift-cache", "sha2", "toml", "zstd"],
    },
    Charter {
        member: "relift-keyguard",
        why: "CI-only distribution scanner; SHA-256 fingerprints and archive readers",
        normal: &[
            "flate2",
            "relift-proc",
            "sha2",
            "tar",
            "tempfile",
            "zip",
            "zstd",
        ],
        dev: &["relift-cache"],
        build: NONE,
    },
];

/// The folder a member sits in, which is what the cut edges are about.
#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
enum Folder {
    Core,
    Cpus,
    /// `gpus/<gpu>`, a GPU shader decoder and translator.
    Gpus,
    /// `guests/<name>/*`; each name is its own guest.
    Guest(String),
    /// `testguest/`, a guest of its own.
    TestGuest,
    /// `relift/`, the CLI and its release check.
    Tool,
    /// `cpus/<cpu>/gen`, a generator run by hand to refresh committed code.
    Generator,
}

impl Folder {
    fn of(rel: &str) -> Folder {
        let parts: Vec<&str> = rel.split('/').collect();
        match parts.as_slice() {
            ["core", _] => Folder::Core,
            ["cpus", _] => Folder::Cpus,
            ["gpus", _] => Folder::Gpus,
            ["guests", name, _] => Folder::Guest((*name).to_string()),
            ["testguest"] => Folder::TestGuest,
            ["relift"] | ["relift", "keyguard"] => Folder::Tool,
            ["cpus", _, "gen"] => Folder::Generator,
            ["cpus", "x86", "v30mz", "gen"] => Folder::Generator,
            ["guests", _, _, "gen"] => Folder::Generator,
            ["cpus", _, "templates", _] => Folder::Cpus,
            ["cpus", _, _] => Folder::Cpus,
            _ => {
                panic!("member at {rel} sits in no folder the charter knows; add it to Folder::of")
            }
        }
    }

    fn is_guest(&self) -> bool {
        matches!(self, Folder::Guest(_) | Folder::TestGuest)
    }
}

/// One member as the metadata lists it.
#[derive(Clone)]
struct Member {
    name: String,
    /// The graph band, from `[package.metadata.relift]` of the manifest. A
    /// crate may declare crates in its own band or a lower one, never a
    /// higher one.
    band: u8,
    /// The manifest directory relative to the root, `/`-separated.
    rel: String,
    folder: Folder,
    /// Declared edges: `(kind, dependency name)`.
    declared: BTreeSet<(Kind, String)>,
}

/// The whole workspace as one `cargo metadata` read.
#[derive(Clone)]
struct Workspace {
    root: PathBuf,
    /// Members by package id.
    members: BTreeMap<String, Member>,
    /// Every package in the graph, member or not: id to (name, manifest dir).
    packages: BTreeMap<String, (String, PathBuf)>,
    /// Resolved edges by package id: `(dependency id, kinds)`.
    resolved: BTreeMap<String, Vec<(String, BTreeSet<Kind>)>>,
    /// The root manifest's `workspace.exclude`.
    exclude: Vec<String>,
}

fn workspace() -> &'static Workspace {
    static READ: OnceLock<Workspace> = OnceLock::new();
    READ.get_or_init(|| read_workspace(Path::new(ROOT)))
}

fn metadata(dir: &Path, extra: &[&str]) -> serde_json::Value {
    let out = relift_proc::command(env!("CARGO"))
        .args(["metadata", "--format-version", "1"])
        .args(extra)
        .current_dir(dir)
        .output()
        .expect("cargo metadata runs");
    assert!(
        out.status.success(),
        "cargo metadata failed in {}:\n{}",
        dir.display(),
        String::from_utf8_lossy(&out.stderr)
    );
    serde_json::from_slice(&out.stdout).expect("cargo metadata emits JSON")
}

fn manifest_dir(p: &serde_json::Value) -> PathBuf {
    PathBuf::from(
        p["manifest_path"]
            .as_str()
            .expect("a package has a manifest path"),
    )
    .parent()
    .expect("a manifest sits in a directory")
    .to_path_buf()
}

fn relative(root: &Path, dir: &Path) -> Option<String> {
    dir.strip_prefix(root)
        .ok()
        .map(|r| r.to_string_lossy().replace('\\', "/"))
}

fn read_workspace(root: &Path) -> Workspace {
    let root = std::fs::canonicalize(root).expect("the workspace root resolves");
    let meta = metadata(&root, &[]);
    let member_ids: BTreeSet<&str> = meta["workspace_members"]
        .as_array()
        .expect("metadata carries workspace_members")
        .iter()
        .map(|id| id.as_str().expect("a member id is a string"))
        .collect();
    let mut members = BTreeMap::new();
    let mut packages = BTreeMap::new();
    for p in meta["packages"]
        .as_array()
        .expect("metadata carries packages")
    {
        let id = p["id"].as_str().expect("a package has an id").to_string();
        let name = p["name"]
            .as_str()
            .expect("a package has a name")
            .to_string();
        let dir = manifest_dir(p);
        packages.insert(id.clone(), (name.clone(), dir.clone()));
        if !member_ids.contains(id.as_str()) {
            continue;
        }
        let rel = relative(&root, &dir)
            .unwrap_or_else(|| panic!("member {name} sits outside the root at {}", dir.display()));
        let declared = p["dependencies"]
            .as_array()
            .expect("a package carries dependencies")
            .iter()
            .map(|d| {
                (
                    Kind::parse(&d["kind"]),
                    d["name"]
                        .as_str()
                        .expect("a dependency has a name")
                        .to_string(),
                )
            })
            .collect();
        let band = p["metadata"]["relift"]["band"]
            .as_str()
            .unwrap_or_else(|| panic!("{name} has no [package.metadata.relift] band"))
            .parse()
            .unwrap_or_else(|_| panic!("the band of {name} is not a number"));
        members.insert(
            id,
            Member {
                name,
                band,
                folder: Folder::of(&rel),
                rel,
                declared,
            },
        );
    }
    let resolved = meta["resolve"]["nodes"]
        .as_array()
        .expect("metadata carries a resolve")
        .iter()
        .map(|n| {
            let deps = n["deps"]
                .as_array()
                .expect("a node carries deps")
                .iter()
                .map(|d| {
                    let kinds = d["dep_kinds"]
                        .as_array()
                        .expect("a dep carries dep_kinds")
                        .iter()
                        .map(|k| Kind::parse(&k["kind"]))
                        .collect();
                    (
                        d["pkg"].as_str().expect("a dep has a pkg id").to_string(),
                        kinds,
                    )
                })
                .collect();
            (
                n["id"].as_str().expect("a node has an id").to_string(),
                deps,
            )
        })
        .collect();
    let manifest =
        std::fs::read_to_string(root.join("Cargo.toml")).expect("the root manifest reads");
    let exclude = manifest
        .lines()
        .find_map(|l| l.trim().strip_prefix("exclude = "))
        .map(|list| {
            list.trim_matches(|c| c == '[' || c == ']')
                .split(',')
                .map(|s| s.trim().trim_matches('"').to_string())
                .filter(|s| !s.is_empty())
                .collect()
        })
        .unwrap_or_default();
    Workspace {
        root,
        members,
        packages,
        resolved,
        exclude,
    }
}

/// A route for a failure message: `a -> (normal) b -> (dev) c`.
fn render(ws: &Workspace, from: &str, route: &[(Kind, String)]) -> String {
    let mut out = ws.packages[from].0.clone();
    for (kind, id) in route {
        out.push_str(&format!(" -> ({}) {}", kind.label(), ws.packages[id].0));
    }
    out
}

impl Workspace {
    fn id_of(&self, name: &str) -> &str {
        self.members
            .iter()
            .find(|(_, m)| m.name == name)
            .map(|(id, _)| id.as_str())
            .unwrap_or_else(|| {
                panic!("{name} is not a workspace member, so no rule about it reads anything")
            })
    }

    fn member(&self, name: &str) -> &Member {
        &self.members[self.id_of(name)]
    }

    /// Every package the resolved graph reaches from `from`, each mapped to
    /// one shortest route. The first hop may be of any kind; later hops must
    /// be normal or build, since Cargo does not make dev-dependencies
    /// transitive.
    fn closure(&self, from: &str) -> BTreeMap<String, Vec<(Kind, String)>> {
        let mut routes: BTreeMap<String, Vec<(Kind, String)>> = BTreeMap::new();
        let mut queue = VecDeque::from([from.to_string()]);
        while let Some(node) = queue.pop_front() {
            let here = routes.get(&node).cloned().unwrap_or_default();
            for (dep, kinds) in self.resolved.get(&node).into_iter().flatten() {
                let kind = if node == from {
                    kinds.iter().next().copied()
                } else {
                    kinds.iter().copied().find(|k| *k != Kind::Dev)
                };
                let Some(kind) = kind else { continue };
                if dep == from || routes.contains_key(dep) {
                    continue;
                }
                let mut route = here.clone();
                route.push((kind, dep.clone()));
                routes.insert(dep.clone(), route);
                queue.push_back(dep.clone());
            }
        }
        routes
    }

    /// Every package `from` links into a build of its own (normal and build
    /// edges only, at every hop), so what its tests compile is left out.
    fn linked(&self, from: &str) -> BTreeSet<String> {
        let mut seen = BTreeSet::new();
        let mut queue = VecDeque::from([from.to_string()]);
        while let Some(node) = queue.pop_front() {
            for (dep, kinds) in self.resolved.get(&node).into_iter().flatten() {
                if kinds.iter().any(|k| *k != Kind::Dev) && seen.insert(dep.clone()) {
                    queue.push_back(dep.clone());
                }
            }
        }
        seen
    }

    /// The members of `closure` and the routes to them.
    fn members_reached(&self, from: &str) -> Vec<(&Member, Vec<(Kind, String)>)> {
        self.closure(from)
            .into_iter()
            .filter_map(|(id, route)| self.members.get(&id).map(|m| (m, route)))
            .collect()
    }

    fn in_folder(&self, pick: impl Fn(&Folder) -> bool) -> Vec<(&str, &Member)> {
        self.members
            .iter()
            .filter(|(_, m)| pick(&m.folder))
            .map(|(id, m)| (id.as_str(), m))
            .collect()
    }
}

/// The row of every generated 32-bit x86 template crate
/// (`cpus/x86/templates/32-*`, named `relift-cpu-x86-t32-<map>-<k>`): the
/// generator fixes how many there are, so they share one row.
const X86_TEMPLATES_32: &str = "relift-cpu-x86-t32-*";

/// The row of every generated 64-bit mode x86 template crate.
const X86_TEMPLATES_64: &str = "relift-cpu-x86-t64-*";

/// The charter row name of member `name`.
fn row_name(name: &str) -> &str {
    if name.ends_with("-shared") || name == "relift-cpu-x86-t32-sys" {
        name
    } else if name.starts_with("relift-cpu-x86-t32-") {
        X86_TEMPLATES_32
    } else if name.starts_with("relift-cpu-x86-t64-") {
        X86_TEMPLATES_64
    } else {
        name
    }
}

fn charter(member: &str) -> &'static Charter {
    let member = row_name(member);
    CHARTERS
        .iter()
        .find(|c| c.member == member)
        .unwrap_or_else(|| panic!("no charter row for {member}"))
}

/// Fails with every broken rule at once, not just the first.
fn report(what: &str, broken: Vec<String>) {
    assert!(
        broken.is_empty(),
        "{what}: {} broken\n{}",
        broken.len(),
        broken.join("\n")
    );
}

/// Every member has exactly one row and every row names a member, so a new
/// crate cannot join the workspace without a written ceiling.
#[test]
fn every_member_has_a_charter_row() {
    let ws = workspace();
    let members: BTreeSet<&str> = ws.members.values().map(|m| row_name(&m.name)).collect();
    let rows: BTreeSet<&str> = CHARTERS.iter().map(|c| c.member).collect();
    assert_eq!(rows.len(), CHARTERS.len(), "a member has two charter rows");
    assert_eq!(
        members, rows,
        "the workspace members and the charter rows differ; add or strike a row"
    );
}

/// Every member declares exactly what its row lists, per kind.
#[test]
fn every_declared_ceiling_holds() {
    let ws = workspace();
    let mut broken = Vec::new();
    for m in ws.members.values() {
        let row = charter(&m.name);
        for (kind, allowed) in [
            (Kind::Normal, row.normal),
            (Kind::Dev, row.dev),
            (Kind::Build, row.build),
        ] {
            let have: BTreeSet<&str> = m
                .declared
                .iter()
                .filter(|(k, _)| *k == kind)
                .map(|(_, n)| n.as_str())
                .collect();
            let want: BTreeSet<&str> = allowed.iter().copied().collect();
            for extra in have.difference(&want) {
                broken.push(format!(
                    "{} declares {} dependency {extra}, which its row does not list ({})",
                    m.name,
                    kind.label(),
                    row.why
                ));
            }
            for missing in want.difference(&have) {
                broken.push(format!(
                    "{}'s row lists {} dependency {missing}, which it no longer declares; strike it",
                    m.name,
                    kind.label()
                ));
            }
        }
    }
    report("dependency ceilings", broken);
}

/// No edge between members, of any kind, points to a higher band.
#[test]
fn the_band_order_holds() {
    let ws = workspace();
    let names: BTreeSet<&str> = ws.members.values().map(|m| m.name.as_str()).collect();
    let bands: BTreeMap<&str, u8> = ws
        .members
        .values()
        .map(|m| (m.name.as_str(), m.band))
        .collect();
    let mut broken = Vec::new();
    let mut edges = 0;
    for m in ws.members.values() {
        let band = m.band;
        for (kind, dep) in &m.declared {
            if !names.contains(dep.as_str()) {
                continue;
            }
            edges += 1;
            let dep_band = bands[dep.as_str()];
            if dep_band > band {
                broken.push(format!(
                    "{} (band {band}) declares {} dependency {dep} (band {dep_band}); nothing in a lower band may depend on a higher one",
                    m.name,
                    kind.label()
                ));
            }
        }
    }
    assert!(
        edges >= 20,
        "control: only {edges} edges between members, too few to be this workspace"
    );
    report("band order", broken);
}

/// No member depends on a generator: generated code is committed, so a
/// build never runs one.
#[test]
fn no_member_reaches_a_generator() {
    let ws = workspace();
    let gens = ws.in_folder(|f| *f == Folder::Generator);
    assert!(
        !gens.is_empty(),
        "control: no member under cpus/*/gen, so this rule checks nothing"
    );
    for (id, m) in gens.iter().filter(|(_, m)| m.rel.starts_with("cpus/")) {
        assert!(
            ws.members_reached(id)
                .iter()
                .any(|(r, _)| r.folder == Folder::Cpus),
            "control: {} reaches no cpus/ member, so the walk cannot be trusted",
            m.name
        );
    }
    let all = ws.in_folder(|_| true);
    let mut broken = Vec::new();
    for (id, m) in &all {
        for (reached, route) in ws.members_reached(id) {
            if reached.folder == Folder::Generator {
                broken.push(format!(
                    "{} reaches {}: {}",
                    m.name,
                    reached.rel,
                    render(ws, id, &route)
                ));
            }
        }
    }
    report("generators", broken);
}

/// `core/native` is the same-ISA layer every CPU's native backend shares, so
/// it names no CPU and no guest: it reaches no member at all, and a CPU
/// crate does reach it (the edge `cpus_reach_only_ir_and_guest` allows).
#[test]
fn native_table_layer_stays_cpu_and_guest_free() {
    let ws = workspace();
    let native = ws.id_of("relift-native");
    let users: Vec<_> = ws
        .in_folder(|f| *f == Folder::Cpus)
        .into_iter()
        .filter(|(id, _)| ws.closure(id).contains_key(native))
        .collect();
    assert!(
        !users.is_empty(),
        "control: no cpus/ member reaches relift-native, so the allowed edge is never exercised"
    );
    let reached: Vec<_> = ws
        .members_reached(native)
        .into_iter()
        .map(|(r, _)| r.rel.clone())
        .collect();
    assert!(
        reached.is_empty(),
        "relift-native reaches no member, found {reached:?}"
    );
}

/// `core/rtables` is lift time only: the crates that write or run emitted
/// code (the C and WebAssembly emitters, the run-time code interpreter, the
/// host target list) reach it by no route, and it reaches only `core/ir`.
#[test]
fn template_tables_stay_out_of_emitted_code() {
    let ws = workspace();
    let tables = ws.id_of("relift-rtables");
    let users: Vec<_> = ws
        .in_folder(|f| *f == Folder::Cpus)
        .into_iter()
        .filter(|(id, _)| ws.closure(id).contains_key(tables))
        .collect();
    assert!(
        !users.is_empty(),
        "control: no cpus/ member reaches relift-rtables, so this rule checks nothing"
    );
    let reached: Vec<_> = ws
        .members_reached(tables)
        .into_iter()
        .map(|(r, _)| r.rel.clone())
        .collect();
    assert_eq!(reached, ["core/ir"], "relift-rtables reaches only core/ir");
    let mut broken = Vec::new();
    for name in ["relift-emit", "relift-emit-wasm", "relift-rtcode"] {
        let id = ws.id_of(name);
        if let Some(route) = ws.closure(id).get(tables) {
            broken.push(format!(
                "{name} reaches relift-rtables: {}",
                render(ws, id, route)
            ));
        }
    }
    report("relift-rtables stays out of emitted code", broken);
}

/// Nothing under `core/` reaches anything under `cpus/`, `guests/` or
/// `testguest/` by any route: the core knows no CPU and no guest.
#[test]
fn core_reaches_no_cpu_and_no_guest() {
    let ws = workspace();
    let needles = ws.in_folder(|f| *f == Folder::Cpus || f.is_guest());
    assert!(
        needles.iter().any(|(_, m)| m.folder == Folder::Cpus)
            && needles
                .iter()
                .any(|(_, m)| matches!(m.folder, Folder::Guest(_)))
            && needles.iter().any(|(_, m)| {
                m.folder == Folder::TestGuest
                    && m.name == format!("relift-{}", relift_testguest::regs().name())
            }),
        "control: cpus/, guests/ and testguest/ must each hold a member, or this rule checks nothing"
    );
    let from_binary = ws.closure(ws.id_of("relift"));
    assert!(
        !ws.linked(ws.id_of("relift"))
            .contains(ws.id_of("relift-testguest")),
        "the synthetic guest belongs only in tests, not the CLI or its build dependencies"
    );
    for (id, m) in needles
        .iter()
        .filter(|(_, m)| !STANDALONE.contains(&m.name.as_str()))
    {
        assert!(
            from_binary.contains_key(*id),
            "control: the walk from relift does not find {}, so it cannot be trusted to find it from core/",
            m.name
        );
    }
    report("core/ reaches no CPU and no guest", core_violations(ws));
}

fn core_violations(ws: &Workspace) -> Vec<String> {
    let mut broken = Vec::new();
    let core = ws.in_folder(|f| *f == Folder::Core);
    assert!(
        core.len() >= 8,
        "control: only {} members under core/",
        core.len()
    );
    for (id, m) in &core {
        for (reached, route) in ws.members_reached(id) {
            if reached.folder == Folder::Cpus || reached.folder.is_guest() {
                broken.push(format!(
                    "{} reaches {}: {}",
                    m.name,
                    reached.rel,
                    render(ws, id, &route)
                ));
            }
        }
    }
    broken
}

#[test]
fn core_cut_detects_an_indirect_build_edge() {
    let mut ws = workspace().clone();
    let ir = ws.id_of("relift-ir").to_owned();
    let guest = ws.id_of("relift-testguest").to_owned();
    assert!(core_violations(&ws).is_empty());
    ws.resolved
        .entry(ir)
        .or_default()
        .push((guest, BTreeSet::from([Kind::Build])));
    let broken = core_violations(&ws);
    assert!(
        broken.iter().any(|error| error
            .ends_with("relift-guest -> (normal) relift-ir -> (build) relift-testguest")),
        "indirect cut not reported: {broken:?}"
    );
}

/// `cpus/` crates reach only `core/ir` and `core/guest` among the members
/// (and `core/rtables`, the lift-time template tables, where they use it, and
/// `core/native`, the same-ISA patch-table layer a CPU's native-execution
/// backend builds on). The MOS 6502 analyzer also uses the CPU-neutral
/// `core/ramcode` recording and version tables. A crate in a folder under `cpus/<cpu>/`
/// (the generator aside) may reach its frontend `cpus/<cpu>`, and the frontend may reach its parts
/// (the x86 frontend dispatches to its generated template crates), but neither may reach
/// another CPU's crates.
#[test]
fn cpus_reach_only_ir_and_guest() {
    let ws = workspace();
    let allowed = ["core/ir", "core/guest"];
    let optional = ["core/rtables", "core/native", "core/cache"];
    let cpus = ws.in_folder(|f| *f == Folder::Cpus);
    assert!(!cpus.is_empty(), "control: no member under cpus/");
    let frontend = |rel: &str| {
        if OWN_FRONTEND.contains(&rel) {
            return rel.to_string();
        }
        rel.split('/').take(2).collect::<Vec<_>>().join("/")
    };
    let parts: Vec<_> = cpus
        .iter()
        .filter(|(_, m)| m.rel != frontend(&m.rel))
        .collect();
    assert!(
        !parts.is_empty(),
        "control: no member in a folder under cpus/<cpu>/, so the frontend exception is never exercised"
    );
    let mut broken = Vec::new();
    for (id, m) in &cpus {
        let own = frontend(&m.rel);
        let part = m.rel != own;
        let reached: Vec<_> = ws.members_reached(id);
        if part {
            let from_frontend = cpus
                .iter()
                .find(|(_, f)| f.rel == own)
                .is_some_and(|(fid, _)| {
                    ws.members_reached(fid).iter().any(|(r, _)| r.rel == m.rel)
                });
            assert!(
                from_frontend || reached.iter().any(|(r, _)| r.rel == own),
                "control: {} and its frontend {own} do not reach each other, so the exception is not needed",
                m.name
            );
        }
        for want in allowed
            .iter()
            .filter(|_| !part && !STANDALONE.contains(&m.name.as_str()))
        {
            assert!(
                reached.iter().any(|(r, _)| r.rel == *want),
                "control: {} does not reach {want}, so the walk from it may be empty",
                m.name
            );
        }
        for (r, route) in reached {
            let mine = r.rel == own || r.rel.starts_with(&format!("{own}/"));
            let mos6502_ramcode = m.rel == "cpus/mos6502/analyze" && r.rel == "core/ramcode";
            if !allowed.contains(&r.rel.as_str())
                && !optional.contains(&r.rel.as_str())
                && !mine
                && !mos6502_ramcode
            {
                broken.push(format!(
                    "{} reaches {}: {}",
                    m.name,
                    r.rel,
                    render(ws, id, &route)
                ));
            }
        }
    }
    report(
        "cpus/ reach only core/ir, core/guest and their own CPU's crates",
        broken,
    );
}

/// No guest reaches another guest by any route except listed shared guest
/// implementations. Each `guests/<name>/` is one guest.
#[test]
fn no_guest_reaches_another_guest() {
    let ws = workspace();
    let guests = ws.in_folder(Folder::is_guest);
    let distinct: BTreeSet<&Folder> = guests.iter().map(|(_, m)| &m.folder).collect();
    assert!(
        distinct.len() >= 2,
        "control: {} guest(s), so no pair can be checked",
        distinct.len()
    );
    let switch = ws.members_reached(ws.id_of("relift-switch"));
    assert!(
        switch
            .iter()
            .any(|(m, _)| m.name == "relift-switch-formats"),
        "control: relift-switch does not reach its own formats crate, so the walk sees no guest member"
    );
    let mut broken = Vec::new();
    for (id, m) in &guests {
        for (reached, route) in ws.members_reached(id) {
            let ios_on_macos =
                m.rel.starts_with("guests/ios/") && reached.rel.starts_with("guests/macos/");
            let segacd_on_genesis =
                matches!(m.name.as_str(), "relift-segacd" | "relift-segacd-stage")
                    && matches!(
                        reached.name.as_str(),
                        "relift-genesis" | "relift-genesis-analyze" | "relift-genesis-formats"
                    )
                    && route.iter().any(|(kind, hop)| {
                        *kind == Kind::Normal && hop == ws.id_of("relift-genesis")
                    });
            if reached.folder.is_guest()
                && reached.folder != m.folder
                && !ios_on_macos
                && !segacd_on_genesis
            {
                broken.push(format!(
                    "{} reaches {}: {}",
                    m.name,
                    reached.rel,
                    render(ws, id, &route)
                ));
            }
        }
    }
    report("no guest reaches another guest", broken);
}

/// Nothing in this workspace reaches `check/`, which links a GPL-2
/// reference emulator and must stay its own workspace.
#[test]
fn nothing_reaches_check() {
    let ws = workspace();
    let check = ws.root.join("check");
    let check_meta = metadata(&check, &["--no-deps"]);
    let check_pkgs: Vec<String> = check_meta["packages"]
        .as_array()
        .expect("check/ metadata carries packages")
        .iter()
        .map(|p| p["name"].as_str().expect("a name").to_string())
        .collect();
    assert_eq!(
        check_pkgs,
        ["relift-check"],
        "control: check/ must be its own workspace holding relift-check"
    );
    assert!(
        relative(
            &ws.root,
            Path::new(
                check_meta["workspace_root"]
                    .as_str()
                    .expect("a workspace root")
            )
        )
        .is_some_and(|r| r == "check"),
        "check/ is not its own workspace root"
    );
    assert!(
        ws.exclude.iter().any(|e| e == "check"),
        "the root manifest no longer excludes check/: {:?}",
        ws.exclude
    );
    let mut broken = Vec::new();
    for (id, (name, dir)) in &ws.packages {
        if name == "relift-check" || dir.starts_with(&check) {
            broken.push(format!(
                "{name} ({id}) is in this workspace's graph from {}",
                dir.display()
            ));
        }
    }
    assert!(
        ws.packages.len() > ws.members.len(),
        "control: the graph lists only members, so registry packages were not read"
    );
    report("nothing reaches check/", broken);
}

/// The separate tool that converts encrypted dumps. relift has no dependency
/// on it in either direction, so none of its crates may be in the graph.
const SEPARATE_TOOL_CRATES: &[&str] = &["switch-formats", "switch-io", "switch-tools"];

/// The decrypted-only policy, in the graph: no crate of the separate
/// conversion tool is a dependency of any kind, by name or by manifest
/// folder. Crypto crates are not banned: a crate such as `aes` may enter
/// where its charter row states why (guest crypto instructions, SDK
/// `nn::crypto` replacements, save data hashing). The source rules are in
/// `decrypted_only.rs`; the refusal rules are in the import tests. Control:
/// the RustCrypto hash crates the formats use (`sha2` and its `digest`) are
/// found, and so is a member whose name ends the same way as a banned one
/// (`relift-switch-formats`), so the list matches whole names only.
#[test]
fn no_crate_of_the_separate_tool_is_in_the_graph() {
    let ws = workspace();
    let names: BTreeSet<&str> = ws.packages.values().map(|(n, _)| n.as_str()).collect();
    for control in ["sha2", "digest", "relift-switch-formats"] {
        assert!(
            names.contains(control),
            "control: {control} is not in the graph, so the reader may not see its packages"
        );
    }
    let mut broken = Vec::new();
    for (id, (name, dir)) in &ws.packages {
        if SEPARATE_TOOL_CRATES.contains(&name.as_str()) {
            broken.push(format!("{name} ({id}) is in the graph"));
        }
        if dir
            .components()
            .any(|c| c.as_os_str().to_string_lossy() == "switch-tools")
        {
            broken.push(format!("{name} ({id}) lives in {}", dir.display()));
        }
    }
    for member in ws.members.values() {
        for (kind, dep) in &member.declared {
            if SEPARATE_TOOL_CRATES.contains(&dep.as_str()) {
                broken.push(format!("{} declares {dep} ({})", member.name, kind.label()));
            }
        }
    }
    report("no crate of the separate tool in the graph", broken);
}

/// The reader reads this tree and the walk recurses: the controls every
/// zero above rests on.
#[test]
fn the_reader_reads_this_workspace() {
    let ws = workspace();
    assert!(
        ws.members.len() >= 16,
        "control: cargo metadata listed {} members, too few to be this workspace",
        ws.members.len()
    );
    let switch = ws.id_of("relift-switch");
    let cache = ws.id_of("relift-cache");
    let route = ws
        .closure(switch)
        .remove(cache)
        .expect("control: relift-switch reaches relift-cache through relift-switch-formats");
    assert!(
        route.len() > 1,
        "control: the walk reached relift-cache from relift-switch in one hop, so it reads declared edges, not the closure: {}",
        render(ws, switch, &route)
    );
    assert!(
        !ws.member("relift-switch")
            .declared
            .iter()
            .any(|(_, n)| n == "relift-cache"),
        "control: relift-switch now declares relift-cache directly; point this control at another indirect edge"
    );
    let ir = ws.id_of("relift-ir");
    assert!(
        ws.members_reached(ws.id_of("relift-analyze"))
            .iter()
            .any(|(m, _)| m.name == "relift-ir")
            && ws.closure(ir).keys().all(|k| !ws.members.contains_key(k)),
        "control: relift-analyze must reach relift-ir, and relift-ir must reach no member"
    );
}

/// The packages only a test may link: a WebAssembly runtime is how
/// `relift-emit-wasm` checks its modules, never part of a shipped build.
/// The code generator is the one exception ([`JIT_ONLY`]).
const TEST_ONLY: &[&str] = &[
    "relift-emit-check",
    "wasmtime",
    "cranelift-codegen",
    "cranelift-frontend",
];

/// The test-only packages one member may link into a build: Cranelift is the
/// in-process code generator of `relift-rtjit` (2026-12-05: shipped for
/// the JIT tier, never on iOS; [`no_ios_build_links_the_code_generator`]).
const JIT_ONLY: (&str, &[&str]) = ("relift-rtjit", &["cranelift-codegen", "cranelift-frontend"]);

/// No member links a [`TEST_ONLY`] package through normal or build edges.
/// Control: `relift-emit-wasm`'s tests do reach `wasmtime`, and its own
/// build does reach `wasm-encoder`, so the walk sees both kinds of edge.
#[test]
fn test_only_packages_stay_out_of_every_build() {
    let ws = workspace();
    let name = |id: &String| ws.packages[id].0.clone();
    let wasm = ws.id_of("relift-emit-wasm");
    let tests: BTreeSet<String> = ws.closure(wasm).keys().map(name).collect();
    assert!(
        TEST_ONLY.iter().all(|t| tests.contains(*t)),
        "control: relift-emit-wasm's tests no longer reach {TEST_ONLY:?}; point this control elsewhere"
    );
    assert!(
        ws.linked(wasm)
            .iter()
            .map(name)
            .any(|n| n == "wasm-encoder"),
        "control: relift-emit-wasm's build does not reach wasm-encoder"
    );
    let mut broken = Vec::new();
    for (id, m) in &ws.members {
        for dep in ws.linked(id) {
            let n = name(&dep);
            let allowed = m.name == JIT_ONLY.0 && JIT_ONLY.1.contains(&n.as_str());
            if TEST_ONLY.contains(&n.as_str()) && !allowed {
                broken.push(format!("{} links {n}", m.name));
            }
        }
    }
    report("test-only packages", broken);
}

/// The iOS targets: an App Store app may not generate code at run time.
const IOS_TARGETS: &[&str] = &[
    "aarch64-apple-ios",
    "aarch64-apple-ios-sim",
    "x86_64-apple-ios",
];

/// Every package each member links into a build for `target`, by member
/// name: the resolve as `cargo metadata --filter-platform` gives it.
fn linked_for(target: &str) -> BTreeMap<String, BTreeSet<String>> {
    let meta = metadata(Path::new(ROOT), &["--filter-platform", target]);
    let names: BTreeMap<String, String> = meta["packages"]
        .as_array()
        .expect("metadata carries packages")
        .iter()
        .map(|p| {
            (
                p["id"].as_str().expect("a package has an id").to_string(),
                p["name"]
                    .as_str()
                    .expect("a package has a name")
                    .to_string(),
            )
        })
        .collect();
    let mut edges: BTreeMap<String, Vec<String>> = BTreeMap::new();
    for n in meta["resolve"]["nodes"]
        .as_array()
        .expect("metadata carries a resolve")
    {
        let id = n["id"].as_str().expect("a node has an id").to_string();
        let deps = n["deps"]
            .as_array()
            .expect("a node carries deps")
            .iter()
            .filter(|d| {
                d["dep_kinds"]
                    .as_array()
                    .expect("a dep carries dep_kinds")
                    .iter()
                    .any(|k| Kind::parse(&k["kind"]) != Kind::Dev)
            })
            .map(|d| d["pkg"].as_str().expect("a dep has a pkg id").to_string())
            .collect();
        edges.insert(id, deps);
    }
    let mut out = BTreeMap::new();
    for m in meta["workspace_members"]
        .as_array()
        .expect("metadata carries workspace_members")
    {
        let id = m.as_str().expect("a member id is a string").to_string();
        let mut seen = BTreeSet::new();
        let mut queue = VecDeque::from([id.clone()]);
        while let Some(node) = queue.pop_front() {
            for dep in edges.get(&node).into_iter().flatten() {
                if seen.insert(dep.clone()) {
                    queue.push_back(dep.clone());
                }
            }
        }
        out.insert(
            names[&id].clone(),
            seen.iter().map(|d| names[d].clone()).collect(),
        );
    }
    out
}

/// No member links the code generator into an iOS build. Control: the same
/// walk for Android, a host the JIT tier ships on, finds `relift-rtjit`
/// linking it.
#[test]
fn no_ios_build_links_the_code_generator() {
    let android = linked_for("aarch64-linux-android");
    assert!(
        JIT_ONLY.1.iter().all(|p| android[JIT_ONLY.0].contains(*p)),
        "control: {} no longer links {:?} on Android; point this control elsewhere",
        JIT_ONLY.0,
        JIT_ONLY.1
    );
    let mut broken = Vec::new();
    for target in IOS_TARGETS {
        for (member, linked) in linked_for(target) {
            for p in JIT_ONLY.1 {
                if linked.contains(*p) {
                    broken.push(format!("{member} links {p} for {target}"));
                }
            }
        }
    }
    report("the code generator on iOS", broken);
}

/// Guest folders whose names are also ordinary words in the command: host
/// targets it packages for, `flash` (flash memory: save chips, a
/// debugging setting) and `java` (the language of the Android launcher's
/// sources). For them only crate names (`relift_<name>`, `relift_<name>_*`)
/// are needles.
const HOST_WORDS: &[&str] = &[
    "android", "flash", "ios", "java", "linux", "macos", "wasm", "windows",
];

/// The guest words each file under `relift/src` spells today, path
/// included. A ceiling equals its count; moving a guest's stage out lowers
/// it in the same change, and a file absent here spells none.
/// A second, written exception: `library.rs` stands at 14, one above its
/// 13, since it reaches the Linux stage's discovery display
/// (`relift_linux_stage::discover_elf`) that left the Linux lifting crate;
/// moving the Linux library build into a stage takes it back to 13.
/// One exception: `guests.rs` may rise by exactly 1 when a host-word
/// guest's stage moves out (wasm, windows, macos, linux), and only while
/// the total falls in the same change. Its old table entry spelled no
/// `relift_<host>` crate name, so it was undercounted, and its
/// registration `Guest::stage(&relift_<host>_stage::STAGE)` spells one.
const GUEST_WORD_CEILINGS: &[(&str, usize)] = &[
    ("a64/fpcr.rs", 1),
    ("a64/fpflags.rs", 1),
    ("android.rs", 23),
    ("android/java/DataActivity.java", 2),
    ("android/java/DataPages.java", 4),
    ("android/java/DataService.java", 1),
    ("android/java/Drivers.java", 1),
    ("android/java/GameData.java", 2),
    ("android/java/SettingsFile.java", 9),
    ("android/java/Ui.java", 3),
    ("android/test/GameDataTest.java", 2),
    ("appimage.rs", 35),
    ("apple/portable.rs", 2),
    ("build.rs", 105),
    ("build/web.rs", 1),
    ("cartridge.rs", 2),
    ("cli.rs", 16),
    ("coverage.rs", 1),
    ("cpu.rs", 1),
    ("dev.rs", 2),
    ("display_version.rs", 3),
    ("game_settings.rs", 81),
    ("game_settings/schema_tests.rs", 32),
    ("gamedata.rs", 7),
    ("guest_settings.rs", 13),
    ("guests.rs", 33),
    ("handheld_patch.rs", 6),
    ("hints.rs", 1),
    ("hot.rs", 3),
    ("icon.rs", 3),
    ("identity.rs", 3),
    ("import.rs", 15),
    ("import/snapshot.rs", 5),
    ("info.rs", 27),
    ("ios.rs", 9),
    ("kind.rs", 10),
    ("layers.rs", 11),
    ("lib.rs", 1),
    ("library.rs", 14),
    ("library/generate.rs", 8),
    ("library/process.rs", 1),
    ("macapp.rs", 10),
    ("main.rs", 7),
    ("menu_theme.rs", 3),
    ("mods/alts.rs", 26),
    ("mods/bundled.rs", 8),
    ("mods/cache.rs", 7),
    ("mods/check.rs", 46),
    ("mods/cpus.rs", 2),
    ("mods/guest.rs", 4),
    ("mods/mod.rs", 2),
    ("mods/preview.rs", 6),
    ("mods/stage.rs", 4),
    ("mods/user.rs", 3),
    ("pgo.rs", 3),
    ("projectfile.rs", 21),
    ("prompts.rs", 6),
    ("push.rs", 15),
    ("report.rs", 43),
    ("resources.rs", 11),
    ("runtime_include_tests.rs", 23),
    ("runtime_link.rs", 15),
    ("runtime_pack.rs", 1),
    ("settings.rs", 2),
    ("switch/build.rs", 9),
    ("switch/closed.rs", 13),
    ("switch/diff.rs", 4),
    ("switch/diff_ir.rs", 1),
    ("switch/fonts.rs", 28),
    ("switch/mod.rs", 3),
    ("switch/nacp.rs", 5),
    ("switch/native.rs", 12),
    ("switch/nvndriver.rs", 20),
    ("switch/prompts.rs", 13),
    ("switch/shaders.rs", 48),
    ("toolkit.rs", 1),
    ("wasm_c.rs", 1),
    ("wasm_command.rs", 5),
    ("web_serve.rs", 2),
    ("windows.rs", 10),
    ("xlate.rs", 2),
];

fn guest_needles() -> (BTreeSet<String>, BTreeSet<String>) {
    let mut words = BTreeSet::new();
    let mut crates = BTreeSet::new();
    for e in std::fs::read_dir(Path::new(ROOT).join("guests")).expect("guests/ is readable") {
        let e = e.expect("a guests/ entry");
        if !e.path().is_dir() {
            continue;
        }
        let name = e.file_name().to_string_lossy().to_ascii_lowercase();
        if HOST_WORDS.contains(&name.as_str()) {
            crates.insert(name);
        } else {
            words.insert(name);
        }
    }
    (words, crates)
}

fn guest_words(text: &str, words: &BTreeSet<String>, crates: &BTreeSet<String>) -> usize {
    let tokens: Vec<String> = text
        .split(|c: char| !c.is_ascii_alphanumeric())
        .filter(|t| !t.is_empty())
        .map(str::to_ascii_lowercase)
        .collect();
    let mut n = tokens.iter().filter(|t| words.contains(t.as_str())).count();
    n += tokens
        .windows(2)
        .filter(|w| w[0] == "relift" && crates.contains(w[1].as_str()))
        .count();
    n
}

fn files_below(dir: &Path, out: &mut Vec<PathBuf>) {
    for e in std::fs::read_dir(dir).expect("a readable folder") {
        let p = e.expect("a folder entry").path();
        if p.is_dir() {
            files_below(&p, out);
        } else {
            out.push(p);
        }
    }
}

/// `relift/src` names no guest: the command reaches a guest through its
/// stage (`guests/<guest>/stage`) and the guest table, never by a module of
/// its own. Counted per file by [`GUEST_WORD_CEILINGS`]; controls: a planted
/// stage name and file name are found, a clean one is not.
#[test]
fn relift_src_names_no_guest() {
    let (words, crates) = guest_needles();
    assert!(
        words.contains("ngp") && crates.contains("linux"),
        "control: the guest folders were not read"
    );
    assert_eq!(
        guest_words(
            "src/ngp.rs use relift_ngp_stage::STAGE; relift_linux::x",
            &words,
            &crates
        ),
        3,
        "control: planted guest words are not found"
    );
    assert_eq!(
        guest_words("use relift_stage::Toolkit; linux_host()", &words, &crates),
        0,
        "control: a clean line is counted"
    );
    assert!(
        crates.contains("flash") && !words.contains("flash"),
        "control: flash is not a crate-only needle"
    );
    assert_eq!(
        guest_words(
            "(b\"FLASH1M_V\", \"Flash 128K\"); present.flash; use relift_flash_formats::parse;",
            &words,
            &crates
        ),
        1,
        "control: a plain flash word counts, or the relift_flash crate does not"
    );
    let src = Path::new(ROOT).join("relift/src");
    let mut files = Vec::new();
    files_below(&src, &mut files);
    assert!(
        files.len() >= 90,
        "control: only {} files read",
        files.len()
    );
    let mut found: BTreeMap<String, usize> = BTreeMap::new();
    for f in &files {
        let rel = f
            .strip_prefix(&src)
            .expect("below relift/src")
            .to_string_lossy()
            .replace('\\', "/");
        let text = std::fs::read(f).map(|b| String::from_utf8_lossy(&b).into_owned());
        let n = guest_words(&rel, &words, &crates)
            + text.map_or(0, |t| guest_words(&t, &words, &crates));
        if n > 0 {
            found.insert(rel, n);
        }
    }
    let ceilings: BTreeMap<String, usize> = GUEST_WORD_CEILINGS
        .iter()
        .map(|(f, n)| ((*f).to_string(), *n))
        .collect();
    if found != ceilings {
        let table: String = found
            .keys()
            .chain(ceilings.keys())
            .collect::<BTreeSet<_>>()
            .into_iter()
            .filter_map(|file| {
                let expected = ceilings.get(file).copied().unwrap_or(0);
                let actual = found.get(file).copied().unwrap_or(0);
                (expected != actual)
                    .then(|| format!("    {file}: expected {expected}, measured {actual}\n"))
            })
            .collect();
        panic!("relift/src guest words differ from GUEST_WORD_CEILINGS:\n{table}");
    }
}
