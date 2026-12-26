//! The Neo Geo Pocket and Pocket Color stage: `relift import` of a
//! cartridge image, `relift build` of a native program from it, and
//! `relift run`.
//!
//! The import reads the header (`relift-ngp-formats`): the license string,
//! the entry point, the color flag and the flash size. An image whose size
//! is not a flash size is padded with erased flash (0xFF) to the next one.
//! It copies the image into the project's import directory and writes
//! `relift.toml` with `guest = "ngp"`. The build discovers the code from
//! the entry point, the user interrupt vectors the game sets and the code it
//! copies to work RAM (`relift-ngp-analyze`), lifts it into one unit per
//! flash chip, one for the interrupt entries and one per form of the code in
//! RAM (`relift-ngp`) and links it with the runtime's core, TLCS-900/H and
//! Neo Geo Pocket layers, whose BIOS is C.

use std::path::{Path, PathBuf};

use relift_ngp::program;
use relift_ngp_formats::{Header, System};
use relift_progress::{Line, Paint, duration, noun};
use relift_stage::{BoxError, Built, Layers, Package, Stage, Toolkit, Ui};

/// The stage of the guest table.
pub const STAGE: Stage = Stage {
    key: "ngp",
    label: "Neo Geo Pocket",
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
            return Err("mods are not supported for Neo Geo Pocket cartridges yet".into());
        }
        build(tk, release, ui)
    },
    run: |tk, _, ui| run(tk, ui),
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
const LAYERS: [&str; 4] = ["core", "cpus/tlcs900h", "guests/ngp", "guests/ngp/run"];

const NGP_LAYERS: Layers = Layers {
    dirs: &LAYERS,
    lifted_inc: &[
        "core/include",
        "cpus/tlcs900h/include",
        "guests/ngp/run/include",
    ],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/tlcs900h/include",
        "cpus/tlcs900h",
        "guests/ngp",
        "guests/ngp/run",
        "guests/ngp/run/include",
    ],
    lifted_opt: "-O1",
    cache: "ngp-runtime",
    ..Layers::BASE
};

/// The extensions of the cartridge images the import takes.
const EXTENSIONS: [&str; 4] = ["ngp", "ngc", "npc", "ngpc"];

/// The largest image: two 16 Mbit chips.
const MAX_IMAGE: u64 = 4 * 1024 * 1024;

/// The flash sizes, in bytes.
const SIZES: [usize; 4] = [0x8_0000, 0x10_0000, 0x20_0000, 0x40_0000];

/// The image padded with erased flash to the next flash size, when it is
/// not one already and fits one.
#[must_use]
pub fn padded(image: &[u8]) -> Vec<u8> {
    let mut v = image.to_vec();
    if let Some(&n) = SIZES.iter().find(|&&n| n >= image.len()) {
        v.resize(n, 0xFF);
    }
    v
}

/// The header of `rom`. An image with one of the usual extensions
/// (`named`) whose license string is not SNK's (homebrew built without it)
/// is read as if it had one; the image itself is left as it is.
fn header_of(rom: &[u8], named: bool) -> Result<Header, relift_ngp_formats::Error> {
    match Header::parse(rom) {
        Err(relift_ngp_formats::Error::BadLicense) if named && rom.len() >= 0x30 => {
            let mut copy = rom.to_vec();
            copy[..28].copy_from_slice(&relift_ngp_formats::header::LICENSED);
            Header::parse(&copy)
        }
        r => r,
    }
}

fn named(path: &Path) -> bool {
    path.extension()
        .and_then(|e| e.to_str())
        .map(str::to_ascii_lowercase)
        .is_some_and(|e| EXTENSIONS.contains(&e.as_str()))
}

