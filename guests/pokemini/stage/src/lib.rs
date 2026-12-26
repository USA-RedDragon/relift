//! The Pokémon Mini stage: `relift import` of a `.min` cartridge image,
//! `relift build` of a native program from it, and `relift run`.
//!
//! The import checks the image's header (`relift-pokemini-formats`: the
//! maker string, a size the 21-bit cartridge bus takes), copies it into
//! the project's import directory and writes `relift.toml` with
//! `guest = "pokemini"` and the header's title. relift ships no BIOS: the
//! runtime's Pokémon Mini layer does what it does in C. The build
//! discovers the cartridge's code from its vector slots
//! (`relift-pokemini-analyze`); a transfer discovery leaves open stops the
//! build with the stop report, also written to `unresolved.txt`, since
//! nothing is ever interpreted. It then lifts the code (`relift-pokemini`)
//! and links it with the runtime's core, S1C88 and Pokémon Mini layers and
//! the run layer `runtime/guests/pokemini/run`.

use std::path::{Path, PathBuf};

use relift_pokemini::frontend::code;
use relift_pokemini::program;
use relift_pokemini_analyze::Config;
use relift_pokemini_formats::Header;
use relift_progress::{Line, Paint, duration, noun};
use relift_stage::{BoxError, Built, Layers, Package, Stage, Toolkit, Ui};

