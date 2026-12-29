//! The Master System, Game Gear and SG-1000 stage: `relift import` of a cartridge
//! ROM, `relift build` of a native program from it, and `relift run`.
//!
//! The import copies the ROM (less a copier header) into the project's
//! import directory and writes `relift.toml` with `guest = "sms"` and the
//! console. The build lifts the ROM's code into one unit per bank and slot
//! and one per group of code in RAM (`relift-sms`) and links it with the
//! runtime's core, Z80 and SMS layers. Discovery starts from reset and
//! follows interrupt edges. A project may supplement it with an ares trace.
//!
//! A ColecoVision cartridge (`console = "cv"`) also runs a BIOS: the free
//! ColecoJam BIOS relift ships ([`relift_sms_formats::bios`]), or the image
//! `bios = "FILE"` in `[game]` of `relift.toml` names (a path relative to
//! the project directory). Discovery starts at the BIOS's reset and the BIOS
//! is lifted with the cartridge; the program carries the image, and the
//! build output and `--relift-info` say which BIOS it is.
//!
//! An MSX1 cartridge (`console = "msx1"`: a `.rom`, `.mx1` or `.mx2` image
//! with an `AB` header) runs the same way on the C-BIOS MSX1 main ROM relift
//! ships, or on the 32 KiB image `game.bios` names. Discovery starts at the
//! BIOS's reset and follows it into the cartridge's INIT; the cartridge's
//! code is lifted per 8 KiB unit as the mapper shows it. `game.m1_wait =
//! false` leaves out the MSX1's M1 wait state, as the ares oracle does.

use std::path::{Path, PathBuf};

use relift_info::{Apply, Setting, SettingKind, SettingUi};
use relift_progress::{Line, Paint, duration, noun};
use relift_sms::frontend::UnitTag;
use relift_sms::program::{self, Console, Region};
use relift_sms_formats::{Cartridge, System, SystemSource, banks};

use relift_stage::{
    BoxError, Built, HookCpu, Layers, Package, Stage, Toolkit, Ui, WasiHost, WasiRuntime,
};

/// The standalone Master System's player-selectable video chip.
#[must_use]
pub fn video_chip_setting() -> Setting {
    Setting {
        key: "sms.video_chip".into(),
        label: "Video chip".into(),
        description: "Applies to this game. Takes effect next start.".into(),
        apply: Apply::Start,
        default: serde_json::json!("later"),
        kind: SettingKind::Enum {
            choices: ["later", "original"].map(String::from).into(),
        },
        ui: SettingUi {
            choice_labels: ["Later Master System", "Original Master System"]
                .map(String::from)
                .into(),
            choice_help: [
                "315-5246 · Standard colors and sprite behavior.",
                "315-5124 · Brighter dark blues. Some games draw sprites and backgrounds differently.",
            ]
            .map(String::from)
            .into(),
            page: "Graphics".into(),
            order: -100,
            game_only: true,
            ..SettingUi::default()
        },
    }
}

/// The stage of the guest table.
pub const STAGE: Stage = Stage {
    key: "sms",
    label: "Master System",
    input: "a cartridge ROM",
    dev_build: true,
    package: Package::Always,
    sysroot: false,
    commands: false,
    companion: false,
    is_input: is_rom,
    import: |tk, p, _, ui| import(tk, p, ui),
    build,
    run: |tk, _, ui| run(tk, ui),
    check_original: Some(|tk| project(tk).map(drop)),
    wasi: Some(&WASI_RUNTIME),
    wasi_command: false,
    root_module: None,
    rom_patches: None,
    runtime_settings: Some(|_| vec![video_chip_setting()]),
    learned_file: None,
    rom_len: None,
    system_data: None,
    program_check: None,
    mod_includes: Some(SMS_LAYERS.lifted_inc),
};

/// The ordinary stage and its import stage for a cartridge routed from a Genesis slot.
pub const IMPORT_VARIANT: (&Stage, &Stage) = (&STAGE, &GENESIS_SLOT);

const GENESIS_SLOT: Stage = Stage {
    import: |tk, p, _, ui| import_cartridge(tk, p, true, ui),
    ..STAGE
};

/// The ROM's file name in the import directory.
const ROM_FILE: &str = "rom.bin";

/// The runtime directories the program compiles, below the runtime root.
const LAYERS: [&str; 5] = [
    "core",
    "cpus/z80",
    "guests/sms",
    "guests/sms/run",
    "third_party/emu2149",
];

use relift_sms::LIFTED_OPT;

