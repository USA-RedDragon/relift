//! The Nintendo DS stage: `relift import` of a decrypted cartridge image,
//! `relift build` of a native program from it, and `relift run`.
//!
//! The import copies the image into the project's import directory and
//! writes `relift.toml` with `guest = "nds"` and an `[nds]` section. The build
//! reads the units of both processors and finds their code
//! (`relift-nds-analyze`), lifts each unit into a C unit of its own
//! (`relift-nds`), and links them with the runtime's core, ARM32 and NDS
//! layers. The program boots the cartridge without a BIOS image and runs
//! headless.

use std::fmt::Write as _;
use std::path::{Path, PathBuf};

mod dsp;
mod identity;
mod settings;
mod tmd;

use relift_progress::{Discovery, Line, Paint, discover_events, duration, noun};
use relift_stage::{
    BoxError, Built, HookCpu, Layers, Package, Stage, Toolkit, Ui, WasiHost, WasiRuntime,
};

pub use identity::from_nds;
pub use settings::settings;

/// The stage of the guest table. The DS executable embeds its cartridge
/// and banner, so the Linux packager needs the same host assets as the
/// Game Boy guests.
pub const STAGE: Stage = Stage {
    key: "nds",
    label: "Nintendo DS",
    input: "a cartridge image",
    dev_build: true,
    package: if cfg!(target_os = "linux") {
        Package::Always
    } else {
        Package::Cross
    },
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
    runtime_settings: None,
    learned_file: None,
    rom_len: None,
    system_data: None,
    program_check: None,
    mod_includes: None,
};

/// The image's file name in the import directory.
const ROM_FILE: &str = "rom.nds";

fn cartridge_title(rom: &[u8], header: &str) -> String {
    let locale = ["LC_ALL", "LC_MESSAGES", "LANG"]
        .into_iter()
        .filter_map(|key| std::env::var(key).ok())
        .find(|s| !s.is_empty())
        .unwrap_or_default();
    let language = locale
        .split(['-', '_', '.', '@'])
        .next()
        .unwrap_or_default();
    let preferred = ["ja", "en", "fr", "de", "it", "es", "zh", "ko"]
        .iter()
        .position(|code| language.eq_ignore_ascii_case(code))
        .unwrap_or(1);
    relift_nds_formats::Banner::from_rom(rom)
        .as_ref()
        .and_then(|b| b.display_title(preferred))
        .unwrap_or(header)
        .to_owned()
}

use relift_nds::LIFTED_OPT;

/// What the program compiles.
pub const NDS_LAYERS: Layers = Layers {
    dirs: &["core", "cpus/arm32", "guests/nds", "guests/nds/run"],
    files: &[
        "third_party/mbedtls/library/sha1.c",
        "third_party/mbedtls/library/bignum.c",
        "third_party/mbedtls/library/bignum_core.c",
        "third_party/mbedtls/library/constant_time.c",
        "third_party/mbedtls/library/platform.c",
        "third_party/mbedtls/library/platform_util.c",
    ],
    lifted_inc: &[
        "core/include",
        "cpus/arm32/include",
        "cpus/teak/include",
        "guests/nds/run/include",
    ],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/arm32/include",
        "cpus/teak/include",
        "cpus/arm32",
        "guests/nds",
        "guests/nds/run",
        "guests/nds/run/include",
        "guests/nds/mbedtls_cfg",
        "third_party/mbedtls/include",
    ],
    lifted_opt: LIFTED_OPT,
    far_cold: true,
    cache: "nds-runtime",
    ..Layers::BASE
};

/// The program for `wasm32-wasip1`: the lifted units, the DS machine and
/// the ARM32 layer on the JSPI WASI host, from the runtime's source list.
pub const WASI_RUNTIME: WasiRuntime<'static> = WasiRuntime {
    include: NDS_LAYERS.rt_inc,
    sources: &[],
    list: include_str!("../../../../runtime/host/wasm/nds-sources.txt"),
    globs: &["guests/nds/*.c"],
    external_includes: &[
        (
            "third_party/mbedtls/include/mbedtls/platform.h",
            "platform_alt.h",
        ),
        ("third_party/mbedtls/include/mbedtls/sha1.h", "sha1_alt.h"),
        (
            "third_party/mbedtls/include/mbedtls/threading.h",
            "threading_alt.h",
        ),
    ],
};

