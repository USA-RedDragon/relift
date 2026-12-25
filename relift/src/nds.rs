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

use std::path::{Path, PathBuf};

use relift_progress::{Line, Paint, duration, noun};

use crate::cross;
use crate::gb::Built;
use crate::import::BoxError;
use crate::layers::{Layers, compile_layers};
use crate::settings::Settings;
use crate::ui::Ui;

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
pub(crate) const NDS_LAYERS: Layers = Layers {
    dirs: &["core", "cpus/arm32", "guests/nds", "guests/nds/run"],
    lifted_inc: &[
        "core/include",
        "cpus/arm32/include",
        "guests/nds/run/include",
    ],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/arm32/include",
        "cpus/arm32",
        "guests/nds",
        "guests/nds/run",
        "guests/nds/run/include",
    ],
    lifted_opt: LIFTED_OPT,
    cache: "nds-runtime",
    cx16: false,
    far_cold: true,
    ..Layers::BASE
};

/// Whether `path` is a decrypted Nintendo DS cartridge image: a file whose
/// header has a correct CRC and whose name ends in `.nds`, or whose logo
/// checks.
#[must_use]
pub fn is_rom(path: &Path) -> bool {
    let named = path
        .extension()
        .and_then(|e| e.to_str())
        .is_some_and(|e| e.eq_ignore_ascii_case("nds"));
    crate::guests::header::<{ relift_nds_formats::header::HEADER_LEN }>(path)
        .is_some_and(|(rom, _)| is_rom_image(&rom, named))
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
pub fn import(settings: &Settings, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    let rom = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let h =
        relift_nds_formats::Header::parse(&rom).map_err(|e| format!("{}: {e}", path.display()))?;
    let out = crate::import::import_dir(settings, Path::new("."))?;
    std::fs::create_dir_all(&out)?;
    relift_cache::write_if_changed(&out.join(ROM_FILE), &rom)?;
    let title = cartridge_title(&rom, &h.title);
    let source = crate::paths::canonical(path)?;
    let sha = relift_nds_formats::checksum::hex(&relift_nds_formats::checksum::sha256(&rom));
    let text = format!(
        "# The project file, written by relift import.\n\n[game]\nguest = \"nds\"\ntitle = {}\ngame_code = {}\nversion = {}\nimport_dir = {}\nrom = {}\nrom_sha256 = \"{sha}\"\n\n# The run: ticks of the 67 MHz ARM9 clock after which the program stops\n# with a report (0: never), and ARM9 words it prints at the end.\n[nds]\nmax_ticks = 0\npeek = []\n",
        quote(&title),
        quote(&h.game_code),
        h.version,
        quote(&out.display().to_string()),
        quote(&source.display().to_string()),
    );
    let manifest = Path::new("relift.toml");
    let wrote = crate::projectfile::write_stub(manifest, &text)?;
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " {} ({}, {} bytes, Nintendo DS), into {}{}, {}",
        title,
        h.game_code,
        rom.len(),
        out.display(),
        if wrote { "; wrote relift.toml" } else { "" },
        duration(ui.elapsed())
    )));
    Ok(())
}

