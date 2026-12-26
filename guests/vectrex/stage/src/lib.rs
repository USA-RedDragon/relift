//! The Vectrex stage: `relift import` of a cartridge image, `relift build`
//! of a native program from it, and `relift run`.
//!
//! A cartridge image is a plain dump with a header the executive reads
//! (`relift-vectrex-formats`); 64 KiB images are two PB6 banks. The import
//! copies the image into the project's import directory and writes
//! `relift.toml` with `guest = "vectrex"`. relift ships no system ROM and
//! emulates none: the build lifts the user's own ROM with the cartridge
//! when `bios = "FILE"` in `[game]` names one (8 KiB, copied into the
//! import directory as `bios.bin` and pinned by `bios_sha256`), and enters
//! it through its RESET vector. Without one, the program enters at the
//! cartridge's `code_start` and any transfer into the ROM's range stops with
//! a report that the system ROM is needed. Discovery misses are written to
//! `unresolved.txt`; the program stops with a report if it reaches one,
//! never interprets.

use std::path::{Path, PathBuf};

use relift_progress::{Line, Paint, duration, noun};
use relift_stage::{BoxError, Built, Layers, Package, Stage, Toolkit, Ui};
use relift_vectrex::program;
use relift_vectrex_analyze::{Config, Image, Loc};
use relift_vectrex_formats::{Cartridge, SystemRom};

mod wasi;

/// The stage of the guest table.
pub const STAGE: Stage = Stage {
    key: "vectrex",
    label: "Vectrex",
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
            return Err("mods are not supported for Vectrex cartridges yet".into());
        }
        build(tk, release, ui)
    },
    run: |tk, args, ui| run(tk, args, ui),
    check_original: Some(|tk| check_original(tk)),
    wasi: Some(&wasi::WASI_RUNTIME),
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

/// The user's system ROM's file name in the import directory.
const BIOS_FILE: &str = "bios.bin";

/// The runtime directories the program compiles, below the runtime root.
const LAYERS: [&str; 6] = [
    "core",
    "cpus/m6809",
    "chips/via6522",
    "guests/vectrex",
    "guests/vectrex/run",
    "third_party/emu2149",
];

const VECTREX_LAYERS: Layers = Layers {
    dirs: &LAYERS,
    lifted_inc: &["core/include", "cpus/m6809/include"],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/m6809/include",
        "cpus/m6809",
        "chips/via6522",
        "guests/vectrex",
        "guests/vectrex/run",
        "third_party/emu2149",
    ],
    lifted_opt: "-O1",
    cache: "vectrex-runtime",
    ..Layers::BASE
};

/// The extension of the cartridge images the import takes on its own.
const EXTENSION: &str = "vec";

/// The largest image a cartridge parses from.
const MAX_IMAGE: u64 = 0x1_0000;

/// Whether `path` is a Vectrex cartridge image: a `.vec` file of at most
/// 64 KiB whose header the executive would read.
#[must_use]
pub fn is_rom(path: &Path) -> bool {
    let named = path
        .extension()
        .and_then(|e| e.to_str())
        .is_some_and(|e| e.eq_ignore_ascii_case(EXTENSION));
    named
        && std::fs::metadata(path).is_ok_and(|m| m.len() <= MAX_IMAGE)
        && std::fs::read(path).is_ok_and(|rom| Cartridge::parse(&rom).is_ok())
}

fn quote(s: &str) -> String {
    toml::Value::String(s.into()).to_string()
}

/// `relift import` of the image at `path` into the project in the working
/// directory.
///
/// # Errors
///
/// The image cannot be read or has no valid header, or the import
/// directory or `relift.toml` cannot be written.
pub fn import(tk: &mut dyn Toolkit, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    let rom = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let cart = Cartridge::parse(&rom).map_err(|e| format!("{}: {e}", path.display()))?;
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
        "# The project file, written by relift import.\n# relift ships no system ROM: to run the cartridge's calls into it, set bios to your own 8 KiB Vectrex system ROM.\n\n[game]\nguest = \"vectrex\"\ntitle = {}\nimport_dir = {}\nrom = {}\nrom_sha256 = \"{sha}\"\n",
        quote(&title),
        quote(&out.display().to_string()),
        quote(&source.display().to_string()),
    );
    let wrote = tk.write_stub(Path::new("relift.toml"), &text)?;
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " {title} ({} bytes, {} banking), into {}{}, {}",
        rom.len(),
        cart.banking.name(),
        out.display(),
        if wrote { "; wrote relift.toml" } else { "" },
        duration(ui.elapsed())
    )));
    Ok(())
}