/// Whether `path` is a Neo Geo Pocket cartridge image: a file with an SNK
/// license string whose header parses once padded, with one of the usual
/// extensions or not.
#[must_use]
pub fn is_rom(path: &Path) -> bool {
    if !path.is_file() || std::fs::metadata(path).is_ok_and(|m| m.len() > MAX_IMAGE) {
        return false;
    }
    let named = named(path);
    std::fs::read(path).is_ok_and(|rom| {
        let ok = header_of(&padded(&rom), named).is_ok();
        ok && (named || rom.len() >= 0x40)
    })
}

fn quote(s: &str) -> String {
    toml::Value::String(s.into()).to_string()
}

/// `relift import` of the image at `path` into the project in the working
/// directory.
///
/// # Errors
///
/// The image cannot be read or has no cartridge header, or the import
/// directory or `relift.toml` cannot be written.
pub fn import(tk: &mut dyn Toolkit, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    let image = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let rom = padded(&image);
    let header = header_of(&rom, named(path)).map_err(|e| format!("{}: {e}", path.display()))?;
    let out = tk.import_dir(Path::new("."))?;
    std::fs::create_dir_all(&out)?;
    relift_cache::write_if_changed(&out.join(ROM_FILE), &rom)?;
    let source = relift_stage::canonical(path)?;
    let sha = relift_stage::hex(&relift_stage::sha256(&rom));
    let title = if header.title.is_empty() {
        path.file_stem()
            .and_then(|s| s.to_str())
            .unwrap_or("game")
            .to_string()
    } else {
        header.title.clone()
    };
    let color = header.system == System::Color;
    let text = format!(
        "# The project file, written by relift import.\n\n[game]\nguest = \"ngp\"\nconsole = \"{}\"\ntitle = {}\nimport_dir = {}\nrom = {}\nrom_sha256 = \"{sha}\"\n",
        if color { "ngpc" } else { "ngp" },
        quote(&title),
        quote(&out.display().to_string()),
        quote(&source.display().to_string()),
    );
    let wrote = tk.write_stub(Path::new("relift.toml"), &text)?;
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " {title} ({} KiB, {}, entry {:#08x}), into {}{}, {}",
        rom.len() / 1024,
        if color {
            "Neo Geo Pocket Color"
        } else {
            "Neo Geo Pocket"
        },
        header.startup,
        out.display(),
        if wrote { "; wrote relift.toml" } else { "" },
        duration(ui.elapsed())
    )));
    Ok(())
}

struct Project {
    rom: Vec<u8>,
    title: String,
    color: bool,
}

fn check_original(tk: &mut dyn Toolkit) -> Result<(), BoxError> {
    project(tk).map(drop)
}

fn project(tk: &dyn Toolkit) -> Result<Project, BoxError> {
    let t = tk.manifest()?;
    let g = t.get("game").ok_or("relift.toml has no [game]")?;
    let s = |k: &str| g.get(k).and_then(|v| v.as_str()).map(String::from);
    let mut input = tk.cartridge(g, ROM_FILE, None)?;
    if input.selected {
        input.bytes = padded(&input.bytes);
    }
    tk.verify(&input, &input.bytes)?;
    let rom = input.bytes;
    header_of(&rom, true).map_err(|e| format!("game.rom: {e}"))?;
    let color = match s("console").as_deref() {
        Some("ngp") => false,
        Some("ngpc") | None => true,
        Some(o) => return Err(format!("relift.toml: console {o:?} is not ngp or ngpc").into()),
    };
    Ok(Project {
        rom,
        title: s("title").unwrap_or_default(),
        color,
    })
}