const SMS_LAYERS: Layers = Layers {
    dirs: &LAYERS,
    files: &["guests/genesis/run/ports_gen.c"],
    lifted_inc: &["core/include", "cpus/z80/include", "guests/sms/run/include"],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/z80/include",
        "cpus/z80",
        "guests/sms",
        "guests/sms/run",
        "guests/sms/run/include",
        "third_party/emu2149",
    ],
    lifted_opt: LIFTED_OPT,
    cache: "sms-runtime",
    ..Layers::BASE
};

/// The extensions of the cartridge images the import takes.
const EXTENSIONS: [&str; 9] = ["sms", "gg", "sg", "sc", "col", "cv", "rom", "mx1", "mx2"];

/// The largest image a cartridge parses from (the ROM and a copier header):
/// a larger file is not read to check, so a many-GB game dump is not loaded
/// into memory.
const MAX_IMAGE: u64 = (banks::MAX_ROM + banks::COPIER_HEADER) as u64;

/// Whether `path` is a Master System, Game Gear or SG-1000 cartridge image:
/// a `.sms`, `.gg`, `.sg` or `.sc` file whose layout the formats crate
/// takes, or any file with a `TMR SEGA` header.
#[must_use]
pub fn is_rom(path: &Path) -> bool {
    if !path.is_file() || std::fs::metadata(path).is_ok_and(|m| m.len() > MAX_IMAGE) {
        return false;
    }
    let ext = path
        .extension()
        .and_then(|e| e.to_str())
        .map(str::to_ascii_lowercase);
    let named = ext.as_deref().is_some_and(|e| EXTENSIONS.contains(&e));
    std::fs::read(path).is_ok_and(|rom| {
        Cartridge::parse(&rom, ext.as_deref()).is_ok_and(|c| named || c.header.is_some())
    })
}

fn quote(s: &str) -> String {
    toml::Value::String(s.into()).to_string()
}

/// The console of a cartridge: a Game Gear cartridge runs as a Game Gear,
/// every other as a Master System.
fn console_of(c: &Cartridge) -> &'static str {
    match c.system {
        Some((System::Gg, _)) => "gg",
        Some((System::Sg1000, _)) => "sg",
        Some((System::Coleco, _)) => "cv",
        Some((System::Msx1, _)) => "msx1",
        _ => "sms",
    }
}

fn valid_genesis_slot_cart(c: &Cartridge) -> bool {
    c.system == Some((System::Sms, SystemSource::Header)) && c.layout.rom_start() == 0
}

/// `relift import` of the ROM at `path` into the project in the working
/// directory.
///
/// # Errors
///
/// The ROM cannot be read or its layout is not a cartridge's, or the
/// import directory or `relift.toml` cannot be written.
pub fn import(tk: &mut dyn Toolkit, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    import_cartridge(tk, path, false, ui)
}

fn import_cartridge(
    tk: &mut dyn Toolkit,
    path: &Path,
    genesis_slot: bool,
    ui: &mut Ui,
) -> Result<(), BoxError> {
    use std::io::Read;

    let mut image = Vec::new();
    std::fs::File::open(path)
        .map_err(|e| format!("{}: {e}", path.display()))?
        .take(MAX_IMAGE + 1)
        .read_to_end(&mut image)?;
    let ext = path.extension().and_then(|e| e.to_str());
    let cart = Cartridge::parse(&image, ext).map_err(|e| format!("{}: {e}", path.display()))?;
    let manifest = Path::new("relift.toml");
    if genesis_slot {
        if !valid_genesis_slot_cart(&cart) || ext.is_some_and(|e| e.eq_ignore_ascii_case("smd")) {
            return Err("Genesis /M3 low requires a raw Master System cartridge".into());
        }
        if manifest.try_exists()? && tk.merged(manifest)?.contains_key("game") {
            return Err(
                "Genesis /M3 cartridge import requires a project without a [game] table".into(),
            );
        }
    }
    let rom = &image[cart.layout.rom_start()..];
    let out = tk.import_dir(Path::new("."))?;
    std::fs::create_dir_all(&out)?;
    relift_cache::write_if_changed(&out.join(ROM_FILE), rom)?;
    let source = relift_stage::canonical(path)?;
    let sha = relift_stage::hex(&relift_stage::sha256(rom));
    let title = path
        .file_stem()
        .and_then(|s| s.to_str())
        .unwrap_or("game")
        .to_string();
    let console = console_of(&cart);
    let board = if genesis_slot {
        "board = \"genesis\"\n"
    } else {
        ""
    };
    let text = format!(
        "# The project file, written by relift import.\n\n[game]\nguest = \"sms\"\nconsole = \"{console}\"\n{board}region = \"ntsc-u\"\nmapper = \"{}\"\ncopier_header = {}\ntitle = {}\nimport_dir = {}\nrom = {}\nrom_sha256 = \"{sha}\"\n",
        cart.mapper.kind.name(),
        cart.layout.rom_start(),
        quote(&title),
        quote(&out.display().to_string()),
        quote(&source.display().to_string()),
    );
    let wrote = tk.write_stub(manifest, &text)?;
    stage_named_bios(tk, manifest, &out)?;
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " {title} ({} bytes, {}, {} mapper), into {}{}, {}",
        rom.len(),
        console_name(console),
        cart.mapper.kind.name(),
        out.display(),
        if wrote { "; wrote relift.toml" } else { "" },
        duration(ui.elapsed())
    )));
    Ok(())
}