struct Project {
    rom: Vec<u8>,
    bios: Option<Vec<u8>>,
    title: String,
}

fn check_original(tk: &mut dyn Toolkit) -> Result<(), BoxError> {
    project(tk).map(drop)
}

fn import_dir(g: &toml::Value) -> Result<PathBuf, BoxError> {
    g.get("import_dir")
        .and_then(toml::Value::as_str)
        .map(PathBuf::from)
        .ok_or_else(|| "relift.toml has no game.import_dir".into())
}

/// The system ROM `game.bios` names, copied into `dir` as `bios.bin` and
/// checked against `game.bios_sha256` when the project has one; a project
/// whose named file is gone builds from the copy. `None` when the project
/// names no ROM.
fn read_bios(g: &toml::Value, dir: &Path) -> Result<Option<Vec<u8>>, BoxError> {
    let Some(path) = g
        .get("bios")
        .and_then(toml::Value::as_str)
        .filter(|p| !p.is_empty())
    else {
        return Ok(None);
    };
    let path = Path::new(path);
    let staged = dir.join(BIOS_FILE);
    let bytes = match std::fs::read(path) {
        Ok(b) => b,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound && staged.is_file() => {
            std::fs::read(&staged).map_err(|e| format!("{}: {e}", staged.display()))?
        }
        Err(e) => return Err(format!("relift.toml: game.bios {}: {e}", path.display()).into()),
    };
    SystemRom::parse(&bytes)
        .map_err(|e| format!("relift.toml: game.bios {}: {e}", path.display()))?;
    if let Some(pin) = g.get("bios_sha256").and_then(toml::Value::as_str) {
        let sha = relift_stage::hex(&relift_stage::sha256(&bytes));
        if !pin.eq_ignore_ascii_case(&sha) {
            return Err(format!(
                "relift.toml: game.bios {} does not match game.bios_sha256",
                path.display()
            )
            .into());
        }
    }
    std::fs::create_dir_all(dir)?;
    relift_cache::write_if_changed(&staged, &bytes)?;
    Ok(Some(bytes))
}

fn project(tk: &dyn Toolkit) -> Result<Project, BoxError> {
    let t = tk.manifest()?;
    let g = t.get("game").ok_or("relift.toml has no [game]")?;
    let input = tk.cartridge(g, ROM_FILE, None)?;
    tk.verify(&input, &input.bytes)?;
    let rom = input.bytes;
    Cartridge::parse(&rom).map_err(|e| format!("game.rom: {e}"))?;
    let bios = read_bios(g, &import_dir(g)?)?;
    Ok(Project {
        rom,
        bios,
        title: g
            .get("title")
            .and_then(toml::Value::as_str)
            .unwrap_or_default()
            .to_string(),
    })
}

fn prefix(img: &Image, loc: Loc) -> String {
    if img.banked() && loc.addr < relift_vectrex_analyze::WINDOW {
        format!("bank{}:", loc.bank)
    } else {
        String::new()
    }
}

