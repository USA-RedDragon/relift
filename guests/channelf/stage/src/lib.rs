//! The Fairchild Channel F stage: `relift import` of a cartridge image,
//! `relift build` of a native program from it, and `relift run`.
//!
//! An image has no header (`relift-channelf-formats`): the board comes from
//! its size, or from `--board`-style override `board = "NAME"` in `[game]`
//! of `relift.toml`. The import copies the image into the project's import
//! directory and writes `relift.toml` with `guest = "channelf"`. relift
//! uses its own BIOS by default. `bios = "FILE"` in `[game]` overrides it
//! with one or both 1 KiB PSUs, copied into the import directory as
//! `bios.bin`. `bios_sha256` optionally pins the selected image.
//! The build discovers the code of the BIOS and cartridge as
//! one 64 KiB space (`relift-channelf-analyze`), lifts it
//! (`relift-channelf`) and links it with the runtime's core, F8 and Channel
//! F layers. Discovery misses are written to `unresolved.txt`; the program
//! stops with a report if it reaches one, never interprets.

use std::path::{Path, PathBuf};

use relift_channelf::program;
use relift_channelf_analyze::{Config, Image};
use relift_channelf_formats::{Bios, Board, Cartridge};
use relift_progress::{Line, Paint, duration, noun};
use relift_stage::{BoxError, Built, Layers, Package, Stage, Toolkit, Ui};

/// The stage of the guest table.
pub const STAGE: Stage = Stage {
    key: "channelf",
    label: "Channel F",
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
            return Err("mods are not supported for Channel F cartridges yet".into());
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
const LAYERS: [&str; 4] = ["core", "cpus/f8", "guests/channelf", "guests/channelf/run"];

const CHANNELF_LAYERS: Layers = Layers {
    dirs: &LAYERS,
    lifted_inc: &["core/include", "cpus/f8/include"],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/f8/include",
        "cpus/f8",
        "guests/channelf",
        "guests/channelf/run",
    ],
    lifted_opt: "-O1",
    cache: "channelf-runtime",
    ..Layers::BASE
};

/// The extension of the cartridge images the import takes on its own.
const EXTENSION: &str = "chf";

/// The byte the BIOS looks for at `0x0800`.
pub const CART_MARK: u8 = 0x55;

/// Whether `path` is a Channel F cartridge image: a `.chf` file that starts
/// with the byte the BIOS checks and whose size a board takes.
#[must_use]
pub fn is_rom(path: &Path) -> bool {
    let named = path
        .extension()
        .and_then(|e| e.to_str())
        .is_some_and(|e| e.eq_ignore_ascii_case(EXTENSION));
    named
        && std::fs::metadata(path).is_ok_and(|m| m.len() <= 0x4_0000)
        && std::fs::read(path).is_ok_and(|rom| {
            rom.first() == Some(&CART_MARK) && Cartridge::parse(&rom, None).is_ok()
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
/// The image cannot be read or no board takes it, or the import directory
/// or `relift.toml` cannot be written.
pub fn import(tk: &mut dyn Toolkit, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    let rom = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let cart = Cartridge::parse(&rom, None).map_err(|e| format!("{}: {e}", path.display()))?;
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
    let board = cart.decision.board.name();
    let text = format!(
        "# The project file, written by relift import.\n# To override relift's BIOS, set bios to one PSU ROM or both concatenated.\n\n[game]\nguest = \"channelf\"\ntitle = {}\nimport_dir = {}\nrom = {}\nrom_sha256 = \"{sha}\"\nboard = \"{board}\"\n",
        quote(&title),
        quote(&out.display().to_string()),
        quote(&source.display().to_string()),
    );
    let wrote = tk.write_stub(Path::new("relift.toml"), &text)?;
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " {title} ({} bytes, board {board}{}), into {}{}, {}",
        rom.len(),
        if cart.decision.ambiguous {
            "; a 2102 board needs board = \"ram2102-20\" or \"ram2102-24\""
        } else {
            ""
        },
        out.display(),
        if wrote { "; wrote relift.toml" } else { "" },
        duration(ui.elapsed())
    )));
    Ok(())
}

struct Project {
    rom: Vec<u8>,
    bios: Vec<u8>,
    board: Board,
    pal: bool,
    title: String,
}

fn check_original(tk: &mut dyn Toolkit) -> Result<(), BoxError> {
    project(tk).map(drop)
}

fn import_dir(g: &toml::Value) -> Result<PathBuf, BoxError> {
    Ok(g.get("import_dir")
        .and_then(toml::Value::as_str)
        .map(PathBuf::from)
        .ok_or("relift.toml has no game.import_dir")?)
}