/// The console's name for people.
fn console_name(console: &str) -> &'static str {
    match console {
        "gg" => "Game Gear",
        "sg" => "SG-1000",
        "cv" => "ColecoVision",
        "msx1" => "MSX1",
        _ => "Master System",
    }
}

/// The project's ROM and settings: the ROM bytes, the title, the console,
/// the region and the mapper.
struct Project {
    rom: Vec<u8>,
    title: String,
    console: Console,
    region: Region,
    mapper: program::Mapper,
    copier_header: u32,
    exec_trace: Option<PathBuf>,
    bios: Option<Bios>,
    m1_wait: bool,
    genesis_slot: bool,
}

/// The BIOS a build lifts and carries.
struct Bios {
    bytes: Vec<u8>,
    origin: BiosOrigin,
    /// The SHA-256 to write to `game.bios_sha256`, when the project names a BIOS and has no pin yet.
    record: Option<String>,
}

/// Where a build's BIOS came from.
enum BiosOrigin {
    /// The free image relift ships for the console.
    Default(&'static relift_sms_formats::bios::Image),
    /// The image `game.bios` names.
    Project(PathBuf),
}

impl Bios {
    /// The BIOS for people: its name, its license and where it came from.
    fn describe(&self) -> String {
        match &self.origin {
            BiosOrigin::Default(image) => format!("{} ({}, default)", image.name, image.license),
            BiosOrigin::Project(path) => format!("{} (game.bios)", path.display()),
        }
    }

