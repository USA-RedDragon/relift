//! The Watara Supervision stage: `relift import` of a cartridge image,
//! `relift build` of a native program from it, and `relift run`.
//!
//! An image has no header (`relift-supervision-formats`): whole 16 KiB banks
//! or a smaller power of two. The import copies it into the project's import
//! directory and writes `relift.toml` with `guest = "supervision"`. The
//! console has no BIOS. The build discovers the cartridge's code as banked
//! space (`relift-supervision-analyze`), lifts it per bank
//! (`relift-supervision`) on the 65SC02 and links it with the runtime's core,
//! 6502 and Supervision layers. Discovery misses are written to
//! `unresolved.txt`; the program stops with a report if it reaches one,
//! never interprets.

use std::path::{Path, PathBuf};

use relift_progress::{Line, Paint, duration, noun};
use relift_stage::{
    Bank, BankLayout, BoxError, Built, Hint, Layers, Package, RootModule, Stage, Toolkit, Ui,
    WasiHost, WasiRuntime,
};
use relift_supervision::program;
use relift_supervision_analyze::{self as analysis, Config, Image, Loc, MAX_BANKS};
use relift_supervision_formats::{BANK, Cartridge};

/// The stage of the guest table.
pub const STAGE: Stage = Stage {
    key: "supervision",
    label: "Supervision",
    input: "a cartridge image",
    dev_build: true,
    package: Package::Always,
    sysroot: false,
    commands: false,
    companion: false,
    is_input: is_rom,
    import: |tk, p, _, ui| import(tk, p, ui),
    build: |tk, mods, release, ui| {
        if !mods.is_empty() {
            return Err("mods are not supported for Supervision cartridges yet".into());
        }
        build(tk, release, ui)
    },
    run: |tk, args, ui| run(tk, args, ui),
    check_original: Some(|tk| check_original(tk)),
    wasi: Some(&WASI_RUNTIME),
    wasi_command: false,
    root_module: Some(ROM),
    rom_patches: None,
    runtime_settings: Some(relift_stage::monochrome_settings),
    learned_file: None,
    rom_len: None,
    system_data: None,
    program_check: None,
    mod_includes: None,
};

/// The image's file name in the import directory.
const ROM_FILE: &str = "rom.bin";

const ROM: RootModule = RootModule {
    module: "rom",
    outside: "is not in cartridge ROM; no hint added.",
    banks: Some(BankLayout {
        file: ROM_FILE,
        base: analysis::WINDOW as u64,
        fixed: analysis::FIXED as u64,
        size: analysis::BANK as u64,
        limit: analysis::MAX_BANKS as u32,
        accepts: |rom| Cartridge::parse(rom).is_ok(),
    }),
};

/// The runtime directories the program compiles, below the runtime root.
const LAYERS: [&str; 4] = [
    "core",
    "cpus/mos6502",
    "guests/supervision",
    "guests/supervision/run",
];

const SV_LAYERS: Layers = Layers {
    dirs: &LAYERS,
    lifted_inc: &["core/include", "cpus/mos6502/include"],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/mos6502/include",
        "cpus/mos6502",
        "guests/supervision",
        "guests/supervision/run",
    ],
    lifted_opt: "-O1",
    cache: "supervision-runtime",
    ..Layers::BASE
};

const WASI_RUNTIME: WasiRuntime<'static> = WasiRuntime {
    include: &[
        "core/include",
        "core",
        "cpus/mos6502/include",
        "cpus/mos6502",
        "guests/supervision",
        "guests/supervision/run",
        "host/wasm",
    ],
    sources: &[
        "core/desc.c",
        "core/dispatch.c",
        "core/ramcode.c",
        "core/crash.c",
        "core/sched.c",
        "core/sync.c",
        "core/finish.c",
        "core/input_record.c",
        "core/thread.c",
        "cpus/mos6502/mos6502.c",
        "guests/supervision/run/svmain.c",
    ],
    list: "",
    globs: &["guests/supervision/*.c"],
    external_includes: &[],
};

/// Automatic input recognition and explicit import validation for the guest table.
pub const CARTRIDGE_IMPORT: (&Stage, relift_stage::InputCheck) = (&STAGE, check_image);

/// Whether `path` is a `.sv` file whose size the format takes.
#[must_use]
pub fn is_rom(path: &Path) -> bool {
    std::fs::metadata(path).is_ok_and(|m| m.is_file() && Cartridge::matches(path, m.len()))
}

