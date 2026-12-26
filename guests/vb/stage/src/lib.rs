//! The Virtual Boy stage: `relift import` of a cartridge image, `relift
//! build` of a native program from it, and `relift run`.
//!
//! The import reads the header before the vector table
//! (`relift-vb-formats`): the title, maker and game code, and the size,
//! which must be a power of two up to the 16 MiB ROM window. It copies the
//! image into the project's import directory and writes `relift.toml` with
//! `guest = "vb"`. The console has no BIOS. The build discovers the code
//! from the reset vector and every other vector slot (`relift-vb-analyze`),
//! lifts it into the cartridge and entry units (`relift-vb`) and links it
//! with the runtime's core, V810 and Virtual Boy layers. Discovery misses
//! are written to `unresolved.txt`; the program stops with the stop report
//! if it reaches one, never interprets. The program runs headless only
//! (`--headless --frames N`): the VIP draws nothing yet, so a build for a
//! mobile host, which has no headless main, is refused.

use std::path::{Path, PathBuf};

use relift_progress::{Line, Paint, duration, noun};
use relift_stage::{BoxError, Built, Entry, Layers, Package, Stage, Toolkit, Ui};
use relift_vb::program;
use relift_vb_analyze::Config;
use relift_vb_formats::Header;
use relift_vb_formats::header::WINDOW;

/// The stage of the guest table.
pub const STAGE: Stage = Stage {
    key: "vb",
    label: "Virtual Boy",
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
            return Err("mods are not supported for Virtual Boy cartridges yet".into());
        }
        build(tk, release, ui)
    },
    run: |tk, args, ui| run(tk, args, ui),
    check_original: Some(|tk| check_original(tk)),
    wasi: None,
    wasi_command: false,
    root_module: None,
    rom_patches: None,
    runtime_settings: None,
    learned_file: None,
    rom_len: None,
    system_data: None,
    program_check: None,
    mod_includes: None,
};

/// The image's file name in the import directory.
const ROM_FILE: &str = "rom.bin";

/// The runtime directories the program compiles, below the runtime root.
const LAYERS: [&str; 3] = ["core", "cpus/v810", "guests/vb"];

const VB_LAYERS: Layers = Layers {
    dirs: &LAYERS,
    lifted_inc: &["core/include", "cpus/v810/include", "guests/vb/include"],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/v810/include",
        "cpus/v810",
        "guests/vb",
        "guests/vb/include",
    ],
    lifted_opt: "-O1",
    cache: "vb-runtime",
    ..Layers::BASE
};

/// The extension of the cartridge images the import takes on its own.
const EXTENSION: &str = "vb";

/// Whether `path` is a Virtual Boy cartridge image: a `.vb` file whose
/// size is a power of two that fits the ROM window.
#[must_use]
pub fn is_rom(path: &Path) -> bool {
    let named = path
        .extension()
        .and_then(|e| e.to_str())
        .is_some_and(|e| e.eq_ignore_ascii_case(EXTENSION));
    named
        && std::fs::metadata(path).is_ok_and(|m| m.len() <= WINDOW as u64)
        && std::fs::read(path).is_ok_and(|rom| Header::parse(&rom).is_ok())
}

fn quote(s: &str) -> String {
    toml::Value::String(s.into()).to_string()
}

/// The title of an image: the header's, else the file's name.
fn title_of(header: &Header, path: &Path) -> String {
    if header.title.is_empty() {
        path.file_stem()
            .and_then(|s| s.to_str())
            .unwrap_or("game")
            .to_string()
    } else {
        header.title.clone()
    }
}

/// `relift import` of the image at `path` into the project in the working
/// directory.
///
/// # Errors
///
/// The image cannot be read or its size is not a cartridge's, or the
/// import directory or `relift.toml` cannot be written.
pub fn import(tk: &mut dyn Toolkit, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    let rom = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let header = Header::parse(&rom).map_err(|e| format!("{}: {e}", path.display()))?;
    let out = tk.import_dir(Path::new("."))?;
    std::fs::create_dir_all(&out)?;
    relift_cache::write_if_changed(&out.join(ROM_FILE), &rom)?;
    let source = relift_stage::canonical(path)?;
    let sha = relift_stage::hex(&relift_stage::sha256(&rom));
    let title = title_of(&header, path);
    let text = format!(
        "# The project file, written by relift import.\n\n[game]\nguest = \"vb\"\ntitle = {}\nimport_dir = {}\nrom = {}\nrom_sha256 = \"{sha}\"\n",
        quote(&title),
        quote(&out.display().to_string()),
        quote(&source.display().to_string()),
    );
    let wrote = tk.write_stub(Path::new("relift.toml"), &text)?;
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " {title} ({} KiB, maker {:?}, code {:?}), into {}{}, {}",
        rom.len() / 1024,
        header.maker,
        header.game_code,
        out.display(),
        if wrote { "; wrote relift.toml" } else { "" },
        duration(ui.elapsed())
    )));
    Ok(())
}

