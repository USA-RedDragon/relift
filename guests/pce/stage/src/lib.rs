//! The PC Engine and SuperGrafx stage: `relift import` of a HuCard image,
//! `relift build` of a native program from it, and `relift run`.
//!
//! The import reads the image with `relift-pce-formats` (a 512-byte copier
//! header is skipped, a bit-reversed dump is put in order, a `.sgx` file
//! marks a SuperGrafx card), copies the image as given into the project's
//! import directory and writes `relift.toml` with `guest = "pce"` and the
//! console. A HuCard needs no BIOS. The build discovers the card's code
//! with its MPR contexts (`relift-pce-analyze`), lifts it per ROM bank and
//! logical page and per work RAM contents (`relift-pce`) on the HuC6280 and
//! links it with the runtime's core, 6502 and PC Engine layers. Discovery
//! misses are written to `unresolved.txt`; the program stops with a report
//! if it reaches one, never interprets.

use std::path::{Path, PathBuf};

use relift_pce::program;
use relift_pce_analyze::{Config, Report};
use relift_pce_formats::{Card, Options, System};
use relift_progress::{Line, Paint, duration, noun};
use relift_stage::{BoxError, Built, Layers, Package, Stage, Toolkit, Ui};

/// The stage of the guest table.
pub const STAGE: Stage = Stage {
    key: "pce",
    label: "PC Engine",
    input: "a HuCard image (.pce or .sgx)",
    dev_build: true,
    package: Package::Always,
    sysroot: false,
    commands: false,
    companion: false,
    is_input: is_rom,
    import: |tk, p, _, ui| import(tk, p, ui),
    build: |tk, mods, release, ui| {
        if !mods.is_empty() {
            return Err("mods are not supported for PC Engine HuCards yet".into());
        }
        build(tk, release, ui)
    },
    run: |tk, args, ui| run(tk, args, ui),
    check_original: Some(|tk| check_original(tk)),
    wasi: None,
    wasi_command: false,
    root_module: None,
    mod_includes: None,
    rom_patches: None,
    runtime_settings: None,
    learned_file: None,
    rom_len: None,
    system_data: None,
    program_check: None,
};

/// The image's file name in the import directory.
const ROM_FILE: &str = "rom.bin";

/// The runtime directories the program compiles, below the runtime root.
const LAYERS: [&str; 4] = ["core", "cpus/mos6502", "guests/pce", "guests/pce/run"];

const PCE_LAYERS: Layers = Layers {
    dirs: &LAYERS,
    lifted_inc: &["core/include", "cpus/mos6502/include"],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/mos6502/include",
        "cpus/mos6502",
        "guests/pce",
        "guests/pce/run",
    ],
    lifted_opt: "-O1",
    cache: "pce-runtime",
    ..Layers::BASE
};

/// The extensions of the HuCard images the import takes on its own.
const EXTENSIONS: [&str; 2] = ["pce", "sgx"];

fn ext_of(path: &Path) -> Option<String> {
    path.extension()
        .and_then(|e| e.to_str())
        .map(str::to_ascii_lowercase)
}

/// Whether `path` is a HuCard image: a `.pce` or `.sgx` file the format
/// reads.
#[must_use]
pub fn is_rom(path: &Path) -> bool {
    let Some(ext) = ext_of(path) else {
        return false;
    };
    EXTENSIONS.contains(&ext.as_str())
        && path.is_file()
        && std::fs::read(path)
            .is_ok_and(|rom| Card::parse(&rom, Some(&ext), Options::default()).is_ok())
}

fn quote(s: &str) -> String {
    toml::Value::String(s.into()).to_string()
}