    /// The `bios` section of the program's `--relift-info` document.
    fn info(&self) -> serde_json::Value {
        let sha256 = relift_stage::hex(&relift_stage::sha256(&self.bytes));
        match &self.origin {
            BiosOrigin::Default(image) => serde_json::json!({
                "origin": "default",
                "name": image.name,
                "license": image.license,
                "source": image.source,
                "sha256": sha256,
            }),
            BiosOrigin::Project(_) => serde_json::json!({
                "origin": "game.bios",
                "sha256": sha256,
            }),
        }
    }
}

/// The import directory the project's `relift.toml` names.
fn game_import_dir(g: &toml::Value) -> Result<PathBuf, BoxError> {
    Ok(g.get("import_dir")
        .and_then(toml::Value::as_str)
        .map(PathBuf::from)
        .ok_or("relift.toml has no game.import_dir")?)
}

fn read_bios(
    bound: Option<&Path>,
    g: &toml::Value,
    dir: &Path,
    system: System,
) -> Result<Bios, BoxError> {
    let Some(file) = relift_stage::system_file_with(bound, g, dir, "bios")? else {
        let image = relift_sms_formats::bios::default_image(system)
            .ok_or("no default BIOS for this console")?;
        return Ok(Bios {
            bytes: image.bytes.to_vec(),
            origin: BiosOrigin::Default(image),
            record: None,
        });
    };
    Ok(Bios {
        bytes: file.bytes,
        origin: BiosOrigin::Project(file.path),
        record: file.record,
    })
}

/// Writes `bios_sha256` under the `bios` line of `relift.toml`, so that the
/// project pins the image it was built with. A project file that does not
/// have the line itself (the key is in a local override) is left alone.
fn record_bios_sha(manifest: &Path, sha: &str) -> Result<(), BoxError> {
    let text = std::fs::read_to_string(manifest)?;
    let mut out = String::with_capacity(text.len() + 80);
    let mut done = false;
    for line in text.split_inclusive('\n') {
        out.push_str(line);
        if !done && line.trim_start().starts_with("bios =") {
            if !line.ends_with('\n') {
                out.push('\n');
            }
            out.push_str(&format!("bios_sha256 = \"{sha}\"\n"));
            done = true;
        }
    }
    if done {
        relift_cache::write_if_changed(manifest, out.as_bytes())?;
    }
    Ok(())
}

/// At import: a ColecoVision project whose `relift.toml` already names a
/// `game.bios` has the image copied into the import directory and its
/// SHA-256 pinned, as the build would.
fn stage_named_bios(tk: &dyn Toolkit, manifest: &Path, dir: &Path) -> Result<(), BoxError> {
    let Ok(table) = tk.merged(manifest) else {
        return Ok(());
    };
    let Some(g) = table.get("game") else {
        return Ok(());
    };
    let system = match g.get("console").and_then(|v| v.as_str()) {
        Some("cv") => System::Coleco,
        Some("msx1") => System::Msx1,
        _ => return Ok(()),
    };
    let bound = tk.system_file("bios");
    if g.get("bios").is_none() && bound.is_none() {
        return Ok(());
    }
    let bios = read_bios(bound.as_deref(), g, dir, system)?;
    if let Some(sha) = &bios.record {
        record_bios_sha(manifest, sha)?;
    }
    Ok(())
}

fn project(tk: &dyn Toolkit) -> Result<Project, BoxError> {
    let t = tk.manifest()?;
    let g = t.get("game").ok_or("relift.toml has no [game]")?;
    let s = |k: &str| g.get(k).and_then(|v| v.as_str()).map(String::from);
    let mut input = tk.cartridge(g, ROM_FILE, None)?;
    if input.selected {
        let ext = input.source.extension().and_then(|e| e.to_str());
        let cart = Cartridge::parse(&input.bytes, ext).map_err(|e| format!("game.rom: {e}"))?;
        input.bytes.drain(..cart.layout.rom_start());
    }
    tk.verify(&input, &input.bytes)?;
    let rom = input.bytes;
    let console = match s("console").as_deref() {
        Some("gg") => Console::Gg,
        Some("gg-ms") => Console::GgMs,
        Some("sg") => Console::Sg,
        Some("cv") => Console::Cv,
        Some("msx1") => Console::Msx1,
        Some("sms") | None => Console::Ms,
        Some(o) => {
            return Err(format!(
                "relift.toml: console {o:?} is not sms, gg, gg-ms, sg, cv or msx1"
            )
            .into());
        }
    };
    let genesis_slot = match g.get("board") {
        None => false,
        Some(board) if board.as_str() == Some("genesis") && console == Console::Ms => true,
        Some(_) => {
            return Err("SMS project board metadata does not match a Genesis /M3 cartridge".into());
        }
    };
    if genesis_slot {
        let cart = Cartridge::parse(&rom, None).map_err(|e| format!("game.rom: {e}"))?;
        if !valid_genesis_slot_cart(&cart) {
            return Err("Genesis /M3 low requires a raw Master System cartridge".into());
        }
    }
    let region = match s("region").as_deref() {
        Some("ntsc-j") => Region::NtscJ,
        Some("pal") => Region::Pal,
        Some("ntsc-u") | None => Region::NtscU,
        Some(o) => {
            return Err(format!("relift.toml: region {o:?} is not ntsc-u, ntsc-j or pal").into());
        }
    };
    let mapper = match s("mapper").as_deref() {
        Some("codemasters") => program::Mapper::Codemasters,
        Some("korea") => program::Mapper::Korea,
        Some("korea-msx") => program::Mapper::KoreaMsx,
        Some("nemesis") => program::Mapper::Nemesis,
        Some("bios") => program::Mapper::Bios,
        Some("megacart") => program::Mapper::Megacart,
        Some("ascii8") => program::Mapper::Ascii8,
        Some("ascii16") => program::Mapper::Ascii16,
        Some("ascii8-sram") => program::Mapper::Ascii8Sram,
        Some("ascii16-sram") => program::Mapper::Ascii16Sram,
        Some("konami") => program::Mapper::Konami,
        Some("konami-scc") => program::Mapper::KonamiScc,
        _ => program::Mapper::Sega,
    };
    if mapper.korea8() && (console != Console::Ms || genesis_slot) {
        return Err("Korean 8 KiB mappers require a standalone Master System project".into());
    }
    let bios = match console {
        Console::Cv | Console::Msx1 => Some(read_bios(
            tk.system_file("bios").as_deref(),
            g,
            &game_import_dir(g)?,
            if matches!(console, Console::Cv) {
                System::Coleco
            } else {
                System::Msx1
            },
        )?),
        _ => None,
    };
    let m1_wait = match g.get("m1_wait") {
        None => true,
        Some(v) => v
            .as_bool()
            .ok_or("relift.toml: game.m1_wait must be true or false")?,
    };
    Ok(Project {
        rom,
        bios,
        m1_wait,
        genesis_slot,
        title: s("title").unwrap_or_default(),
        console,
        region,
        mapper,
        exec_trace: g
            .get("exec_trace")
            .map(|value| {
                value
                    .as_str()
                    .filter(|path| !path.is_empty())
                    .map(PathBuf::from)
                    .ok_or("relift.toml: game.exec_trace must be a nonempty path")
            })
            .transpose()?,
        copier_header: g
            .get("copier_header")
            .and_then(toml::Value::as_integer)
            .and_then(|v| u32::try_from(v).ok())
            .unwrap_or(0),
    })
}

/// Discovers cartridge code and adds any instructions observed in a trace.
fn code(p: &Project) -> Result<relift_sms::code::Code, BoxError> {
    use relift_sms::code::{Code, CodeSrc, Loc};
    use relift_sms_formats::mapper::MapperKind;

    let read_trace = |path: &Path| -> Result<Code, BoxError> {
        let text = std::fs::read_to_string(path)
            .map_err(|e| format!("SMS trace {}: {e}", path.display()))?;
        Code::from_exec_tsv(&text, p.copier_header)
            .map_err(|e| format!("SMS trace {}: {e}", path.display()).into())
    };
    let trace_override = std::env::var_os("RELIFT_SMS_TRACE").filter(|path| !path.is_empty());
    if p.mapper.korea8() && (p.exec_trace.is_some() || trace_override.is_some()) {
        return Err("Korean 8 KiB mappers do not support execution traces".into());
    }
    let mut code = if let Some(path) = &p.exec_trace {
        read_trace(path)?
    } else if let Some(path) = trace_override {
        return read_trace(Path::new(&path));
    } else {
        Code::default()
    };
    let mapper = match p.mapper {
        program::Mapper::Bios => MapperKind::None,
        program::Mapper::Sega => MapperKind::Sega,
        program::Mapper::Codemasters => MapperKind::Codemasters,
        program::Mapper::Korea => MapperKind::Korea,
        program::Mapper::KoreaMsx => MapperKind::KoreaMsx,
        program::Mapper::Nemesis => MapperKind::Nemesis,
        program::Mapper::Megacart => MapperKind::MegaCart,
        program::Mapper::Ascii8 => MapperKind::Ascii8,
        program::Mapper::Ascii16 => MapperKind::Ascii16,
        program::Mapper::Ascii8Sram => MapperKind::Ascii8Sram,
        program::Mapper::Ascii16Sram => MapperKind::Ascii16Sram,
        program::Mapper::Konami => MapperKind::Konami,
        program::Mapper::KonamiScc => MapperKind::KonamiScc,
    };
    let report = match (&p.bios, p.console) {
        (Some(bios), Console::Cv) => relift_sms_analyze::analyze_with_bios(
            &p.rom,
            &bios.bytes,
            relift_sms_analyze::Config::colecovision(mapper),
        ),
        (Some(bios), Console::Msx1) => relift_sms_analyze::analyze_with_bios(
            &p.rom,
            &bios.bytes,
            relift_sms_analyze::Config::msx1(mapper),
        ),
        _ => relift_sms_analyze::analyze(
            &p.rom,
            relift_sms_analyze::Config::new(mapper, !matches!(p.console, Console::Sg)),
        ),
    };
    for (loc, len) in report.instructions {
        let src = match loc.src {
            relift_sms_analyze::CodeSrc::Rom { bank } => CodeSrc::Rom { bank },
            relift_sms_analyze::CodeSrc::Ram { bytes } => CodeSrc::Ram { bytes },
            relift_sms_analyze::CodeSrc::Bios => CodeSrc::Bios,
            relift_sms_analyze::CodeSrc::Open => CodeSrc::OpenBus,
            relift_sms_analyze::CodeSrc::Cart { unit } => CodeSrc::Cart { cart: 0, unit },
        };
        code.instructions
            .entry(Loc {
                addr: loc.addr,
                src,
            })
            .or_insert(len);
    }
    Ok(code)
}

/// `relift build` of the project in the working directory, for this host
/// or the toolkit's cross target; a `release` build for this host takes the
/// release compiler.
///
/// # Errors
///
/// No import, no code, a target whose tools are missing, or a failed
/// compile or link.
pub fn build(
    tk: &mut dyn Toolkit,
    patches: &[PathBuf],
    release: bool,
    ui: &mut Ui,
) -> Result<Built, BoxError> {
    let wasi = tk.wasi();
    let mut p = project(tk)?;
    let save_marker = wasi.then(|| tk.wasi_save_marker("sms", &p.rom));
    let (rom, hack, mut mods_section) = tk.patch_rom(
        p.rom,
        patches,
        |_| {
            Ok(relift_info::Identity {
                platform: "sms".into(),
                ..Default::default()
            })
        },
        ui,
    )?;
    p.rom = rom;
    if p.mapper.korea8()
        && (!(0x4000..=0x200000).contains(&p.rom.len()) || !p.rom.len().is_multiple_of(0x2000))
    {
        return Err("Korean 8 KiB mappers require 2 to 256 complete 8 KiB ROM pages".into());
    }
    if let Some(sha) = p.bios.as_ref().and_then(|b| b.record.as_deref()) {
        record_bios_sha(Path::new("relift.toml"), sha)?;
    }
    let (name, host_out) = tk.project_out()?;
    let host_out = if wasi {
        host_out.with_file_name("wasm32-wasip1")
    } else {
        host_out
    };
    tk.prepare_cross(&name, 0)?;
    let cross = tk.cross_name();
    let out = match cross {
        Some(c) => host_out.with_file_name(c),
        None => host_out,
    };
    let cdir = out.join("c");
    std::fs::create_dir_all(&cdir)?;
    ui.title(&format!(
        "relift build: {name} ({}, {} KiB, {})",
        p.title,
        p.rom.len() / 1024,
        cross.map_or_else(
            || if wasi {
                "wasm32-wasip1".to_string()
            } else {
                format!("{}-{}", std::env::consts::OS, std::env::consts::ARCH)
            },
            str::to_string
        )
    ));
    let row = ui.row("rom");
    ui.begin(row, "lift");
    let code = code(&p)?;
    let mods = tk.hook_mods(HookCpu::Z80, &["rom"])?;
    let hook_src = |unit, entry, insts: &[(u64, bool)]| {
        mods.hooks_of(entry, insts, &|module, off| {
            let relift_sms::frontend::UnitTag::Rom { bank, slot } = unit else {
                return None;
            };
            (module == "rom" && off < p.rom.len() as u64 && off / 0x4000 == u64::from(bank))
                .then_some(u64::from(slot) * 0x4000 + off % 0x4000)
        })
    };
    let lifted = program::lift_machine(
        &program::Machine {
            rom: &p.rom,
            bios: p.bios.as_ref().map(|b| b.bytes.as_slice()),
            cart2: None,
            layout: match p.console {
                Console::Msx1 => p.console.layout().with_m1_extra(u8::from(p.m1_wait)),
                Console::Ms if p.mapper.korea8() => relift_sms::frontend::Layout::SEGA_8K,
                _ => p.console.layout(),
            },
        },
        &code,
        relift_stage::sha256(&p.rom),
        (!mods.is_empty()).then_some(&hook_src as program::Hooks<'_>),
    );
    mods.check_placed()?;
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
            "{:04x}  {:?}  {}\n",
            u.at.addr, u.at.src, u.failure.message
        ));
    }
    relift_cache::write_if_changed(&out.join("unlifted.txt"), list.as_bytes())?;
    ui.done(
        row,
        Line::new().text(format!(
            "{} in {}, {} RAM groups, {} not lifted",
            noun(code.instructions.len() as u64, "instruction"),
            noun(lifted.units.len() as u64, "unit"),
            lifted.ram_groups.len(),
            lifted.unlifted.len()
        )),
    );
    let entry = tk.entry();
    let prog_desc = program::Program {
        title: &p.title,
        console: p.console,
        region: p.region,
        mapper: p.mapper,
        entry,
    };
    relift_cache::write_if_changed(&cdir.join("rom.bin"), &p.rom)?;
    let mut prog = Vec::new();
    if let Some(bios) = p
        .bios
        .as_ref()
        .filter(|_| lifted.units.iter().any(|u| u.tag == UnitTag::Bios))
    {
        relift_cache::write_if_changed(&cdir.join("bios.bin"), &bios.bytes)?;
        let path = cdir.join("bios.c");
        relift_cache::write_if_changed(&path, program::bios_c(&bios.bytes).as_bytes())?;
        prog.push(path);
    }
    for (n, text) in [
        ("rom.c", program::rom_c(&p.rom)),
        (
            "program.c",
            program::program_c_with_board(&prog_desc, &lifted, !mods.is_empty(), p.genesis_slot),
        ),
    ] {
        let path = cdir.join(n);
        relift_cache::write_if_changed(&path, text.as_bytes())?;
        prog.push(path);
    }
    let platform = match p.console {
        Console::Gg => "gg",
        Console::Sg => "sg1000",
        Console::Cv => "cv",
        Console::Msx1 => "msx1",
        Console::Ms | Console::GgMs => "sms",
    };
    let mut game_settings = tk.game_settings()?;
    game_settings.extend(mods.settings());
    mods.check_settings(&game_settings)?;
    prog.extend(mods.write_program_units(&cdir, &[("rom".into(), 0)], false)?);
    if let Some(save_marker) = save_marker {
        prog.push(tk.wasi_settings(&cdir, &game_settings)?);
        let path = cdir.join("wasm_save_id.c");
        relift_cache::write_if_changed(&path, save_marker.as_bytes())?;
        prog.push(path);
        let exe = tk.compile_wasi((&out, &files, &prog), WasiHost::Console, &WASI_RUNTIME)?;
        ui.summary(&Line::new().text(exe.as_ref().map_or_else(
            || relift_stage::stopped_at_c(&out),
            |p| format!("output: {}", p.display()),
        )));
        return Ok(Built {
            exe: exe.unwrap_or_default(),
            source: PathBuf::new(),
            title: p.title,
            screenfx_llvm: false,
        });
    }
    let ports = relift_input::native_ports(if p.genesis_slot { "genesis" } else { platform })?;
    let mut doc = tk.document(&p.title, platform, game_settings.clone(), &ports);
    if p.console == Console::Ms && !p.genesis_slot {
        doc.settings.runtime.push(video_chip_setting());
    }
    mods_section.bundled = mods.bundled_keys();
    doc.mods = mods_section;
    if let Some(hack) = hack {
        doc.identity.patch = hack.patch;
    }
    if let Some(bios) = &p.bios {
        doc.other.insert("bios".into(), bios.info());
    }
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
    let screenfx_llvm = tk.compile((&out, &cdir), (&files, &prog), &SMS_LAYERS, release, ui)?;
    let exe = out.join(tk.program());
    ui.summary(&Line::new().paint(Paint::Green, "built").text(format!(
        " {} units, {} instructions not lifted, {} in all",
        lifted.units.len(),
        lifted.unlifted.len(),
        duration(ui.elapsed())
    )));
    if let Some(bios) = &p.bios {
        ui.summary(&Line::new().text(format!("  bios: {}", bios.describe())));
    }
    ui.summary(&Line::new().text(format!("  output: {}", exe.display())));
    Ok(Built {
        exe,
        source: PathBuf::new(),
        title: label,
        screenfx_llvm,
    })
}