fn check_pin(g: &toml::Value, bytes: &[u8]) -> Result<(), BoxError> {
    if let Some(value) = g.get("bios_sha256") {
        let pin = value
            .as_str()
            .ok_or("relift.toml: game.bios_sha256 must be a string")?;
        if !pin.eq_ignore_ascii_case(&relift_stage::hex(&relift_stage::sha256(bytes))) {
            return Err("relift.toml: selected BIOS does not match game.bios_sha256".into());
        }
    }
    Ok(())
}

fn read_bios(bound: Option<&Path>, g: &toml::Value, dir: &Path) -> Result<Vec<u8>, BoxError> {
    let file = relift_stage::system_file_with_checked(bound, g, dir, "bios", |bytes, path| {
        Bios::check(bytes)
            .map(drop)
            .map_err(|e| format!("relift.toml: game.bios {}: {e}", path.display()).into())
    })?;
    let Some((file, ())) = file else {
        let image = relift_channelf_bios::IMAGE;
        check_pin(g, image)?;
        return Ok(image.to_vec());
    };
    let mut full = file.bytes;
    full.resize(relift_channelf_analyze::BIOS_LEN, 0xFF);
    Ok(full)
}

fn project(tk: &dyn Toolkit) -> Result<Project, BoxError> {
    let t = tk.manifest()?;
    let g = t.get("game").ok_or("relift.toml has no [game]")?;
    let s = |k: &str| g.get(k).and_then(|v| v.as_str()).map(String::from);
    let input = tk.cartridge(g, ROM_FILE, None)?;
    tk.verify(&input, &input.bytes)?;
    let rom = input.bytes;
    let cart =
        Cartridge::parse(&rom, s("board").as_deref()).map_err(|e| format!("game.rom: {e}"))?;
    let pal = match s("region").as_deref() {
        None | Some("ntsc") => false,
        Some("pal") => true,
        Some(o) => return Err(format!("relift.toml: region {o:?} is not ntsc or pal").into()),
    };
    let bios = read_bios(tk.system_file("bios").as_deref(), g, &import_dir(g)?)?;
    Ok(Project {
        rom,
        bios,
        board: cart.decision.board,
        pal,
        title: s("title").unwrap_or_default(),
    })
}