/// The stage of the guest table.
pub const STAGE: Stage = Stage {
    key: "pokemini",
    label: "Pokémon Mini",
    input: "a .min cartridge image",
    dev_build: true,
    package: Package::Always,
    sysroot: false,
    commands: false,
    companion: false,
    is_input: is_rom,
    import: |tk, p, _, ui| import(tk, p, ui),
    build: |tk, mods, release, ui| {
        if !mods.is_empty() {
            return Err("mods are not supported for Pokémon Mini cartridges yet".into());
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
const ROM_FILE: &str = "rom.min";

/// The runtime directories the program compiles, below the runtime root.
const LAYERS: [&str; 4] = [
    "core",
    "cpus/s1c88",
    "guests/pokemini",
    "guests/pokemini/run",
];

const POKEMINI_LAYERS: Layers = Layers {
    dirs: &LAYERS,
    lifted_inc: &["core/include", "cpus/s1c88/include"],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/s1c88/include",
        "cpus/s1c88",
        "guests/pokemini",
        "guests/pokemini/run",
    ],
    lifted_opt: "-O1",
    cache: "pokemini-runtime",
    ..Layers::BASE
};

/// The extension of the cartridge images the import takes on its own.
const EXTENSION: &str = "min";

/// The most bytes the cartridge bus reaches.
const MAX_LEN: u64 = 0x20_0000;

/// Whether `path` is a Pokémon Mini cartridge image: a `.min` file whose
/// header the format reads.
#[must_use]
pub fn is_rom(path: &Path) -> bool {
    let named = path
        .extension()
        .and_then(|e| e.to_str())
        .is_some_and(|e| e.eq_ignore_ascii_case(EXTENSION));
    named
        && std::fs::metadata(path).is_ok_and(|m| m.len() <= MAX_LEN)
        && std::fs::read(path).is_ok_and(|rom| Header::parse(&rom).is_ok())
}

fn quote(s: &str) -> String {
    toml::Value::String(s.into()).to_string()
}

/// `relift import` of the image at `path` into the project in the working
/// directory.
///
/// # Errors
///
/// The image cannot be read or its header is not a Pokémon Mini one, or
/// the import directory or `relift.toml` cannot be written.
pub fn import(tk: &mut dyn Toolkit, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    let rom = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let header = Header::parse(&rom).map_err(|e| format!("{}: {e}", path.display()))?;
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
    let text = format!(
        "# The project file, written by relift import.\n# relift ships no BIOS: the runtime does what it does.\n\n[game]\nguest = \"pokemini\"\ntitle = {}\nimport_dir = {}\nrom = {}\nrom_sha256 = \"{sha}\"\n",
        quote(&title),
        quote(&out.display().to_string()),
        quote(&source.display().to_string()),
    );
    let wrote = tk.write_stub(Path::new("relift.toml"), &text)?;
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " {title} ({} bytes, code {:?}), into {}{}, {}",
        rom.len(),
        header.code,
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
    let header = Header::parse(&rom).map_err(|e| format!("game.rom: {e}"))?;
    Ok(Project {
        rom,
        title: g
            .get("title")
            .and_then(|v| v.as_str())
            .map_or(header.title, str::to_string),
    })
}

/// The stop report of a discovery: one line per open transfer, and the
/// budget when it ran out. Empty when the build may go on.
#[must_use]
pub fn stops(report: &relift_pokemini_analyze::Report) -> String {
    report.stop_report()
}

/// `relift build` of the project in the working directory, for this host
/// or the toolkit's cross target; a `release` build for this host takes
/// the release compiler.
///
/// # Errors
///
/// No import, a transfer discovery leaves open (the stop report), a
/// target whose tools are missing, or a failed compile or link.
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
        "relift build: {name} ({}, {} bytes, {})",
        p.title,
        p.rom.len(),
        tk.cross_name().map_or_else(
            || format!("{}-{}", std::env::consts::OS, std::env::consts::ARCH),
            str::to_string
        )
    ));
    let row = ui.row("code");
    ui.begin(row, "lift");
    let report = relift_pokemini_analyze::analyze(&p.rom, Config::default());
    let misses = stops(&report);
    relift_cache::write_if_changed(&out.join("unresolved.txt"), misses.as_bytes())?;
    if !misses.is_empty() {
        return Err(format!(
            "discovery incomplete ({} open sites); nothing is interpreted, so the build stops (written to {}):\n{misses}",
            report.unresolved.len(),
            out.join("unresolved.txt").display()
        )
        .into());
    }
    let lifted = program::lift(&p.rom, &code(&report), relift_stage::sha256(&p.rom));
    let mut files = Vec::new();
    for u in [&lifted.entries, &lifted.cart]
        .into_iter()
        .chain(&lifted.rams)
    {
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
        list.push_str(&format!("{:06x}  {}\n", u.at.addr, u.failure.message));
    }
    relift_cache::write_if_changed(&out.join("unlifted.txt"), list.as_bytes())?;
    let banks: std::collections::BTreeSet<u8> = report.blocks().iter().map(|(_, b)| *b).collect();
    ui.done(
        row,
        Line::new().text(format!(
            "{}, {} banks, {} RAM groups, {} not lifted",
            noun(report.instructions.len() as u64, "instruction"),
            banks.len(),
            lifted.ram_groups.len(),
            lifted.unlifted.len(),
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
        "pokemini",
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
    let screenfx_llvm = tk.compile(
        (&out, &cdir),
        (&files, &prog),
        &POKEMINI_LAYERS,
        release,
        ui,
    )?;
    let exe = out.join(tk.program());
    ui.summary(&Line::new().paint(Paint::Green, "built").text(format!(
        " {} instructions, {} not lifted, {} in all",
        report.instructions.len(),
        lifted.unlifted.len(),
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
    use relift_pokemini_analyze::{Config, analyze, slot};
    use relift_pokemini_formats::synth::{Spec, jump, rom};

    fn dir(name: &str) -> std::path::PathBuf {
        let d = std::env::temp_dir().join(format!("relift-pm-{name}-{}", std::process::id()));
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn a_min_file_with_a_header_is_an_input() {
        let d = dir("input");
        let good = d.join("a.min");
        relift_cache::write_if_changed(&good, &rom(&Spec::default())).unwrap();
        let short = d.join("b.min");
        relift_cache::write_if_changed(&short, &[0u8; 0x2000]).unwrap();
        let unmarked = d.join("c.min");
        relift_cache::write_if_changed(
            &unmarked,
            &rom(&Spec {
                no_maker: true,
                ..Spec::default()
            }),
        )
        .unwrap();
        let other = d.join("d.bin");
        relift_cache::write_if_changed(&other, &rom(&Spec::default())).unwrap();
        assert!(super::is_rom(&good));
        assert!(!super::is_rom(&short));
        assert!(!super::is_rom(&unmarked));
        assert!(!super::is_rom(&other));
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn a_miss_is_a_stop_and_a_clean_cartridge_has_none() {
        let mut v = vec![[0xFF; 6]; 27];
        v[0] = jump(slot(0), 0x2200);
        let mut r = rom(&Spec {
            len: 128 * 1024,
            vectors: Some(v.clone()),
            ..Spec::default()
        });
        r[0x2200..0x2202].copy_from_slice(&[0xF1, 0xFF]);
        assert_eq!(super::stops(&analyze(&r, Config::default())), "");
        r[0x2200] = 0xF4;
        let s = super::stops(&analyze(&r, Config::default()));
        assert!(s.contains("miss 002200"), "{s}");
    }

    #[test]
    fn truncation_stops_the_build_even_without_an_open_site() {
        let mut vectors = vec![[0xFF; 6]; 27];
        vectors[0] = jump(slot(0), 0x2200);
        let mut image = rom(&Spec {
            vectors: Some(vectors),
            ..Spec::default()
        });
        image[0x2200..0x2202].copy_from_slice(&[0xF1, 0xFF]);
        for (config, reason) in [
            (
                Config {
                    budget: 0,
                    ..Config::default()
                },
                "step budget",
            ),
            (
                Config {
                    rounds: 0,
                    ..Config::default()
                },
                "round limit",
            ),
        ] {
            let report = analyze(&image, config);
            assert!(report.unresolved.is_empty());
            assert!(super::stops(&report).contains(reason));
        }
    }

    #[test]
    fn the_stage_is_the_pokemini_guest() {
        assert_eq!(super::STAGE.key, "pokemini");
        assert!(super::LAYERS.contains(&"guests/pokemini/run"));
    }
}