/// The Master System console runtime for `wasm32-wasip1`.
pub const WASI_RUNTIME: WasiRuntime<'static> = WasiRuntime {
    include: &[
        "core",
        "core/include",
        "cpus/z80",
        "cpus/z80/include",
        "guests/sms",
        "guests/sms/run",
        "guests/sms/run/include",
        "third_party/emu2149",
    ],
    sources: &[],
    list: include_str!("../../../../runtime/host/wasm/sms-sources.txt"),
    globs: &["guests/sms/*.c"],
    external_includes: &[],
};

/// `relift run`: builds, then runs the program. Returns the exit code.
///
/// # Errors
///
/// As [`build`], or the program cannot start.
pub fn run(tk: &mut dyn Toolkit, ui: &mut Ui) -> Result<i32, BoxError> {
    let built = build(tk, &[], false, ui)?;
    let status = relift_proc::command(&built.exe).status()?;
    Ok(status.code().unwrap_or(128))
}

#[cfg(test)]
mod tests {
    use std::path::Path;

    use relift_sms_formats::bios::{CBIOS_MSX1, COLECOJAM};

    fn hex(bytes: &[u8]) -> String {
        relift_stage::hex(&relift_stage::sha256(bytes))
    }

    fn scratch(name: &str) -> std::path::PathBuf {
        let dir =
            std::env::temp_dir().join(format!("relift-sms-bios-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).expect("scratch dir");
        dir
    }

    #[test]
    fn a_named_bios_is_copied_beside_the_game_and_survives_its_original() {
        let dir = scratch("copy");
        let image = dir.join("mine.bin");
        relift_cache::write_if_changed(&image, &[0xC3u8, 0x00, 0x00]).expect("image");
        let game: toml::Value = toml::from_str(&format!(
            "guest = \"sms\"\nconsole = \"cv\"\nbios = {:?}",
            image.display().to_string()
        ))
        .expect("TOML");
        let import = dir.join("import");
        let bios =
            super::read_bios(None, &game, &import, super::System::Coleco).expect("named BIOS");
        assert_eq!(bios.bytes, [0xC3, 0x00, 0x00]);
        assert_eq!(
            bios.record.as_deref(),
            Some(hex(&[0xC3, 0x00, 0x00]).as_str())
        );
        assert_eq!(
            std::fs::read(import.join("bios.bin")).expect("copy"),
            bios.bytes
        );
        std::fs::remove_file(&image).expect("remove");
        let again =
            super::read_bios(None, &game, &import, super::System::Coleco).expect("the copy");
        assert_eq!(again.bytes, bios.bytes);
        let pinned: toml::Value = toml::from_str(&format!(
            "guest = \"sms\"\nconsole = \"cv\"\nbios = {:?}\nbios_sha256 = {:?}",
            image.display().to_string(),
            hex(&[0xC3, 0x00, 0x00])
        ))
        .expect("TOML");
        assert!(
            super::read_bios(None, &pinned, &import, super::System::Coleco)
                .expect("pinned")
                .record
                .is_none()
        );
        let wrong: toml::Value = toml::from_str(&format!(
            "guest = \"sms\"\nconsole = \"cv\"\nbios = {:?}\nbios_sha256 = {:?}",
            image.display().to_string(),
            "0".repeat(64)
        ))
        .expect("TOML");
        assert!(super::read_bios(None, &wrong, &import, super::System::Coleco).is_err());
        relift_cache::write_if_changed(&image, &[0u8; 0x2001]).expect("image");
        assert!(super::read_bios(None, &game, &import, super::System::Coleco).is_err());
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn a_staged_bios_still_has_to_fit_the_console() {
        let dir = scratch("staged-size");
        relift_cache::write_if_changed(&dir.join("bios.bin"), &[0u8; 0x2001]).expect("staged BIOS");
        let missing = dir.join("missing.bin");
        let game: toml::Value = toml::from_str(&format!(
            "guest = \"sms\"\nconsole = \"cv\"\nbios = {:?}",
            missing.display().to_string()
        ))
        .expect("TOML");
        let result = super::read_bios(None, &game, &dir, super::System::Coleco);
        std::fs::remove_dir_all(&dir).expect("cleanup");
        assert!(
            result.is_err(),
            "a ColecoVision BIOS cannot fill 0x2001 bytes"
        );
    }

    #[test]
    fn the_bios_pin_is_written_under_the_bios_line() {
        let dir = scratch("pin");
        let manifest = dir.join("relift.toml");
        relift_cache::write_if_changed(
            &manifest,
            "[game]\nbios = \"a.bin\"\ntitle = \"t\"\n".as_bytes(),
        )
        .expect("file");
        super::record_bios_sha(&manifest, &"ab".repeat(32)).expect("record");
        let text = std::fs::read_to_string(&manifest).expect("read");
        assert_eq!(
            text,
            format!(
                "[game]\nbios = \"a.bin\"\nbios_sha256 = \"{}\"\ntitle = \"t\"\n",
                "ab".repeat(32)
            )
        );
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn the_vendored_bioses_and_license_texts_match_their_pins() {
        for (image, license) in [
            (
                &COLECOJAM,
                "2e7a1034f6ec0cb5652c09cfd796a3727b91ea22a083c1932e89a1513a467bb7",
            ),
            (
                &CBIOS_MSX1,
                "b7c5b9fde2fd3b7bab292b8995581bc4f0f0315efe65ee49d934a1afd53099d8",
            ),
        ] {
            assert_eq!(hex(image.bytes), image.sha256, "{}", image.name);
            assert_eq!(hex(image.license_text), license, "{}", image.name);
        }
    }

    #[test]
    fn a_cv_project_without_game_bios_takes_the_shipped_colecojam_bios() {
        let game: toml::Value = toml::from_str("guest = \"sms\"\nconsole = \"cv\"").expect("TOML");
        let bios = super::read_bios(None, &game, Path::new("unused"), super::System::Coleco)
            .expect("the default BIOS");
        assert_eq!(bios.bytes, COLECOJAM.bytes);
        assert_eq!(bios.info()["origin"], "default");
        assert_eq!(bios.info()["sha256"], COLECOJAM.sha256);
        assert_eq!(bios.describe(), "ColecoJam BIOS 8a47fdc (MIT, default)");
        let empty: toml::Value =
            toml::from_str("guest = \"sms\"\nconsole = \"cv\"\nbios = \"\"").expect("TOML");
        assert!(
            super::read_bios(None, &empty, Path::new("unused"), super::System::Coleco).is_err()
        );
        let msx_game: toml::Value =
            toml::from_str("guest = \"sms\"\nconsole = \"msx1\"").expect("TOML");
        let msx = super::read_bios(None, &msx_game, Path::new("unused"), super::System::Msx1)
            .expect("the default MSX BIOS");
        assert_eq!(msx.bytes, CBIOS_MSX1.bytes);
        assert_eq!(msx.info()["sha256"], CBIOS_MSX1.sha256);
    }
}