/// `relift build` of the project in the working directory, for this host
/// or the toolkit's cross target; a `release` build for this host takes
/// the release compiler.
///
/// # Errors
///
/// No import, an invalid BIOS override or pin, missing target tools, or a failed
/// compile or link.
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
        "relift build: {name} ({}, {} bytes, board {}, {})",
        p.title,
        p.rom.len(),
        p.board.name(),
        tk.cross_name().map_or_else(
            || format!("{}-{}", std::env::consts::OS, std::env::consts::ARCH),
            str::to_string
        )
    ));
    let row = ui.row("code");
    ui.begin(row, "lift");
    let img = Image::new(Some(&p.bios), &p.rom, p.board);
    let report = relift_channelf_analyze::analyze(&img, &[], Config::default());
    let mut id_bytes = p.bios.clone();
    id_bytes.extend_from_slice(&p.rom);
    let lifted = program::lift(
        &img,
        &report.code,
        &report.switches,
        relift_stage::sha256(&id_bytes),
    );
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
            "{}{:04x}  {}\n",
            source_prefix(u.at.src),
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
        misses.push_str(&format!(
            "{}{:04x}  {kinds:?}\n",
            source_prefix(a.src),
            a.addr
        ));
    }
    relift_cache::write_if_changed(&out.join("unresolved.txt"), misses.as_bytes())?;
    let mut guessed = String::new();
    for (a, kinds) in &report.guessed {
        guessed.push_str(&format!(
            "{}{:04x}  {kinds:?}\n",
            source_prefix(a.src),
            a.addr
        ));
    }
    relift_cache::write_if_changed(&out.join("assumed.txt"), guessed.as_bytes())?;
    ui.done(
        row,
        Line::new().text(format!(
            "{}, {} interrupt vectors, {} banks, {} not lifted, {} unresolved",
            noun(report.code.len() as u64, "instruction"),
            report.vectors.len(),
            report.banks.len(),
            lifted.unlifted.len(),
            report.unresolved.len()
        )),
    );
    let desc = program::Program {
        title: &p.title,
        board: p.board,
        pal: p.pal,
        entry: tk.entry(),
    };
    relift_cache::write_if_changed(&cdir.join("rom.bin"), &p.rom)?;
    relift_cache::write_if_changed(&cdir.join("bios.bin"), &p.bios)?;
    let mut prog = Vec::new();
    for (n, text) in [
        ("rom.c", program::rom_c(&p.bios, &p.rom)),
        ("program.c", program::program_c(&desc, &lifted)),
    ] {
        let path = cdir.join(n);
        relift_cache::write_if_changed(&path, text.as_bytes())?;
        prog.push(path);
    }
    let game_settings = tk.game_settings()?;
    let mut doc = tk.document(
        &p.title,
        "channelf",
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
        &CHANNELF_LAYERS,
        release,
        ui,
    )?;
    let exe = out.join(tk.program());
    ui.summary(&Line::new().paint(Paint::Green, "built").text(format!(
        " {} instructions, {} not lifted, {} transfers unresolved, {} in all",
        report.code.len(),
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

fn source_prefix(src: relift_channelf_analyze::Source) -> String {
    if src == relift_channelf_analyze::FIXED_SOURCE {
        String::new()
    } else {
        format!("bank{src}:")
    }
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
    fn override_rejects_a_malformed_pin_before_reading() {
        let game = toml::Value::Table(
            "guest = 'channelf'\nbios = '.'\nbios_sha256 = 'invalid'"
                .parse()
                .unwrap(),
        );
        let error = super::read_bios(None, &game, super::Path::new(""))
            .unwrap_err()
            .to_string();
        assert!(error.contains("game.bios_sha256"), "{error}");
        assert!(error.contains("64 hex digits"), "{error}");
    }

    #[test]
    fn default_bios_neither_reads_nor_replaces_a_staged_override() {
        let dir = std::env::temp_dir().join(format!("relift-chf-bios-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let mut game = toml::Value::Table("guest = 'channelf'".parse().unwrap());
        let set = |g: &mut toml::Value, key: &str, value| {
            g.as_table_mut().unwrap().insert(key.into(), value);
        };
        let default = super::read_bios(None, &game, &dir).unwrap();
        let staged = dir.join("bios.bin");
        assert!(!staged.exists());
        let pin = |b: &[u8]| relift_stage::hex(&relift_stage::sha256(b)).to_uppercase();
        set(&mut game, "bios_sha256", pin(&default).into());
        assert_eq!(super::read_bios(None, &game, &dir).unwrap(), default);
        let source = dir.join("first.bin");
        let first = [0x55; 1024];
        set(&mut game, "bios", source.display().to_string().into());
        relift_cache::write_if_changed(&source, &first).unwrap();
        assert!(super::read_bios(None, &game, &dir).is_err());
        assert!(!staged.exists());
        game["bios_sha256"] = pin(&first).into();
        let full = super::read_bios(None, &game, &dir).unwrap();
        assert_eq!(full[..1024], first);
        assert_eq!(full[1024..], [0xFF; 1024]);
        std::fs::remove_file(&source).unwrap();
        assert_eq!(super::read_bios(None, &game, &dir).unwrap(), full);
        game.as_table_mut().unwrap().remove("bios");
        assert!(super::read_bios(None, &game, &dir).is_err());
        relift_cache::write_if_changed(&source, &first).unwrap();
        assert_eq!(super::read_bios(Some(&source), &game, &dir).unwrap(), full);
        game["bios_sha256"] = false.into();
        assert!(super::read_bios(None, &game, &dir).is_err());
        game.as_table_mut().unwrap().remove("bios_sha256");
        assert_eq!(super::read_bios(None, &game, &dir).unwrap(), default);
        assert_eq!(std::fs::read(staged).unwrap(), first);
        for value in [toml::Value::from(false), toml::Value::from("")] {
            set(&mut game, "bios", value);
            assert!(super::read_bios(None, &game, &dir).is_err());
        }
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn a_chf_file_with_the_cartridge_mark_is_an_input() {
        let dir = std::env::temp_dir().join(format!("relift-chf-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let good = dir.join("a.chf");
        let mut rom = vec![0u8; 0x800];
        rom[0] = super::CART_MARK;
        relift_cache::write_if_changed(&good, &rom).unwrap();
        let bad = dir.join("b.chf");
        rom[0] = 0;
        relift_cache::write_if_changed(&bad, &rom).unwrap();
        let other = dir.join("c.bin");
        rom[0] = super::CART_MARK;
        relift_cache::write_if_changed(&other, &rom).unwrap();
        assert!(super::is_rom(&good));
        assert!(!super::is_rom(&bad));
        assert!(!super::is_rom(&other));
        std::fs::remove_dir_all(&dir).unwrap();
    }
}