fn check_image(path: &Path) -> Result<(), BoxError> {
    let metadata = std::fs::metadata(path)?;
    if !metadata.is_file() {
        return Err(format!("{}: expected a cartridge file", path.display()).into());
    }
    Cartridge::check_size(metadata.len()).map_err(|e| format!("{}: {e}", path.display()).into())
}

fn runnable_cartridge(rom: &[u8]) -> Result<Cartridge, String> {
    let cart = Cartridge::parse(rom).map_err(|e| e.to_string())?;
    if cart.banks > MAX_BANKS {
        return Err(format!(
            "relift can't run Supervision cartridges over {} KiB yet (this image is {} KiB).",
            MAX_BANKS * BANK / 1024,
            cart.len / 1024
        ));
    }
    Ok(cart)
}

fn quote(s: &str) -> String {
    toml::Value::String(s.into()).to_string()
}

/// `relift import` of the image at `path` into the project in the working
/// directory.
///
/// # Errors
///
/// The image cannot be read or has no Supervision size, or the import
/// directory or `relift.toml` cannot be written.
pub fn import(tk: &mut dyn Toolkit, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    let rom = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let cart = runnable_cartridge(&rom).map_err(|e| format!("{}: {e}", path.display()))?;
    let out = tk.import_dir(Path::new("."))?;
    std::fs::create_dir_all(&out)?;
    relift_cache::write_if_changed(&out.join(ROM_FILE), &rom)?;
    let source = relift_stage::canonical(path)?;
    let sha = relift_stage::hex(&relift_stage::sha256(&rom));
    let title = path
        .file_stem()
        .and_then(|s| s.to_str())
        .unwrap_or("game")
        .to_string();
    let text = format!(
        "# The project file, written by relift import.\n\n[game]\nguest = \"supervision\"\ntitle = {}\nimport_dir = {}\nrom = {}\nrom_sha256 = \"{sha}\"\n",
        quote(&title),
        quote(&out.display().to_string()),
        quote(&source.display().to_string()),
    );
    let wrote = tk.write_stub(Path::new("relift.toml"), &text)?;
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " {title} ({} bytes, {} banks), into {}{}, {}",
        rom.len(),
        cart.banks,
        out.display(),
        if wrote { "; wrote relift.toml" } else { "" },
        duration(ui.elapsed())
    )));
    Ok(())
}

struct Project {
    rom: Vec<u8>,
    banks: usize,
    title: String,
}

fn check_original(tk: &mut dyn Toolkit) -> Result<(), BoxError> {
    project(tk).map(drop)
}

fn project(tk: &dyn Toolkit) -> Result<Project, BoxError> {
    let t = tk.manifest()?;
    let g = t.get("game").ok_or("relift.toml has no [game]")?;
    let input = tk.cartridge(g, ROM_FILE, None)?;
    tk.verify(&input, &input.bytes)?;
    let rom = input.bytes;
    let cart = runnable_cartridge(&rom).map_err(|e| format!("game.rom: {e}"))?;
    Ok(Project {
        rom,
        banks: cart.banks,
        title: g
            .get("title")
            .and_then(|v| v.as_str())
            .unwrap_or_default()
            .to_string(),
    })
}

fn discover(
    rom: &[u8],
    hints: &[Hint],
    mut note: impl FnMut(String),
) -> Result<analysis::Report, BoxError> {
    let img = Image::new(rom);
    let cfg = Config::default();
    let mut report = analysis::analyze(&img, &[], cfg);
    let mut extra = Vec::new();
    for hint in hints {
        let (addr, bank) = ROM.banked_root(hint, rom.len() as u64)?;
        let loc = Loc {
            addr: u16::try_from(addr)?,
            src: match bank {
                Bank::Selected(n) => n,
                Bank::Fixed => analysis::FIXED_SOURCE,
            },
        };
        if report.code.contains_key(&loc) {
            note(format!("Hint {} is already lifted.", hint.text()));
        } else {
            extra.push(loc);
        }
    }
    analysis::add_roots(&img, &mut report, &extra, cfg);
    for loc in extra {
        if !report.code.contains_key(&loc) {
            return Err(format!(
                "Cannot lift the instruction at 0x{:04x} in ROM bank {}.",
                loc.addr,
                if loc.src == analysis::FIXED_SOURCE {
                    "fixed".into()
                } else {
                    loc.src.to_string()
                }
            )
            .into());
        }
    }
    Ok(report)
}