/// Whether `path` is a Nintendo DS image: a file with a correct header CRC
/// and either a known image extension with matching metadata or a valid logo.
///
/// coverage: nds/dsi dsiware.srl
#[must_use]
pub fn is_rom(path: &Path) -> bool {
    if tmd::is_path(path) {
        return tmd::Boot::read(path).is_some_and(|boot| boot.present());
    }
    let extension = path.extension().and_then(|e| e.to_str()).unwrap_or("");
    let named = extension.eq_ignore_ascii_case("nds");
    if relift_stage::header::<{ relift_nds_formats::header::HEADER_LEN }>(path)
        .is_some_and(|(rom, _)| is_rom_image(&rom, named))
    {
        return true;
    }
    if !extension.eq_ignore_ascii_case("app") && !extension.eq_ignore_ascii_case("srl") {
        return false;
    }
    relift_stage::header::<{ relift_nds_formats::dsi::DSI_HEADER_LEN }>(path)
        .is_some_and(|(rom, _)| dsi_srl_title(&rom).is_some())
}

fn dsi_srl_title(rom: &[u8]) -> Option<u64> {
    if !is_rom_image(rom, true) {
        return None;
    }
    let h = relift_nds_formats::DsiHeader::parse(rom).ok().flatten()?;
    (matches!(h.unit_code, 2 | 3)
        && matches!(
            h.title_id.0 >> 32,
            0x0003_0004 | 0x0003_0005 | 0x0003_0015 | 0x0003_0017
        ))
    .then_some(h.title_id.0)
}

/// Whether `rom` is a cartridge image: its header decodes with a correct
/// CRC, and it has the logo or comes from a file named `.nds` (`named`).
#[must_use]
pub fn is_rom_image(rom: &[u8], named: bool) -> bool {
    relift_nds_formats::Header::parse(rom).is_ok_and(|h| {
        let c = h.checks();
        c.header_crc && (named || c.logo)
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
/// The image cannot be read or its header does not decode, or the import
/// directory or `relift.toml` cannot be written.
pub fn import(tk: &mut dyn Toolkit, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    let boot = if tmd::is_path(path) {
        Some(
            tmd::Boot::read(path)
                .ok_or_else(|| std::io::Error::from(std::io::ErrorKind::InvalidData))?,
        )
    } else {
        None
    };
    let path = boot.as_ref().map_or(path, |meta| meta.srl.as_path());
    let rom = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    if boot
        .as_ref()
        .is_some_and(|meta| !meta.matches(&rom, rom.len() as u64))
    {
        return Err(std::io::Error::from(std::io::ErrorKind::InvalidData).into());
    }
    let h =
        relift_nds_formats::Header::parse(&rom).map_err(|e| format!("{}: {e}", path.display()))?;
    let dsi = check_console(&rom, None).map_err(|e| format!("{}: {e}", path.display()))?;
    let out = tk.import_dir(Path::new("."))?;
    std::fs::create_dir_all(&out)?;
    relift_cache::write_if_changed(&out.join(ROM_FILE), &rom)?;
    let title = cartridge_title(&rom, &h.title);
    let source = relift_stage::canonical(path)?;
    let sha = relift_nds_formats::checksum::hex(&relift_nds_formats::checksum::sha256(&rom));
    let mut text = format!(
        "# The project file, written by relift import.\n\n[game]\nguest = \"nds\"\ntitle = {}\ngame_code = {}\nversion = {}\nimport_dir = {}\nrom = {}\nrom_sha256 = \"{sha}\"\n\n# The run: ticks of the 67 MHz ARM9 clock after which the program stops\n# with a report (0: never), and ARM9 words it prints at the end. A DSi image\n# boots in DSi mode; console = \"ds\" boots a DSi-enhanced one as a DS.\n[nds]\nmax_ticks = 0\npeek = []\n",
        quote(&title),
        quote(&h.game_code),
        h.version,
        quote(&out.display().to_string()),
        quote(&source.display().to_string()),
    );
    if let Some(boot) = boot {
        writeln!(text, "dsi_content_id = {:#010x}", boot.content_id)?;
    }
    let manifest = Path::new("relift.toml");
    let wrote = tk.write_stub(manifest, &text)?;
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " {} ({}, {} bytes, {}), into {}{}, {}",
        title,
        h.game_code,
        rom.len(),
        if dsi { "Nintendo DSi" } else { "Nintendo DS" },
        out.display(),
        if wrote { "; wrote relift.toml" } else { "" },
        duration(ui.elapsed())
    )));
    Ok(())
}