/// `relift import` of the image at `path` into the project in the working
/// directory.
///
/// # Errors
///
/// The image cannot be read or is no HuCard, or the import directory or
/// `relift.toml` cannot be written.
pub fn import(tk: &mut dyn Toolkit, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    let rom = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let ext = ext_of(path);
    let card = Card::parse(&rom, ext.as_deref(), Options::default())
        .map_err(|e| format!("{}: {e}", path.display()))?;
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
        "# The project file, written by relift import.\n\n[game]\nguest = \"pce\"\ntitle = {}\nsystem = \"{}\"\nimport_dir = {}\nrom = {}\nrom_sha256 = \"{sha}\"\n",
        quote(&title),
        card.system.name(),
        quote(&out.display().to_string()),
        quote(&source.display().to_string()),
    );
    let wrote = tk.write_stub(Path::new("relift.toml"), &text)?;
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " {title} ({} bytes, {} banks, {}, {} mapper), into {}{}, {}",
        rom.len(),
        card.banks,
        card.system.name(),
        card.mapper.name(),
        out.display(),
        if wrote { "; wrote relift.toml" } else { "" },
        duration(ui.elapsed())
    )));
    Ok(())
}

struct Project {
    rom: Vec<u8>,
    card: Card,
    title: String,
}

fn check_original(tk: &mut dyn Toolkit) -> Result<(), BoxError> {
    project(tk).map(drop)
}

fn system_named(s: Option<&str>) -> Result<Option<System>, BoxError> {
    match s {
        None => Ok(None),
        Some("pce") => Ok(Some(System::Pce)),
        Some("supergrafx") => Ok(Some(System::SuperGrafx)),
        Some(o) => Err(format!("game.system: {o:?} is neither \"pce\" nor \"supergrafx\"").into()),
    }
}

fn project(tk: &dyn Toolkit) -> Result<Project, BoxError> {
    let t = tk.manifest()?;
    let g = t.get("game").ok_or("relift.toml has no [game]")?;
    let input = tk.cartridge(g, ROM_FILE, None)?;
    tk.verify(&input, &input.bytes)?;
    let system = system_named(g.get("system").and_then(|v| v.as_str()))?;
    let opts = Options {
        system,
        ..Options::default()
    };
    let card = Card::parse(&input.bytes, None, opts).map_err(|e| format!("game.rom: {e}"))?;
    Ok(Project {
        rom: card.normalize(&input.bytes),
        card,
        title: g
            .get("title")
            .and_then(|v| v.as_str())
            .unwrap_or_default()
            .to_string(),
    })
}