/// `relift build` of the project in the working directory, for this host
/// or the toolkit's cross target; a `release` build for this host takes
/// the release compiler.
///
/// # Errors
///
/// No import, a target whose tools are missing, or a failed compile or
/// link.
pub fn build(tk: &mut dyn Toolkit, release: bool, ui: &mut Ui) -> Result<Built, BoxError> {
    let p = project(tk)?;
    let (name, host_out) = tk.project_out()?;
    let target = if tk.wasi() {
        Some("wasm32-wasip1")
    } else {
        tk.prepare_cross(&name, 0)?;
        tk.cross_name()
    };
    let out = target.map_or_else(|| host_out.clone(), |c| host_out.with_file_name(c));
    let cdir = out.join("c");
    std::fs::create_dir_all(&cdir)?;
    ui.title(&format!(
        "relift build: {name} ({}, {} bytes, {} banks, {})",
        p.title,
        p.rom.len(),
        p.banks,
        target.map_or_else(
            || format!("{}-{}", std::env::consts::OS, std::env::consts::ARCH),
            str::to_string
        )
    ));
    let row = ui.row("code");
    ui.begin(row, "lift");
    let report = discover(&p.rom, &tk.code_hints()?, |note| {
        ui.note(&Line::new().text(note))
    })?;
    let lifted = program::lift(&report.code, &report.switches, relift_stage::sha256(&p.rom));
    let mut files = Vec::new();
    for u in std::iter::once(&lifted.entries).chain(&lifted.code) {
        let udir = cdir.join(&u.dir);
        std::fs::create_dir_all(&udir)?;
        for f in &u.output.files {
            let path = udir.join(&f.name);
            relift_cache::write_if_changed(&path, f.text.as_bytes())?;
            if f.name.ends_with(".c") {
                files.push(path);
            }
        }
        relift_cache::write_if_changed(
            &udir.join(relift_emit::PRELUDE_NAME),
            relift_emit::PRELUDE.as_bytes(),
        )?;
    }
    let mut list = String::new();
    for u in &lifted.unlifted {
        list.push_str(&format!(
            "{:02x}:{:04x}  {}\n",
            u.at.src, u.at.addr, u.failure.message
        ));
    }
    relift_cache::write_if_changed(&out.join("unlifted.txt"), list.as_bytes())?;
    let mut misses = String::new();
    if report.truncated {
        misses.push_str("discovery stopped at its step budget\n");
    }
    for (a, kinds) in &report.unresolved {
        misses.push_str(&format!("{:02x}:{:04x}  {kinds:?}\n", a.src, a.addr));
    }
    relift_cache::write_if_changed(&out.join("unresolved.txt"), misses.as_bytes())?;
    ui.done(
        row,
        Line::new().text(format!(
            "{}, {} banks, {} targets in every bank, {} not lifted, {} unresolved{}",
            noun(report.code.len() as u64, "instruction"),
            report.banks.len(),
            report.all_banks.len(),
            lifted.unlifted.len(),
            report.unresolved.len(),
            if report.ambient_returns {
                ", scoped return budget reached; retried with ambient returns"
            } else {
                ""
            }
        )),
    );
    let desc = program::Program {
        title: &p.title,
        entry: tk.entry(),
    };
    relift_cache::write_if_changed(&cdir.join("rom.bin"), &p.rom)?;
    let mut prog = Vec::new();
    for (n, text) in [
        ("rom.c", program::rom_c(&p.rom)),
        ("program.c", program::program_c(&desc, &lifted)),
    ] {
        let path = cdir.join(n);
        relift_cache::write_if_changed(&path, text.as_bytes())?;
        prog.push(path);
    }
    let game_settings = tk.game_settings()?;
    let mut doc = tk.document(
        &p.title,
        "supervision",
        game_settings.clone(),
        &relift_input::native_ports(STAGE.key)?,
    );
    doc.settings = tk.settings_section(game_settings.clone());
    let defaults = tk.take_defaults(&mut doc.settings.runtime)?;
    let settings_c = cdir.join("game_settings.c");
    relift_cache::write_if_changed(
        &settings_c,
        tk.settings_c(&game_settings, &defaults).as_bytes(),
    )?;
    prog.push(settings_c);
    let (exe, label, screenfx_llvm) = if tk.wasi() {
        let exe = tk.compile_wasi((&out, &files, &prog), WasiHost::Console, &WASI_RUNTIME)?;
        (exe.unwrap_or_default(), p.title, false)
    } else {
        tk.stamp(&mut doc)?;
        prog.push(tk.write_info(&cdir, &doc)?);
        let label = doc.identity.title(&[]).unwrap_or(&p.title).to_string();
        prog.extend(tk.winres(&cdir, &label, doc.identity.icon.as_ref())?);
        let screenfx = tk.compile((&out, &cdir), (&files, &prog), &SV_LAYERS, release, ui)?;
        (out.join(tk.program()), label, screenfx)
    };
    ui.summary(&Line::new().paint(Paint::Green, "built").text(format!(
        " {} instructions, {} not lifted, {} transfers unresolved, {} in all",
        report.code.len(),
        lifted.unlifted.len(),
        report.unresolved.len(),
        duration(ui.elapsed())
    )));
    if exe.as_os_str().is_empty() {
        ui.summary(&Line::new().text(relift_stage::stopped_at_c(&out)));
    } else {
        ui.summary(&Line::new().text(format!("  output: {}", exe.display())));
    }
    Ok(Built {
        exe,
        source: PathBuf::new(),
        title: label,
        screenfx_llvm,
    })
}

