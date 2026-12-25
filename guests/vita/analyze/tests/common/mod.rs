//! Synthetic Vita modules assembled at test time with devkitARM
//! (`arm-none-eabi-as` and `ld` for ARMv7-A with NEON), wrapped with
//! [`relift_vita_analyze::synth`].

use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

use relift_vita_analyze::synth::{ImportLib, Reloc, Spec};

/// The devkitARM `bin` directory: `$DEVKITARM/bin`, else
/// `/opt/devkitpro/devkitARM/bin`; `None` when its assembler is missing.
pub fn toolchain() -> Option<PathBuf> {
    let root = std::env::var_os("DEVKITARM")
        .map_or_else(|| PathBuf::from("/opt/devkitpro/devkitARM"), PathBuf::from);
    let bin = root.join("bin");
    bin.join("arm-none-eabi-as").exists().then_some(bin)
}

/// A built fixture: the module file and its symbols (bit 0 set on Thumb
/// functions).
pub struct Built {
    /// The ELF.
    pub elf: Vec<u8>,
    /// Symbol addresses by name.
    pub syms: BTreeMap<String, u32>,
}

impl Built {
    /// The address of `name`, bit 0 as the symbol table has it.
    pub fn sym(&self, name: &str) -> u32 {
        *self
            .syms
            .get(name)
            .unwrap_or_else(|| panic!("no symbol {name}"))
    }
}

fn run(bin: &Path, tool: &str, args: &[&str]) -> String {
    let out = relift_proc::command(bin.join(format!("arm-none-eabi-{tool}")))
        .args(args)
        .output()
        .unwrap_or_else(|e| panic!("runs {tool}: {e}"));
    assert!(
        out.status.success(),
        "{tool} {args:?}: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    String::from_utf8_lossy(&out.stdout).into_owned()
}

const LINK: &str = "SECTIONS\n{\n  . = 0x81000000;\n  .text : { *(.text) }\n  .data ALIGN(0x1000) : { *(.data) }\n}\n";

/// The module an import library entry names: library name, NID and its
/// functions as NID and stub symbol.
pub type Import<'a> = (&'a str, u32, &'a [(u32, &'a str)]);

/// Assembles `src` as `name`, links it with code at `0x81000000` and data
/// at the next page, and builds the module: `module_start` and
/// `module_stop` from the symbols of those names, `exports` as NID and
/// symbol, `imports` naming stubs by symbol, and a relocation for every
/// absolute word and `MOVW`/`MOVT` pair the linker resolved.
pub fn build(
    bin: &Path,
    name: &str,
    src: &str,
    exports: &[(u32, &str)],
    imports: &[Import<'_>],
) -> Built {
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(format!("vita-{name}"));
    std::fs::create_dir_all(&dir).expect("makes the dir");
    let p = |f: &str| dir.join(f).display().to_string();
    relift_cache::write_if_changed(&dir.join("m.s"), src.as_bytes()).expect("writes");
    relift_cache::write_if_changed(&dir.join("link.ld"), LINK.as_bytes()).expect("writes");
    run(
        bin,
        "as",
        &["-march=armv7-a", "-mfpu=neon", &p("m.s"), "-o", &p("m.o")],
    );
    run(
        bin,
        "ld",
        &[
            "-T",
            &p("link.ld"),
            "--emit-relocs",
            &p("m.o"),
            "-o",
            &p("m.elf"),
        ],
    );
    for (sec, file) in [(".text", "text.bin"), (".data", "data.bin")] {
        run(
            bin,
            "objcopy",
            &["-O", "binary", "-j", sec, &p("m.elf"), &p(file)],
        );
    }
    let text = std::fs::read(dir.join("text.bin")).expect("reads the text");
    let data = std::fs::read(dir.join("data.bin")).unwrap_or_default();
    let mut syms = BTreeMap::new();
    for line in run(bin, "readelf", &["-sW", &p("m.elf")]).lines() {
        let f: Vec<&str> = line.split_whitespace().collect();
        if f.len() == 8
            && matches!(f[3], "FUNC" | "NOTYPE" | "OBJECT")
            && let Ok(v) = u32::from_str_radix(f[1], 16)
            && !f[7].starts_with('$')
        {
            syms.insert(f[7].to_owned(), v);
        }
    }
    let data_base = relift_vita_analyze::synth::data_base(text.len());
    let word = |a: u32| -> u32 {
        let (bytes, off) = if a >= data_base {
            (&data, a - data_base)
        } else {
            (&text, a - relift_vita_analyze::BASE)
        };
        let o = off as usize;
        u32::from_le_bytes([bytes[o], bytes[o + 1], bytes[o + 2], bytes[o + 3]])
    };
    let mut relocs = Vec::new();
    for line in run(bin, "readelf", &["-rW", &p("m.elf")]).lines() {
        let f: Vec<&str> = line.split_whitespace().collect();
        if f.len() < 4 {
            continue;
        }
        let (Ok(at), Ok(info)) = (u32::from_str_radix(f[0], 16), u32::from_str_radix(f[1], 16))
        else {
            continue;
        };
        let code = (info & 0xFF) as u8;
        let target = match code {
            2 => word(at),
            43 | 44 | 47 | 48 => u32::from_str_radix(f[3], 16).expect("symbol value"),
            _ => continue,
        };
        relocs.push(Reloc { at, code, target });
    }
    let spec = Spec {
        name: name.to_owned(),
        module_start: syms.get("module_start").copied(),
        module_stop: syms.get("module_stop").copied(),
        exports: exports
            .iter()
            .map(|(n, s)| (*n, *syms.get(*s).expect("export symbol")))
            .collect(),
        imports: imports
            .iter()
            .map(|(lib, nid, funcs)| ImportLib {
                name: (*lib).to_owned(),
                nid: *nid,
                funcs: funcs
                    .iter()
                    .map(|(n, s)| (*n, *syms.get(*s).expect("stub symbol")))
                    .collect(),
            })
            .collect(),
        relocs,
        text,
        data,
    };
    Built {
        elf: spec.build(),
        syms,
    }
}

/// The Thumb-2 fixture: IT blocks, `TBB` and `TBH` tables, `MOVW`/`MOVT`
/// of a data table holding a Thumb function pointer, a literal pool word
/// naming ARM code, NEON, interworking both ways, and calls through two
/// import stubs.
pub const THUMB: &str = include_str!("thumb.s");

/// The ARM fixture: an ARM-state module with a bounded `LDR PC` jump table,
/// `MOVW`/`MOVT` of an ARM function address, VFP and a stub call.
pub const ARM: &str = include_str!("arm.s");