/// The `unresolved.txt` text of `report`: one line per site with its
/// logical address, its physical address when known and the kinds.
#[must_use]
pub fn unresolved_text(report: &Report) -> String {
    let mut misses = String::new();
    if report.stats.truncated {
        misses.push_str("discovery stopped at its step budget\n");
    }
    for (site, kinds) in &report.unresolved {
        let phys = site
            .phys
            .map_or_else(|| "??????".to_string(), |p| format!("{p:06x}"));
        let names: Vec<&str> = kinds.iter().map(|k| k.name()).collect();
        misses.push_str(&format!(
            "{:04x} {phys}  {}\n",
            site.logical,
            names.join(" ")
        ));
    }
    misses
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
    tk.prepare_cross(&name, 0)?;
    let out = match tk.cross_name() {
        Some(c) => host_out.with_file_name(c),
        None => host_out,
    };
    let cdir = out.join("c");
    std::fs::create_dir_all(&cdir)?;
    ui.title(&format!(
        "relift build: {name} ({}, {} bytes, {} banks, {}, {})",
        p.title,
        p.rom.len(),
        p.card.banks,
        p.card.system.name(),
        tk.cross_name().map_or_else(
            || format!("{}-{}", std::env::consts::OS, std::env::consts::ARCH),
            str::to_string
        )
    ));
    let row = ui.row("code");
    ui.begin(row, "lift");
    let report = relift_pce_analyze::analyze(&p.rom, Config::new(p.card.mapper, p.card.system));
    let lifted = program::lift(&report, &p.rom, p.card.system, relift_stage::sha256(&p.rom));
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
            "{:06x} {:04x}  {}\n",
            u.at.phys, u.at.logical, u.failure.message
        ));
    }
    relift_cache::write_if_changed(&out.join("unlifted.txt"), list.as_bytes())?;
    relift_cache::write_if_changed(
        &out.join("unresolved.txt"),
        unresolved_text(&report).as_bytes(),
    )?;
    ui.done(
        row,
        Line::new().text(format!(
            "{}, {} units, {} not lifted, {} unresolved",
            noun(report.instructions.len() as u64, "instruction"),
            lifted.code.len(),
            lifted.unlifted.len(),
            report.unresolved.len()
        )),
    );
    let desc = program::Program {
        title: &p.title,
        entry: tk.entry(),
        system: p.card.system,
        mapper: p.card.mapper,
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
        "pce",
        game_settings.clone(),
        &relift_input::native_ports(STAGE.key)?,
    );
    let defaults = tk.take_defaults(&mut doc.settings.runtime)?;
    tk.stamp(&mut doc)?;
    prog.push(tk.write_info(&cdir, &doc)?);
    let label = doc.identity.title(&[]).unwrap_or(&p.title).to_string();
    prog.extend(tk.winres(&cdir, &label, doc.identity.icon.as_ref())?);
    let settings_c = cdir.join("game_settings.c");
    relift_cache::write_if_changed(
        &settings_c,
        tk.settings_c(&game_settings, &defaults).as_bytes(),
    )?;
    prog.push(settings_c);
    let screenfx_llvm = tk.compile((&out, &cdir), (&files, &prog), &PCE_LAYERS, release, ui)?;
    let exe = out.join(tk.program());
    ui.summary(&Line::new().paint(Paint::Green, "built").text(format!(
        " {} instructions, {} not lifted, {} transfers unresolved, {} in all",
        report.instructions.len(),
        lifted.unlifted.len(),
        report.unresolved.len(),
        duration(ui.elapsed())
    )));
    ui.summary(&Line::new().text(format!("  output: {}", exe.display())));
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
    use relift_pce_formats::{System, synth};

    #[test]
    fn a_pce_or_sgx_file_of_whole_banks_is_an_input() {
        let dir = std::env::temp_dir().join(format!("relift-pce-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let good = dir.join("a.pce");
        relift_cache::write_if_changed(&good, &synth::card(4)).unwrap();
        let sgx = dir.join("a.sgx");
        relift_cache::write_if_changed(&sgx, &synth::card(4)).unwrap();
        let bad = dir.join("b.pce");
        relift_cache::write_if_changed(&bad, &[0u8; 0x2100]).unwrap();
        let other = dir.join("c.bin");
        relift_cache::write_if_changed(&other, &synth::card(4)).unwrap();
        assert!(super::is_rom(&good));
        assert!(super::is_rom(&sgx));
        assert!(!super::is_rom(&bad));
        assert!(!super::is_rom(&other));
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn detector_accepts_the_same_card_sizes_as_the_format_reader() {
        use relift_pce_formats::{
            BANK_SIZE, Card, Options,
            card::{MAX_BANKS, SF2_LEN},
        };
        let dir = std::env::temp_dir().join(format!("relift-pce-sizes-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        for banks in [
            1,
            48,
            MAX_BANKS,
            MAX_BANKS + 1,
            SF2_LEN / BANK_SIZE,
            SF2_LEN / BANK_SIZE + 1,
        ] {
            let body = synth::card(banks);
            for image in [&body, &synth::with_copier(&body)] {
                for ext in ["pce", "sgx"] {
                    let path = dir.join(format!("test.{ext}"));
                    relift_cache::write_if_changed(&path, image).unwrap();
                    let accepted = Card::parse(image, Some(ext), Options::default()).is_ok();
                    assert_eq!(
                        super::is_rom(&path),
                        accepted,
                        "{} bytes, {ext}",
                        image.len()
                    );
                }
            }
        }
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn the_system_names_of_the_manifest() {
        assert_eq!(super::system_named(Some("pce")).unwrap(), Some(System::Pce));
        assert_eq!(
            super::system_named(Some("supergrafx")).unwrap(),
            Some(System::SuperGrafx)
        );
        assert!(super::system_named(Some("nes")).is_err());
        assert_eq!(super::system_named(None).unwrap(), None);
    }
}