/// Which console a DSi image boots as: `[nds] console`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Console {
    Ds,
    Dsi,
}

/// The `console` option of an `[nds]` table: `ds` or `dsi`, or absent for the
/// image's own choice.
fn console_option(nds: Option<&toml::Value>) -> Result<Option<Console>, BoxError> {
    let Some(v) = nds.and_then(|n| n.get("console")) else {
        return Ok(None);
    };
    match v.as_str() {
        Some("ds") => Ok(Some(Console::Ds)),
        Some("dsi") => Ok(Some(Console::Dsi)),
        _ => Err("nds.console must be \"ds\" or \"dsi\"".into()),
    }
}

/// Whether the build lifts the DSi binaries of `rom` as units (the image is
/// a DSi one and `console` is not `ds`), after the checks a build makes: the
/// modcrypt areas hold plain bytes (relift reads decrypted images only) and
/// `console` names a console the image runs on. A DSi-exclusive image does
/// not run as a DS and a DS image does not run as a DSi.
fn check_console(rom: &[u8], console: Option<Console>) -> Result<bool, BoxError> {
    let Some(dsi) = relift_nds_formats::DsiHeader::parse(rom).map_err(|e| format!("image: {e}"))?
    else {
        return match console {
            Some(Console::Dsi) => {
                Err("nds.console = \"dsi\", but the image is a DS cartridge (unit code 0)".into())
            }
            _ => Ok(false),
        };
    };
    if dsi.looks_encrypted(rom) {
        return Err(
            "the image is modcrypted (header flag 0x1C bit 1) and its DSi binaries are encrypted; relift reads decrypted images only, so decrypt the image first"
                .into(),
        );
    }
    if dsi.dsi_exclusive() && console == Some(Console::Ds) {
        return Err(
            "nds.console = \"ds\", but the image is DSi-exclusive (unit code 3) and does not run in DS mode"
                .into(),
        );
    }
    Ok(console != Some(Console::Ds))
}

/// The project: the image, its title and the run options of `[nds]`.
struct Project {
    image_id: [u8; 32],
    rom: Vec<u8>,
    title: String,
    args: Vec<String>,
    slot1: Vec<PathBuf>,
    dsi: bool,
    dsi_content_id: Option<u32>,
}

/// The project supplies one native Slot-1 initializer, possibly split over
/// several C files. Keep paths inside the project even through symlinks.
fn slot1_sources(nds: Option<&toml::Value>, root: &Path) -> Result<Vec<PathBuf>, BoxError> {
    let Some(slot) = nds.and_then(|n| n.get("slot1")) else {
        return Ok(Vec::new());
    };
    let sources = slot
        .get("sources")
        .and_then(toml::Value::as_array)
        .filter(|a| !a.is_empty())
        .ok_or("nds.slot1.sources must be a nonempty array of project-relative C source paths")?;
    let root = relift_stage::canonical(root)?;
    let mut files = Vec::new();
    for value in sources {
        let name = value
            .as_str()
            .ok_or("nds.slot1.sources must contain only strings")?;
        let path = Path::new(name);
        if !path.is_relative() || path.extension().is_none_or(|ext| ext != "c") {
            return Err(
                format!("nds.slot1.sources: expected a project-relative .c path: {name}").into(),
            );
        }
        let file = relift_stage::canonical(root.join(path))
            .map_err(|e| format!("nds.slot1.sources: {name}: {e}"))?;
        if !file.starts_with(&root) || !file.is_file() {
            return Err(format!("nds.slot1.sources: not a file in the project: {name}").into());
        }
        if files.contains(&file) {
            return Err(format!("nds.slot1.sources: duplicate file: {name}").into());
        }
        files.push(file);
    }
    Ok(files)
}