/// `relift build` of the project in the working directory, for this host
/// or the toolkit's cross target; a `release` build for this host takes
/// the release compiler.
///
/// # Errors
///
/// No import, a ROM that does not read, a target whose tools are missing,
/// or a failed compile or link.
pub fn build(tk: &mut dyn Toolkit, release: bool, ui: &mut Ui) -> Result<Built, BoxError> {
    let p = project(tk)?;
    let (name, host_out) = tk.project_out()?;
    let wasi = tk.wasi();
    let out = if wasi {
        host_out.with_file_name("wasm32-wasip1")
    } else {
        tk.prepare_cross(&name, 0)?;
        match tk.cross_name() {
            Some(c) => host_out.with_file_name(c),
            None => host_out,
        }
    };
    let cdir = out.join("c");
    std::fs::create_dir_all(&cdir)?;
    let target = if wasi {
        "wasm32-wasip1".to_owned()
    } else {
        tk.cross_name().map_or_else(
            || format!("{}-{}", std::env::consts::OS, std::env::consts::ARCH),
            str::to_string,
        )
    };
    ui.title(&format!(
        "relift build: {name} ({}, {} bytes, {}, {target})",
        p.title,
        p.rom.len(),
        if p.bios.is_some() {
            "with the user's system ROM"
        } else {
            "no system ROM"
        },
    ));
    let row = ui.row("code");
    ui.begin(row, "lift");
    let img = Image::new(&p.rom, p.bios.as_deref()).map_err(|e| format!("game.rom: {e}"))?;
    let report = relift_vectrex_analyze::analyze(&img, &[], Config::default());
    let mut id_bytes = p.rom.clone();
    if let Some(b) = &p.bios {
        id_bytes.extend_from_slice(b);
    }
    let lifted = program::lift(&img, &report, relift_stage::sha256(&id_bytes));
    let mut files = Vec::new();
    for u in &lifted.units {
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
            "{}{:04x}  {}\n",
            prefix(&img, u.at),
            u.at.addr,
            u.failure.message
        ));
    }
    relift_cache::write_if_changed(&out.join("unlifted.txt"), list.as_bytes())?;
    let mut misses = String::new();
    if report.truncated {
        misses.push_str("discovery stopped at its step budget\n");
    }
    for (a, kinds) in &report.unresolved {
        misses.push_str(&format!("{}{:04x}  {kinds:?}\n", prefix(&img, *a), a.addr));
    }
    relift_cache::write_if_changed(&out.join("unresolved.txt"), misses.as_bytes())?;
    let mut external = String::new();
    for (target, from) in &lifted.external {
        external.push_str(&format!(
            "{target:04x}  needs the system ROM, from {} place(s)\n",
            from.len()
        ));
    }
    relift_cache::write_if_changed(&out.join("external.txt"), external.as_bytes())?;
    ui.done(
        row,
        Line::new().text(format!(
            "{}, {} RAM vectors, {} banks, {} not lifted, {} unresolved, {} system ROM targets",
            noun(report.instructions.len() as u64, "instruction"),
            report.ram_vectors.len(),
            img.banks(),
            lifted.unlifted.len(),
            report.unresolved.len(),
            lifted.external.len()
        )),
    );
    let desc = program::Program {
        title: &p.title,
        banked: img.banked(),
        system: p.bios.is_some(),
        entry: tk.entry(),
    };
    relift_cache::write_if_changed(&cdir.join("rom.bin"), &p.rom)?;
    if let Some(b) = &p.bios {
        relift_cache::write_if_changed(&cdir.join("system.bin"), b)?;
    }
    let mut prog = Vec::new();
    for (n, text) in [
        ("rom.c", program::rom_c(&p.rom, p.bios.as_deref())),
        ("program.c", program::program_c(&desc, &lifted, &report)),
    ] {
        let path = cdir.join(n);
        relift_cache::write_if_changed(&path, text.as_bytes())?;
        prog.push(path);
    }
    let game_settings = tk.game_settings()?;
    let mut doc = tk.document(
        &p.title,
        "vectrex",
        game_settings.clone(),
        &relift_input::PortSet::default(),
    );
    doc.settings = tk.settings_section(game_settings.clone());
    let defaults = tk.take_defaults(&mut doc.settings.runtime)?;
    let settings_c = cdir.join("game_settings.c");
    relift_cache::write_if_changed(
        &settings_c,
        tk.settings_c(&game_settings, &defaults).as_bytes(),
    )?;
    prog.push(settings_c);
    if wasi {
        return self::wasi::build(tk, &out, (&files, &prog), p.title, ui);
    }
    tk.stamp(&mut doc)?;
    prog.push(tk.write_info(&cdir, &doc)?);
    let label = doc.identity.title(&[]).unwrap_or(&p.title).to_string();
    prog.extend(tk.winres(&cdir, &label, doc.identity.icon.as_ref())?);
    let screenfx_llvm = tk.compile((&out, &cdir), (&files, &prog), &VECTREX_LAYERS, release, ui)?;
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
    use relift_vectrex_formats::synth;

    #[test]
    fn a_vec_file_with_a_header_is_an_input() {
        let dir = std::env::temp_dir().join(format!("relift-vec-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let good = dir.join("a.vec");
        relift_cache::write_if_changed(&good, &synth::cart(0x1000, "SYNTHETIC")).unwrap();
        let bad = dir.join("b.vec");
        relift_cache::write_if_changed(&bad, &[0u8; 0x1000]).unwrap();
        let other = dir.join("c.bin");
        relift_cache::write_if_changed(&other, &synth::cart(0x1000, "SYNTHETIC")).unwrap();
        assert!(super::is_rom(&good));
        assert!(!super::is_rom(&bad));
        assert!(!super::is_rom(&other));
        std::fs::remove_dir_all(&dir).unwrap();
    }
}