struct Project {
    rom: Vec<u8>,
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
    Header::parse(&rom).map_err(|e| format!("game.rom: {e}"))?;
    Ok(Project {
        rom,
        title: g
            .get("title")
            .and_then(toml::Value::as_str)
            .unwrap_or_default()
            .to_string(),
    })
}

/// `relift build` of the project in the working directory, for this host
/// or the toolkit's cross target; a `release` build for this host takes
/// the release compiler.
///
/// # Errors
///
/// No import, a mobile target (the program has no window yet), a target
/// whose tools are missing, or a failed compile or link.
pub fn build(tk: &mut dyn Toolkit, release: bool, ui: &mut Ui) -> Result<Built, BoxError> {
    let p = project(tk)?;
    if !matches!(tk.entry(), Entry::Main) {
        return Err("the Virtual Boy program runs headless only for now, so it builds for desktop hosts only".into());
    }
    let (name, host_out) = tk.project_out()?;
    tk.prepare_cross(&name, 0)?;
    let out = match tk.cross_name() {
        Some(c) => host_out.with_file_name(c),
        None => host_out,
    };
    let cdir = out.join("c");
    std::fs::create_dir_all(&cdir)?;
    ui.title(&format!(
        "relift build: {name} ({}, {} KiB, {})",
        p.title,
        p.rom.len() / 1024,
        tk.cross_name().map_or_else(
            || format!("{}-{}", std::env::consts::OS, std::env::consts::ARCH),
            str::to_string
        )
    ));
    let row = ui.row("code");
    ui.begin(row, "lift");
    let report = relift_vb_analyze::analyze(&p.rom, Config::default());
    let lifted = program::lift(&p.rom, &report.instructions, relift_stage::sha256(&p.rom));
    let mut files = Vec::new();
    for u in lifted.units() {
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
        list.push_str(&format!("{:08x}  {}\n", u.at, u.failure.message));
    }
    relift_cache::write_if_changed(&out.join("unlifted.txt"), list.as_bytes())?;
    let mut misses = String::new();
    if report.stats.truncated {
        misses.push_str("discovery stopped at its step budget\n");
    }
    misses.push_str(&report.unresolved_text());
    relift_cache::write_if_changed(&out.join("unresolved.txt"), misses.as_bytes())?;
    ui.done(
        row,
        Line::new().text(format!(
            "{}, {} entry points, {} not lifted, {} unresolved",
            noun(report.instructions.len() as u64, "instruction"),
            report.entries.len(),
            lifted.unlifted.len(),
            report.unresolved.len()
        )),
    );
    relift_cache::write_if_changed(&cdir.join("rom.bin"), &p.rom)?;
    let mut prog = Vec::new();
    for (n, text) in [
        ("rom.c", program::rom_c(&p.rom)),
        ("program.c", program::program_c(&p.title, &lifted)),
    ] {
        let path = cdir.join(n);
        relift_cache::write_if_changed(&path, text.as_bytes())?;
        prog.push(path);
    }
    let game_settings = tk.game_settings()?;
    let mut doc = tk.document(
        &p.title,
        "vb",
        game_settings.clone(),
        &relift_input::PortSet::default(),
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
    let screenfx_llvm = tk.compile((&out, &cdir), (&files, &prog), &VB_LAYERS, release, ui)?;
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
    #[test]
    fn a_vb_file_of_a_cartridge_size_is_an_input() {
        let dir = std::env::temp_dir().join(format!("relift-vb-stage-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let good = dir.join("a.vb");
        relift_cache::write_if_changed(&good, &vec![0u8; 0x1_0000]).unwrap();
        let odd = dir.join("b.vb");
        relift_cache::write_if_changed(&odd, &vec![0u8; 0x1_0001]).unwrap();
        let other = dir.join("c.bin");
        relift_cache::write_if_changed(&other, &vec![0u8; 0x1_0000]).unwrap();
        assert!(super::is_rom(&good));
        assert!(!super::is_rom(&odd));
        assert!(!super::is_rom(&other));
        std::fs::remove_dir_all(&dir).unwrap();
    }
}