fn dsi_content_id(nds: Option<&toml::Value>, rom: &[u8]) -> Result<Option<u32>, BoxError> {
    let Some(v) = nds.and_then(|n| n.get("dsi_content_id")) else {
        return Ok(None);
    };
    let id = v
        .as_integer()
        .and_then(|n| u32::try_from(n).ok())
        .ok_or("nds.dsi_content_id must be an unsigned 32-bit integer")?;
    if dsi_srl_title(rom).is_none() {
        return Err("nds.dsi_content_id requires a DSiWare SRL".into());
    }
    Ok(Some(id))
}

fn project(tk: &dyn Toolkit) -> Result<Project, BoxError> {
    let t = tk.manifest()?;
    let g = t.get("game").ok_or("relift.toml has no [game]")?;
    let s = |k: &str| g.get(k).and_then(|v| v.as_str()).map(String::from);
    let input = tk.cartridge(g, ROM_FILE, None)?;
    let console = console_option(t.get("nds"))?;
    let dsi = check_console(&input.bytes, console)?;
    let dsi_content_id = dsi_content_id(t.get("nds"), &input.bytes)?;
    Ok(Project {
        image_id: tk.verify(&input, &input.bytes)?,
        rom: input.bytes,
        title: s("title").unwrap_or_default(),
        args: run_args(t.get("nds")),
        slot1: slot1_sources(t.get("nds"), Path::new("."))?,
        dsi,
        dsi_content_id,
    })
}

/// The program's options from an `[nds]` table.
fn run_args(nds: Option<&toml::Value>) -> Vec<String> {
    let mut args = Vec::new();
    let Some(nds) = nds else {
        return args;
    };
    if let Some(c) = nds.get("console").and_then(toml::Value::as_str) {
        args.extend(["--console".to_string(), c.to_string()]);
    }
    if let Some(n) = nds.get("max_ticks").and_then(toml::Value::as_integer)
        && n > 0
    {
        args.extend(["--max-ticks".to_string(), n.to_string()]);
    }
    for p in nds
        .get("peek")
        .and_then(toml::Value::as_array)
        .into_iter()
        .flatten()
        .filter_map(toml::Value::as_integer)
    {
        args.extend(["--peek".to_string(), format!("{p:#x}")]);
    }
    args
}

/// The browser can read this export before instantiation, without running
/// guest code. Key saves by the original image, not the title or mod set.
fn append_save_identity(c: &mut String, wasi: bool, image_id: &[u8; 32]) {
    if !wasi {
        return;
    }
    let digest = relift_stage::hex(image_id);
    c.push_str(&format!(
        r#"
__attribute__((export_name("relift_save_v1_nds_{digest}")))
void rl_nds_save_identity(void) {{}}
"#
    ));
}