/// The instructions discovery finds in `rom`, and the report.
#[must_use]
pub fn discover(rom: &[u8]) -> (program::Code, relift_ngp_analyze::Report) {
    let report = relift_ngp_analyze::analyze(rom, relift_ngp_analyze::Config::default());
    (report.instructions.clone(), report)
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
        "relift build: {name} ({}, {} KiB, {})",
        p.title,
        p.rom.len() / 1024,
        tk.cross_name().map_or_else(
            || format!("{}-{}", std::env::consts::OS, std::env::consts::ARCH),
            str::to_string
        )
    ));
    let row = ui.row("rom");
    ui.begin(row, "lift");
    let (code, report) = discover(&p.rom);
    let lifted = program::lift(&p.rom, &code, relift_stage::sha256(&p.rom));
    let mut files = Vec::new();
    for u in std::iter::once(&lifted.entries).chain(&lifted.units) {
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
            "{:06x}  {:?}  {}\n",
            u.at.addr, u.at.src, u.failure.message
        ));
    }
    relift_cache::write_if_changed(&out.join("unlifted.txt"), list.as_bytes())?;
    let mut misses = String::new();
    if report.stats.truncated {
        misses.push_str("discovery stopped at its step budget\n");
    }
    for (l, kinds) in &report.unresolved {
        misses.push_str(&format!("{:06x}  {:?}  {kinds:?}\n", l.addr, l.src));
    }
    relift_cache::write_if_changed(&out.join("unresolved.txt"), misses.as_bytes())?;
    ui.done(
        row,
        Line::new().text(format!(
            "{} in {}, {} RAM groups, {} user vectors, {} not lifted, {} unresolved",
            noun(code.len() as u64, "instruction"),
            noun(lifted.units.len() as u64, "unit"),
            lifted.ram_groups.len(),
            report.vectors.len(),
            lifted.unlifted.len(),
            report.unresolved.len()
        )),
    );
    let prog_desc = program::Program {
        title: &p.title,
        color: p.color,
        entry: tk.entry(),
    };
    relift_cache::write_if_changed(&cdir.join("rom.bin"), &p.rom)?;
    let mut prog = Vec::new();
    for (n, text) in [
        ("rom.c", program::rom_c(&p.rom)),
        ("program.c", program::program_c(&prog_desc, &lifted)),
    ] {
        let path = cdir.join(n);
        relift_cache::write_if_changed(&path, text.as_bytes())?;
        prog.push(path);
    }
    let platform = if p.color { "ngpc" } else { "ngp" };
    let game_settings = tk.game_settings()?;
    let mut doc = tk.document(
        &p.title,
        platform,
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
    let screenfx_llvm = tk.compile((&out, &cdir), (&files, &prog), &NGP_LAYERS, release, ui)?;
    let exe = out.join(tk.program());
    ui.summary(&Line::new().paint(Paint::Green, "built").text(format!(
        " {} units, {} instructions not lifted, {} transfers unresolved, {} in all",
        lifted.units.len(),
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

/// `relift run`: builds, then runs the program. Returns the exit code.
///
/// # Errors
///
/// As [`build`], or the program cannot start.
pub fn run(tk: &mut dyn Toolkit, ui: &mut Ui) -> Result<i32, BoxError> {
    let built = build(tk, false, ui)?;
    let status = relift_proc::command(&built.exe).status()?;
    Ok(status.code().unwrap_or(128))
}

#[cfg(test)]
mod tests {
    #[test]
    fn an_odd_sized_image_is_padded_with_erased_flash_to_a_flash_size() {
        let p = super::padded(&[1, 2, 3]);
        assert_eq!(p.len(), 0x8_0000);
        assert_eq!(&p[..4], &[1, 2, 3, 0xFF]);
        assert_eq!(super::padded(&vec![0; 0x10_0000]).len(), 0x10_0000);
        assert_eq!(super::padded(&vec![0; 0x8_0001]).len(), 0x10_0000);
    }

    #[test]
    fn a_named_image_without_the_snk_license_string_still_has_a_header() {
        let mut rom = super::padded(&[0u8; 0x40]);
        rom[0x1C..0x20].copy_from_slice(&0x20_0040u32.to_le_bytes());
        rom[0x23] = 0x10;
        assert!(super::Header::parse(&rom).is_err());
        let h = super::header_of(&rom, true).expect("a header");
        assert_eq!(h.startup, 0x20_0040);
        assert!(super::header_of(&rom, false).is_err());
        assert_eq!(rom[0], 0, "the image is left as it is");
    }
}