/// The project: the image, its title and the run options of `[nds]`.
struct Project {
    image_id: [u8; 32],
    rom: Vec<u8>,
    title: String,
    args: Vec<String>,
    slot1: Vec<PathBuf>,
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
    let root = crate::paths::canonical(root)?;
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
        let file = crate::paths::canonical(root.join(path))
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

pub(crate) fn check_original() -> Result<(), BoxError> {
    project().map(drop)
}

fn project() -> Result<Project, BoxError> {
    let t = crate::cartridge::manifest()?;
    let g = t.get("game").ok_or("relift.toml has no [game]")?;
    let s = |k: &str| g.get(k).and_then(|v| v.as_str()).map(String::from);
    let input = crate::cartridge::Input::read(g, ROM_FILE, None)?;
    Ok(Project {
        image_id: input.verify(&input.bytes)?,
        rom: input.bytes,
        title: s("title").unwrap_or_default(),
        args: run_args(t.get("nds")),
        slot1: slot1_sources(t.get("nds"), Path::new("."))?,
    })
}

/// The program's options from an `[nds]` table.
fn run_args(nds: Option<&toml::Value>) -> Vec<String> {
    let mut args = Vec::new();
    let Some(nds) = nds else {
        return args;
    };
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

/// `relift build` of the Nintendo DS project in the working directory, for
/// this host or for `target`. A `release` build compiles lifted code at
/// [`crate::build::RELEASE_LIFTED_OPT`] and writes stop reports to the
/// user's folder, a dev build (`relift run`) compiles at -O0; a build for
/// another target is a release build and keeps its save in the app's own
/// folder.
///
/// # Errors
///
/// No import, a target whose tools are missing, an image whose units do not
/// read, or a failed compile or link.
pub fn build(
    settings: &Settings,
    mods: &[PathBuf],
    release: bool,
    target: Option<cross::Target>,
    ui: &mut Ui,
) -> Result<Built, BoxError> {
    build_for(settings, mods, release, target, false, ui)
}

pub(crate) fn build_wasi(
    settings: &Settings,
    mods: &[PathBuf],
    release: bool,
    ui: &mut Ui,
) -> Result<(), BoxError> {
    build_for(settings, mods, release, None, true, ui).map(|_| ())
}

/// The browser can read this export before instantiation, without running
/// guest code. Key saves by the original image, not the title or mod set.
fn append_save_identity(c: &mut String, wasi: bool, image_id: &[u8; 32]) {
    if !wasi {
        return;
    }
    let digest = relift_nds_formats::checksum::hex(image_id);
    c.push_str(&format!(
        r#"
__attribute__((export_name("relift_save_v1_nds_{digest}")))
void rl_nds_save_identity(void) {{}}
"#
    ));
}

fn build_for(
    settings: &Settings,
    mods: &[PathBuf],
    release: bool,
    target: Option<cross::Target>,
    wasi: bool,
    ui: &mut Ui,
) -> Result<Built, BoxError> {
    if !mods.is_empty() {
        return Err("mods are not supported for Nintendo DS images yet".into());
    }
    let p = project()?;
    let rom = &p.rom;
    let (name, host_out) = crate::build::project_out(settings)?;
    let cross = target
        .map(|t| cross::Build::prepare(settings, t, &name, 0))
        .transpose()?;
    let out = match &cross {
        Some(c) => host_out.with_file_name(c.name()),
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
        cross.as_ref().map_or_else(
            || if wasi {
                "wasm32-wasip1".into()
            } else {
                format!("{}-{}", std::env::consts::OS, std::env::consts::ARCH)
            },
            |c| c.name().to_string()
        )
    ));
    let row = ui.row("units");
    let units = relift_nds_analyze::Program::read(&parsed).map_err(|e| format!("units: {e}"))?;
    let unit_count = units.units.len() as u64;
    let jobs = relift_build::job_count(settings.jobs) as usize;
    let mut runs = 0;
    let mut max_run = 0;
    let reports = crate::ui::discover_events(
        ui,
        row,
        "analyze",
        &format!("in {}", noun(unit_count, "unit")),
        |send| units.analyze(jobs, &|r| send((r.id, r.runs, r.elapsed))),
        |ui, (id, run, elapsed)| {
            runs += 1;
            let mut event = crate::ui::Discovery::new(runs, if runs == 1 { "run" } else { "runs" })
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
    let cold = settings.emit.cold.then(|| relift_nds::program::Cold {
        piece_bytes: settings.emit.cold_piece_kib as usize * 1024,
    });
    // Module names are C identifiers. Overlay offsets refer to the
    // decompressed image, not the cartridge file or the processor binary.
    let bases: Vec<_> = units
        .units
        .iter()
        .map(|u| (relift_nds::program::hook_module(u.id), u64::from(u.base)))
        .collect();
    let modules: Vec<_> = bases.iter().map(|(name, _)| name.as_str()).collect();
    let mods = crate::mods::guest::read_project(crate::mods::cpus::ARM32, &modules)?;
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
    relift_cache::write_if_changed(&cdir.join("rom.bin"), rom)?;
    let mut prog = Vec::new();
    let blobs: Vec<&[u8]> = lifted.units.iter().map(|u| u.blob.as_slice()).collect();
    let host = relift_nds::program::Host {
        entry: cross
            .as_ref()
            .map_or(relift_guest::Entry::Main, cross::Build::entry),
        save: if cross.is_some() { "battery.sav" } else { "" },
        slot1: !p.slot1.is_empty(),
    };
    let mut program = relift_nds::program::program_c_with_mods(
        &title,
        &lifted.units,
        &p.args,
        host,
        !mods.is_empty(),
    );
    append_save_identity(&mut program, wasi, &p.image_id);
    for (n, text) in [
        ("data.c", relift_nds::program::data_c(rom, &blobs)),
        ("program.c", program),
    ] {
        let path = cdir.join(n);
        relift_cache::write_if_changed(&path, text.as_bytes())?;
        prog.push(path);
    }
    let mut game_settings = crate::game_settings::read(Path::new("relift.toml"))?;
    game_settings.extend(mods.settings());
    mods.check_settings(&game_settings)?;
    prog.extend(mods.write_program_units(&cdir, &bases, false)?);
    let mut ports = relift_input::native_ports("nds")?;
    if cross.is_some()
        && let Some(t) = relift_input::touchpad_port("nds")
    {
        ports.add_port(t)?;
    }
    let mut doc = crate::info::nds_document(&title, rom, game_settings.clone(), &ports)?;
    doc.mods.bundled = mods.bundled_keys();
    let defaults =
        crate::game_settings::take_defaults(Path::new("relift.toml"), &mut doc.settings.runtime)?;
    crate::kind::stamp(&mut doc)?;
    crate::cpu::stamp(&mut doc, settings, !wasi && cross.is_none())?;
    let info_c = cdir.join(crate::info::C_FILE);
    relift_cache::write_if_changed(&info_c, crate::info::c_file(&doc).as_bytes())?;
    prog.push(info_c);
    let settings_c = cdir.join("game_settings.c");
    relift_cache::write_if_changed(
        &settings_c,
        (crate::game_settings::generate_c(&game_settings)
            + &crate::game_settings::defaults_c(&defaults))
            .as_bytes(),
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
        let exe = if crate::wasm_c::can_compile() {
            let runtime = crate::build::runtime_dir(settings)?;
            let exe = std::env::current_dir()?.join("program.wasm");
            let sources: Vec<_> = include_str!("../../runtime/host/wasm/nds-sources.txt")
                .lines()
                .collect();
            crate::wasm_c::compile(
                settings,
                &runtime,
                &crate::wasm_c::Program {
                    host: crate::wasm_c::Host::Jspi,
                    out: &out,
                    exe: &exe,
                    lifted: &files,
                    prog: &prog,
                    runtime: &crate::wasm_c::RuntimePlan {
                        include: NDS_LAYERS.rt_inc,
                        sources: &sources,
                        list: "",
                        globs: &["guests/nds/*.c"],
                    },
                },
            )?;
            ui.summary(&Line::new().text(format!("output: {}", exe.display())));
            exe
        } else {
            ui.summary(&Line::new().text(crate::wasm_c::stopped_at_c(&out)));
            PathBuf::new()
        };
        return Ok(Built {
            exe,
            source: PathBuf::new(),
            title,
            cross: None,
            screenfx_llvm: false,
        });
    }
    let screenfx_llvm = compile_layers(
        settings,
        &out,
        &cdir,
        (&files, &prog),
        (&NDS_LAYERS, &[]),
        (release, cross.as_ref()),
        ui,
    )?;
    let exe = match &cross {
        Some(c) => out.join(c.program(&crate::progname::stem())),
        None => out.join(crate::progname::program()),
    };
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
        cross,
        screenfx_llvm,
    })
}

/// `relift run` of the Nintendo DS project: builds, then runs the program.
/// Returns the exit code.
///
/// # Errors
///
/// As [`build`], or the program cannot start.
pub fn run(settings: &Settings, ui: &mut Ui) -> Result<i32, BoxError> {
    let built = build(settings, &[], false, None, ui)?;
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