/// `relift build` of the Nintendo DS project in the working directory, for
/// this host, the toolkit's cross target or `wasm32-wasip1`. A `release`
/// build compiles lifted code at the release optimization and writes stop
/// reports to the user's folder, a dev build (`relift run`) compiles at -O0; a build for
/// another target is a release build and keeps its save in the app's own
/// folder.
///
/// # Errors
///
/// No import, a target whose tools are missing, an image whose units do not
/// read, or a failed compile or link.
pub fn build(
    tk: &mut dyn Toolkit,
    mods: &[PathBuf],
    release: bool,
    ui: &mut Ui,
) -> Result<Built, BoxError> {
    let wasi = tk.wasi();
    if !mods.is_empty() {
        return Err("mods are not supported for Nintendo DS images yet".into());
    }
    let p = project(tk)?;
    let rom = &p.rom;
    let (name, host_out) = tk.project_out()?;
    tk.prepare_cross(&name, 0)?;
    let cross = tk.cross_name();
    let out = match cross {
        Some(c) => host_out.with_file_name(c),
        None if wasi => host_out.with_file_name("wasm32-wasip1"),
        None => host_out,
    };

    let cdir = out.join("c");
    std::fs::create_dir_all(&cdir)?;
    let parsed = relift_nds_formats::Rom::parse(rom).map_err(|e| format!("image: {e}"))?;
    let title = if p.title.is_empty() {
        cartridge_title(rom, &parsed.header.title)
    } else {
        p.title.clone()
    };
    ui.title(&format!(
        "relift build: {name} ({}, {} KiB, {})",
        title,
        rom.len() / 1024,
        cross.map_or_else(
            || if wasi {
                "wasm32-wasip1".into()
            } else {
                format!("{}-{}", std::env::consts::OS, std::env::consts::ARCH)
            },
            str::to_string
        )
    ));
    let row = ui.row("units");
    let units =
        relift_nds_analyze::Program::read_for(&parsed, p.dsi).map_err(|e| format!("units: {e}"))?;
    let unit_count = units.units.len() as u64;
    let jobs = tk.jobs();
    let mut runs = 0;
    let mut max_run = 0;
    let reports = discover_events(
        ui,
        row,
        "analyze",
        &format!("in {}", noun(unit_count, "unit")),
        |send| units.analyze(jobs, &|r| send((r.id, r.runs, r.elapsed))),
        |ui, (id, run, elapsed)| {
            runs += 1;
            let mut event = Discovery::new(runs, if runs == 1 { "run" } else { "runs" })
                .note(format!("{} run {run} in {}", id.name(), duration(elapsed)));
            if runs <= 3
                || matches!(id, relift_nds_analyze::UnitId::Static(_))
                || runs == unit_count
                || run > max_run
            {
                event = event.milestone();
            }
            max_run = max_run.max(run);
            event.render(ui, row);
        },
    );
    let found: usize = reports.iter().map(|r| r.report.functions.len()).sum();
    let unresolved: usize = reports.iter().map(|r| r.report.unresolved.len()).sum();
    ui.done(
        row,
        Line::new().text(format!(
            "{} in {}, {}, {unresolved} unresolved",
            noun(found as u64, "function"),
            noun(unit_count, "unit"),
            noun(runs, "run"),
        )),
    );
    let mut notes = String::new();
    for r in &reports {
        for u in &r.report.unresolved {
            notes.push_str(&format!(
                "{}  {}  {}  {}\n",
                r.id.name(),
                u.at,
                u.kind.name(),
                u.detail
            ));
        }
    }
    relift_cache::write_if_changed(&out.join("unresolved.txt"), notes.as_bytes())?;
    ui.begin(row, "lift");
    let image_id = p.image_id;
    let cold = tk
        .cold_piece_bytes()
        .map(|piece_bytes| relift_nds::program::Cold { piece_bytes });
    // Module names are C identifiers. Overlay offsets refer to the
    // decompressed image, not the cartridge file or the processor binary.
    let bases: Vec<_> = units
        .units
        .iter()
        .map(|u| (relift_nds::program::hook_module(u.id), u64::from(u.base)))
        .collect();
    let modules: Vec<_> = bases.iter().map(|(name, _)| name.as_str()).collect();
    let mods = tk.hook_mods(HookCpu::Arm32, &modules)?;
    let hook_src = |id, entry, insts: &[(u64, bool)]| {
        let unit = units.units.iter().find(|u| u.id == id);
        mods.hooks_of(entry, insts, &|m, off| {
            relift_nds::program::hook_address(unit?, m, off)
        })
    };
    let lifted = relift_nds::program::lift_with_hooks(
        &units,
        &reports,
        image_id,
        cold,
        (!mods.is_empty()).then_some(&hook_src as relift_nds::program::HookSource<'_>),
    );
    mods.check_placed()?;
    let mut files = Vec::new();
    let mut dirs = Vec::new();
    for (k, u) in lifted.units.iter().enumerate() {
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
        let cold_dir = udir.join("cold");
        if let Some((_, cold)) = &u.cold {
            std::fs::create_dir_all(&cold_dir)?;
            for f in &cold.files {
                let path = cold_dir.join(&f.name);
                relift_cache::write_if_changed(&path, f.text.as_bytes())?;
                if f.name.ends_with(".c") {
                    files.push(path);
                }
            }
            relift_cache::write_if_changed(
                &cold_dir.join(relift_emit::PRELUDE_NAME),
                relift_emit::PRELUDE.as_bytes(),
            )?;
        } else if cold_dir.exists() {
            std::fs::remove_dir_all(&cold_dir)?;
        }
        relift_cache::write_if_changed(&cdir.join(relift_nds::program::blob_file(k)), &u.blob)?;
        dirs.push(u.dir.clone());
    }
    if !mods.is_empty() {
        dirs.push("mods".into());
    }
    for e in std::fs::read_dir(&cdir)?.flatten() {
        let n = e.file_name().to_string_lossy().into_owned();
        if e.path().is_dir() && !dirs.contains(&n) {
            std::fs::remove_dir_all(e.path())?;
        }
    }
    let mut list = String::new();
    for u in &lifted.unlifted {
        list.push_str(&format!(
            "{}  {}  {:08x}  {}\n",
            u.unit.name(),
            u.at,
            u.failure.insn as u32,
            u.failure.message
        ));
    }
    relift_cache::write_if_changed(&out.join("unlifted.txt"), list.as_bytes())?;
    ui.done(
        row,
        Line::new().text(format!(
            "{} in {}, {} instructions, {} not lifted",
            noun(lifted.functions() as u64, "function"),
            noun(lifted.units.len() as u64, "unit"),
            lifted.instructions,
            lifted.unlifted.len()
        )),
    );
    let host = relift_nds::program::Host {
        entry: tk.entry(),
        save: if cross.is_some() { "battery.sav" } else { "" },
        slot1: !p.slot1.is_empty(),
        teak: false,
        dsi_content_id: p.dsi_content_id,
    };
    let mut prog = dsp::Program {
        host,
        title: &title,
        units: &lifted.units,
        wasi,
        bundled: !mods.is_empty(),
    }
    .write(&cdir, &parsed, &p)?;
    let mut game_settings = tk.game_settings()?;
    game_settings.extend(mods.settings());
    mods.check_settings(&game_settings)?;
    prog.extend(mods.write_program_units(&cdir, &bases, false)?);
    let mut ports = relift_input::native_ports("nds")?;
    if cross.is_some()
        && let Some(t) = relift_input::touchpad_port("nds")
    {
        ports.add_port(t)?;
    }
    let (mut id, save) = from_nds(rom)?;
    id.icon = relift_nds_formats::Banner::from_rom(rom)
        .and_then(|banner| tk.icon_from_rgba(32, 32, &banner.icon_rgba));
    let mut doc = relift_stage::handheld_document(
        tk.info(),
        &title,
        (id, save),
        tk.settings_section(game_settings.clone()),
        &ports,
        relift_info::Mods::default(),
        None,
    );
    doc.mods.bundled = mods.bundled_keys();
    let defaults = tk.take_defaults(&mut doc.settings.runtime)?;
    tk.stamp(&mut doc)?;
    prog.push(tk.write_info(&cdir, &doc)?);
    let settings_c = cdir.join("game_settings.c");
    relift_cache::write_if_changed(
        &settings_c,
        tk.settings_c(&game_settings, &defaults).as_bytes(),
    )?;
    prog.push(settings_c);
    // Compile each source in its own translation unit under cdir so object
    // paths stay in the build tree. Including the original file preserves
    // adjacent headers and lets the compiler track all dependencies.
    for (i, source) in p.slot1.iter().enumerate() {
        let name = source
            .to_str()
            .filter(|s| !s.contains(['"', '\n', '\r']))
            .ok_or_else(|| {
                format!(
                    "nds.slot1.sources: invalid include path: {}",
                    source.display()
                )
            })?;
        let wrapper = cdir.join(format!("slot1_{i}.c"));
        let text = format!(
            "#include \"nds.h\"\nextern int rl_nds_slot1_init(rl_nds *m);\n#include \"{name}\"\n"
        );
        relift_cache::write_if_changed(&wrapper, text.as_bytes())?;
        prog.push(wrapper);
    }
    if wasi {
        let exe = if let Some(exe) =
            tk.compile_wasi((&out, &files, &prog), WasiHost::Jspi, &WASI_RUNTIME)?
        {
            ui.summary(&Line::new().text(format!("output: {}", exe.display())));
            exe
        } else {
            ui.summary(&Line::new().text(relift_stage::stopped_at_c(&out)));
            PathBuf::new()
        };
        return Ok(Built {
            exe,
            source: PathBuf::new(),
            title,
            screenfx_llvm: false,
        });
    }
    let screenfx_llvm = tk.compile((&out, &cdir), (&files, &prog), &NDS_LAYERS, release, ui)?;
    let exe = out.join(tk.program());
    ui.summary(&Line::new().paint(Paint::Green, "built").text(format!(
        " {} in {}, {} instructions not lifted, {} in all",
        noun(lifted.functions() as u64, "function"),
        noun(lifted.units.len() as u64, "unit"),
        lifted.unlifted.len(),
        duration(ui.elapsed())
    )));
    ui.summary(&Line::new().text(format!("  output: {}", exe.display())));
    Ok(Built {
        exe,
        source: PathBuf::new(),
        title,
        screenfx_llvm,
    })
}

/// `relift run` of the Nintendo DS project: builds, then runs the program.
/// Returns the exit code.
///
/// # Errors
///
/// As [`build`], or the program cannot start.
pub fn run(tk: &mut dyn Toolkit, ui: &mut Ui) -> Result<i32, BoxError> {
    let built = build(tk, &[], false, ui)?;
    let status = relift_proc::command(&built.exe).arg("--stats").status()?;
    Ok(status.code().unwrap_or(128))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_wasi_exports_the_original_cartridge_digest() {
        let id = std::array::from_fn(|i| (i * 8) as u8);
        let mut c = String::from("/* entry */\n");
        append_save_identity(&mut c, false, &id);
        assert_eq!(c, "/* entry */\n");
        append_save_identity(&mut c, true, &id);
        assert!(c.contains(concat!(
            "export_name(\"relift_save_v1_nds_",
            "0008101820283038404850586068707880889098a0a8b0b8c0c8d0d8e0e8f0f8\")"
        )));
    }

    #[test]
    fn bytes_without_a_header_are_not_a_rom() {
        assert!(!is_rom_image(&[0u8; 0x200], true));
        assert!(!is_rom_image(&[0u8; 4], true));
    }

    #[test]
    fn a_synthetic_image_is_a_rom_by_its_name() {
        let rom = relift_nds_formats::synth::rom(&relift_nds_formats::synth::Spec::default());
        assert!(is_rom_image(&rom, true));
        assert!(!is_rom_image(&rom, false));
    }

    #[test]
    fn slot1_requires_a_nonempty_list_of_project_c_files() {
        let root = Path::new(env!("CARGO_MANIFEST_DIR"));
        assert!(slot1_sources(None, root).unwrap().is_empty());
        for sources in [
            "[]",
            "[42]",
            "'cart.c'",
            "['missing.c']",
            "['src/nds.rs']",
            "['../runtime/guests/nds/cart.c']",
        ] {
            let t: toml::Table = format!("[nds.slot1]\nsources = {sources}").parse().unwrap();
            assert!(slot1_sources(t.get("nds"), root).is_err(), "{sources}");
        }
    }

    fn dsi_rom(spec: relift_nds_formats::synth::DsiSpec) -> Vec<u8> {
        relift_nds_formats::synth::rom(&relift_nds_formats::synth::Spec {
            dsi: Some(spec),
            ..Default::default()
        })
    }

    #[test]
    fn the_console_option_is_ds_dsi_or_absent() {
        let parse = |s: &str| -> toml::Table { s.parse().unwrap() };
        assert_eq!(console_option(parse("[nds]").get("nds")).unwrap(), None);
        let ds = parse("[nds]\nconsole = 'ds'");
        assert_eq!(console_option(ds.get("nds")).unwrap(), Some(Console::Ds));
        let dsi = parse("[nds]\nconsole = 'dsi'");
        assert_eq!(console_option(dsi.get("nds")).unwrap(), Some(Console::Dsi));
        for bad in ["'auto'", "1"] {
            let t = parse(&format!("[nds]\nconsole = {bad}"));
            assert!(console_option(t.get("nds")).is_err(), "{bad}");
        }
        assert_eq!(run_args(ds.get("nds")), ["--console", "ds"]);
    }

    #[test]
    fn a_ds_image_is_not_a_dsi_one_and_cannot_be_forced_to_boot_as_one() {
        let rom = relift_nds_formats::synth::rom(&Default::default());
        assert!(!check_console(&rom, None).unwrap());
        assert!(!check_console(&rom, Some(Console::Ds)).unwrap());
        assert!(check_console(&rom, Some(Console::Dsi)).is_err());
    }

    #[test]
    fn an_enhanced_image_boots_as_either_console() {
        let rom = dsi_rom(Default::default());
        assert!(check_console(&rom, None).unwrap());
        assert!(!check_console(&rom, Some(Console::Ds)).unwrap());
        assert!(check_console(&rom, Some(Console::Dsi)).unwrap());
    }

    #[test]
    fn an_exclusive_image_refuses_ds_mode_and_says_why() {
        let rom = dsi_rom(relift_nds_formats::synth::DsiSpec {
            unit_code: 3,
            ..Default::default()
        });
        assert!(check_console(&rom, None).unwrap());
        assert!(check_console(&rom, Some(Console::Dsi)).unwrap());
        let e = check_console(&rom, Some(Console::Ds))
            .unwrap_err()
            .to_string();
        assert!(e.contains("DSi-exclusive") && e.contains("DS mode"), "{e}");
    }

    #[test]
    fn an_image_with_encrypted_dsi_binaries_is_refused() {
        let mut x = 1u64;
        let noise: Vec<u8> = (0..0x1000)
            .map(|_| {
                x ^= x << 13;
                x ^= x >> 7;
                x ^= x << 17;
                (x >> 24) as u8
            })
            .collect();
        let rom = dsi_rom(relift_nds_formats::synth::DsiSpec {
            flags: 3,
            arm9i: noise,
            modcrypt1_size: 0x1000,
            ..Default::default()
        });
        let e = check_console(&rom, None).unwrap_err().to_string();
        assert!(e.contains("modcrypted") && e.contains("decrypted"), "{e}");
    }

    #[test]
    fn the_nds_table_gives_the_run_options() {
        let t: toml::Table = "[nds]\nmax_ticks = 5\npeek = [0x2100000, 16]\n"
            .parse()
            .unwrap();
        assert_eq!(
            run_args(t.get("nds")),
            ["--max-ticks", "5", "--peek", "0x2100000", "--peek", "0x10"]
        );
        let none: toml::Table = "[nds]\nmax_ticks = 0\n".parse().unwrap();
        assert!(run_args(none.get("nds")).is_empty());
    }
}