/// `relift run`: builds, then runs the program with `args`. Returns the
/// exit code.
///
/// # Errors
///
/// As [`build`], or the program cannot start.
pub fn run(tk: &mut dyn Toolkit, args: &[String], ui: &mut Ui) -> Result<i32, BoxError> {
    let built = build(tk, false, ui)?;
    let status = relift_proc::command(&built.exe).args(args).status()?;
    Ok(status.code().unwrap_or(128))
}

#[cfg(test)]
mod tests {
    #[test]
    fn hints_report_already_lifted_and_incomplete_instructions() {
        let mut rom = vec![0; 0x4000];
        rom[..2].copy_from_slice(&[0x80, 0xfe]);
        rom[0x3ffa..].copy_from_slice(&[0, 0xc0, 0, 0xc0, 0, 0xc0]);
        let mut notes = vec![];
        let walk = |hint: &str, notes: &mut Vec<String>| {
            super::discover(&rom, &[relift_stage::Hint::parse(hint).unwrap()], |msg| {
                notes.push(msg)
            })
        };
        walk("rom+0x4000@fixed", &mut notes).unwrap();
        assert_eq!(notes, ["Hint rom+0x4000@fixed is already lifted."]);
        let failure = walk("rom+0x7fff@fixed", &mut notes)
            .unwrap_err()
            .to_string();
        assert!(
            failure.contains("Cannot lift") && failure.contains("0xffff"),
            "{failure}"
        );
    }

    #[test]
    fn fixed_and_switched_views_of_the_last_bank_are_distinct() {
        let stage = super::STAGE;
        let m = stage.root_module.expect("the build reads banked ROM hints");
        let resolve = |s| m.banked_root(&relift_stage::Hint::parse(s).unwrap(), 0x10000);
        assert_eq!(
            resolve("rom+0x123@3").unwrap(),
            (0x8123, relift_stage::Bank::Selected(3))
        );
        assert_eq!(
            resolve("rom+0x4123@fixed").unwrap(),
            (0xc123, relift_stage::Bank::Fixed)
        );
        assert!(resolve("rom+0x4123@3").is_err());
        assert!(resolve("rom+0x123@4").is_err());
        assert!(resolve("rom+0x123").is_err());
    }

    #[test]
    fn the_format_and_the_machine_have_different_size_limits() {
        for kib in [32, 64, 128] {
            assert!(super::runnable_cartridge(&vec![0; kib * 1024]).is_ok());
        }
        for kib in [144, 256, 512] {
            let rom = vec![0; kib * 1024];
            assert!(super::Cartridge::parse(&rom).is_ok());
            assert_eq!(
                super::runnable_cartridge(&rom).unwrap_err(),
                format!(
                    "relift can't run Supervision cartridges over 128 KiB yet (this image is {kib} KiB)."
                )
            );
        }
        for len in [129 * 1024, 513 * 1024] {
            let rom = vec![0; len];
            assert_eq!(
                super::runnable_cartridge(&rom).unwrap_err(),
                super::Cartridge::parse(&rom).unwrap_err().to_string()
            );
        }
    }

    #[test]
    fn an_sv_file_of_a_cartridge_size_is_an_input() {
        let dir = std::env::temp_dir().join(format!("relift-sv-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let good = dir.join("a.sv");
        relift_cache::write_if_changed(&good, &[0u8; 0x8000]).unwrap();
        let bad = dir.join("b.sv");
        relift_cache::write_if_changed(&bad, &[0u8; 0x4100]).unwrap();
        let other = dir.join("c.bin");
        relift_cache::write_if_changed(&other, &[0u8; 0x8000]).unwrap();
        assert!(super::is_rom(&good));
        assert!(!super::is_rom(&bad));
        assert!(!super::is_rom(&other));
        std::fs::remove_dir_all(&dir).unwrap();
    }
}
