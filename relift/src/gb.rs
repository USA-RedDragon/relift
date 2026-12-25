//! The Game Boy and Game Boy Color stage: `relift import` of a cartridge
//! ROM, `relift build` of a native program from it, and `relift run`.
//!
//! The import copies the ROM into the project's import directory and
//! writes `relift.toml` with `guest = "gb"` and where the ROM came from. The
//! build applies the ROM-hack patches given as mods, finds the functions
//! with `relift-gb-analyze`, lifts them into one unit per bank
//! (`relift-gb`), and links them with the runtime's core, SM83 and Game
//! Boy layers and the device library (`guests/gb/devices`, built with
//! cargo into the cache). The battery save lives next to the imported ROM
//! as a raw `.sav`.

use std::path::{Path, PathBuf};

use relift_gb::program::Save;
use relift_progress::{Line, Paint, duration, noun};

use crate::cross;
use crate::import::{BoxError, cache_root, import_dir_value};
use crate::layers::{Layers, compile_layers};
use crate::settings::Settings;
use crate::ui::Ui;

use relift_gb::LIFTED_OPT;

/// The ROM's file name in the import directory.
const ROM_FILE: &str = "rom.gb";

/// The file in the import directory where the program adds the ROM
/// locations it ran without lifted code; the next build lifts them.
const LEARNED_FILE: &str = "learned.txt";

/// Whether `path` is a Game Boy cartridge image: a file whose header
/// decodes, with the Nintendo logo or a `.gb`, `.gbc` or `.sgb` name.
#[must_use]
pub fn is_rom(path: &Path) -> bool {
    let named = path
        .extension()
        .and_then(|e| e.to_str())
        .is_some_and(|e| ["gb", "gbc", "sgb", "cgb"].contains(&e.to_ascii_lowercase().as_str()));
    crate::guests::header::<{ relift_gb_formats::header::HEADER_END }>(path).is_some_and(
        |(rom, _)| named || relift_gb_formats::Header::parse(&rom).is_ok_and(|h| h.logo_ok),
    )
}

/// The hardware a ROM starts on: a Game Boy Color for a cartridge whose
/// CGB flag (`$0143`) knows it, else the original Game Boy.
#[must_use]
pub fn default_model(rom: &[u8]) -> &'static str {
    if is_color(rom) { "cgb" } else { "dmg" }
}

fn is_color(rom: &[u8]) -> bool {
    rom.get(0x143).is_some_and(|b| b & 0x80 != 0)
}

/// The header title, or the raw title bytes when the header does not
/// decode (an unknown cartridge type).
fn title(rom: &[u8]) -> String {
    match relift_gb_formats::Header::parse(rom) {
        Ok(h) => h.title,
        Err(_) => rom
            .get(0x134..0x143)
            .unwrap_or_default()
            .iter()
            .take_while(|b| **b != 0)
            .map(|&b| {
                if (0x20..0x7F).contains(&b) {
                    char::from(b)
                } else {
                    '?'
                }
            })
            .collect(),
    }
}

fn quote(s: &str) -> String {
    toml::Value::String(s.into()).to_string()
}

/// `relift import` of the ROM at `path` into the project in the working
/// directory.
///
/// # Errors
///
/// The ROM cannot be read or its header does not decode, or the import
/// directory or `relift.toml` cannot be written.
pub fn import(settings: &Settings, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    let rom = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let h = relift_gb_formats::Header::parse(&rom);
    if let Err(e) = &h {
        ui.note(&Line::new().paint(
            Paint::Yellow,
            format!("ROM header: {e}; the ROM runs without discovery"),
        ));
    }
    let out = crate::import::import_dir(settings, Path::new("."))?;
    std::fs::create_dir_all(&out)?;
    relift_cache::write_if_changed(&out.join(ROM_FILE), &rom)?;
    let source = crate::paths::canonical(path)?;
    let sha: String = relift_switch_formats::sha256(&rom)
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect();
    let text = format!(
        "# The project file, written by relift import.\n\n[game]\nguest = \"gb\"\ntitle = {}\nversion = {}\nimport_dir = {}\nrom = {}\nrom_sha256 = \"{sha}\"\nmodel = \"{}\"\n",
        quote(&title(&rom)),
        rom.get(0x14C).copied().unwrap_or(0),
        quote(&import_dir_value(settings, &out)?),
        quote(&source.display().to_string()),
        default_model(&rom)
    );
    let manifest = Path::new("relift.toml");
    let wrote = crate::projectfile::write_stub(manifest, &text)?;
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " {} ({}, {} bytes, {}), into {}{}, {}",
        title(&rom),
        h.as_ref().map_or("unknown cartridge type", |h| h.mapper.kind.name()),
        rom.len(),
        if is_color(&rom) {
            "Game Boy Color"
        } else {
            "Game Boy"
        },
        out.display(),
        if wrote { "; wrote relift.toml" } else { "" },
        duration(ui.elapsed())
    )));
    Ok(())
}

struct Project {
    rom: Vec<u8>,
    dir: PathBuf,
    source: PathBuf,
    model: String,
}

pub(crate) fn check_original(settings: &Settings) -> Result<(), BoxError> {
    project(settings).map(drop)
}

/// The verified cartridge bounds for SM83 hook offsets, before lifting.
pub(crate) fn mod_rom_len(settings: &Settings) -> Result<u64, BoxError> {
    let p = project(settings)?;
    relift_gb_formats::Header::parse(&p.rom)?;
    Ok(p.rom.len() as u64)
}

fn project(settings: &Settings) -> Result<Project, BoxError> {
    let t = crate::cartridge::manifest()?;
    let g = t.get("game").ok_or("relift.toml has no [game]")?;
    let s = |k: &str| g.get(k).and_then(|v| v.as_str()).map(String::from);
    let import_dir = || crate::import::import_dir_of(settings, g.as_table());
    let dir = crate::cli::originals()
        .is_empty()
        .then(import_dir)
        .transpose()?;
    let input = crate::cartridge::Input::read(g, ROM_FILE, dir.as_deref())?;
    input.verify(&input.bytes)?;
    Ok(Project {
        rom: input.bytes,
        dir: match dir {
            Some(dir) => dir,
            None => import_dir()?,
        },
        source: input.source,
        model: s("model").unwrap_or_else(|| "cgb".into()),
    })
}

/// The learned file of the Game Boy project in the working directory,
/// which the next build lifts from.
///
/// # Errors
///
/// No `relift.toml` or no import.
pub fn learned_file(settings: &Settings) -> Result<PathBuf, BoxError> {
    Ok(project(settings)?.dir.join(LEARNED_FILE))
}

/// The cache folder of a device library build.
fn device_target_dir(settings: &Settings, triple: Option<&str>) -> Result<PathBuf, BoxError> {
    Ok(cache_root(settings)?.join(match triple {
        Some(t) => format!("gb-devices-{t}"),
        None => "gb-devices".to_string(),
    }))
}

fn device_library_path(settings: &Settings, triple: Option<&str>) -> Result<PathBuf, BoxError> {
    let dir = device_target_dir(settings, triple)?;
    let dir = triple.map_or(dir.clone(), |t| dir.join(t));
    Ok(dir.join("release").join(device_library_name(
        cfg!(all(windows, target_env = "msvc")) && triple.is_none(),
    )))
}

fn device_library_name(msvc: bool) -> &'static str {
    if msvc {
        "relift_gb_devices.lib"
    } else {
        "librelift_gb_devices.a"
    }
}

/// Runtime components carry the device library for each supported target.
/// Source checkouts build it with Cargo into the cache. It holds rustyboi's
/// CPU interpreter: a development program runs unlifted code on it, and a
/// release program runs code written at run time (the runtime decides).
fn device_library(
    settings: &Settings,
    rt: &Path,
    triple: Option<&str>,
) -> Result<PathBuf, BoxError> {
    let target = triple.unwrap_or(env!("RELIFT_TARGET"));
    let prebuilt = rt
        .join("lib")
        .join(target)
        .join(device_library_name(target.ends_with("-msvc")));
    if prebuilt.try_exists()? {
        return Ok(prebuilt);
    }
    let manifest = rt
        .join("..")
        .join("guests")
        .join("gb")
        .join("devices")
        .join("Cargo.toml");
    if !manifest.is_file() {
        return Err(format!(
            "{}: the device library sources are missing",
            manifest.display()
        )
        .into());
    }
    let target = device_target_dir(settings, triple)?;
    let lib = device_library_path(settings, triple)?;
    let mut cmd = relift_proc::command("cargo");
    cmd.args([
        "build",
        "--release",
        "--locked",
        "--quiet",
        "--manifest-path",
    ])
    .arg(&manifest)
    .current_dir(manifest.parent().unwrap_or(rt))
    .env("CARGO_TARGET_DIR", &target);
    if let Some(t) = triple {
        cmd.args(["--target", t]);
    }
    let out = cmd
        .output()
        .map_err(|e| format!("cargo (for the Game Boy device library): {e}"))?;
    if !out.status.success() || !lib.is_file() {
        let err = String::from_utf8_lossy(&out.stderr);
        let hint = match triple {
            Some(t)
                if err.contains("can't find crate for `std`")
                    || err.contains("may not be installed") =>
            {
                format!("; the Rust std for {t} is missing: run `rustup target add {t}`")
            }
            _ => String::new(),
        };
        return Err(format!(
            "building the Game Boy device library failed ({}){hint}\n{}",
            out.status,
            err.trim_end()
        )
        .into());
    }
    Ok(lib)
}

/// What a build produced.
pub struct Built {
    /// The program.
    pub exe: PathBuf,
    /// The ROM the save belongs next to.
    pub source: PathBuf,
    /// The title the game goes by, empty when it has none.
    pub title: String,
    /// The build for another target, when there is one.
    pub cross: Option<cross::Build>,
    pub(crate) screenfx_llvm: bool,
}

/// `relift build` of the Game Boy project in the working directory, with
/// the ROM-hack patches `mods` (IPS, UPS or BPS) applied in order. A
/// release build lifts what the analysis finds and nothing more: it leaves
/// the learned file of earlier dev runs out.
///
/// # Errors
///
/// No import, a patch that does not apply, a ROM the analysis refuses, or
/// a failed compile or link.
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

// The launcher and standalone viewer select the data root from this export.
fn wasi_save_marker(original: [u8; 32]) -> String {
    let hex: String = original.iter().map(|b| format!("{b:02x}")).collect();
    format!(
        "\n__attribute__((export_name(\"relift_save_v1_gb_{hex}\"))) void rl_gb_save_id(void) {{}}\n"
    )
}

fn build_for(
    settings: &Settings,
    mods: &[PathBuf],
    release: bool,
    target: Option<cross::Target>,
    wasi: bool,
    ui: &mut Ui,
) -> Result<Built, BoxError> {
    let p = project(settings)?;
    let (name, host_out) = crate::build::project_out(settings)?;
    let host_out = if wasi {
        host_out.with_file_name("wasm32-wasip1")
    } else {
        host_out
    };
    let cross = target
        .map(|t| cross::Build::prepare(settings, t, &name, 0))
        .transpose()?;
    let marker = wasi.then(|| wasi_save_marker(relift_switch_formats::sha256(&p.rom)));
    let (rom, hack, mods_section) = crate::mods::rom::patched(
        p.rom,
        mods,
        crate::guests::of_project()?
            .and_then(|g| g.rom_patches)
            .ok_or("the project's guest takes no ROM patches")?
            .identity,
        ui,
        false,
    )?;
    let out = match &cross {
        Some(c) => host_out.with_file_name(c.name()),
        None => host_out,
    };
    let cdir = out.join("c");
    std::fs::create_dir_all(&cdir)?;
    ui.title(&format!(
        "relift build: {name} ({}, {} KiB, {})",
        title(&rom),
        rom.len() / 1024,
        cross.as_ref().map_or_else(
            || if wasi {
                "wasm32-wasip1".to_string()
            } else {
                format!("{}-{}", std::env::consts::OS, std::env::consts::ARCH)
            },
            |c| c.name().to_string()
        )
    ));
    let row = ui.row("rom");
    let learn = p.dir.join(LEARNED_FILE);
    let learned = if release {
        relift_gb::program::Learned::default()
    } else {
        std::fs::read_to_string(&learn)
            .map(|t| relift_gb::program::read_learned(&t))
            .unwrap_or_default()
    };
    let seen = &learned.rom;
    let report = match crate::ui::discover(ui, row, "analyze", "in ROM", |_| {
        relift_gb_analyze::analyze_with(&rom, seen)
    }) {
        Ok(r) => {
            ui.done(
                row,
                Line::new().text(format!(
                    "{}, {} unresolved{}",
                    noun(r.functions.len() as u64, "function"),
                    r.unresolved.len(),
                    if seen.is_empty() {
                        String::new()
                    } else {
                        format!(", {} seen at run time", seen.len())
                    }
                )),
            );
            Some(r)
        }
        Err(e) => {
            ui.done(
                row,
                Line::new().paint(
                    Paint::Yellow,
                    format!("{e}; every instruction runs on the device library's CPU"),
                ),
            );
            None
        }
    };
    ui.begin(row, "lift");
    let image_id = relift_switch_formats::sha256(&rom);
    let mods = crate::mods::guest::read_project(crate::mods::cpus::SM83, &["rom"])?;
    let hook_src = |unit: u32, entry, insts: &[(u64, bool)]| {
        mods.hooks_of(entry, insts, &|module, off| {
            if module != "rom" || off >= rom.len() as u64 {
                return None;
            }
            if off < 0x4000 {
                return (unit == relift_gb::program::FIXED).then_some(off);
            }
            (u64::from(unit) == off / 0x4000).then_some(0x4000 + off % 0x4000)
        })
    };
    let lifted = match &report {
        Some(r) => {
            let keys = relift_gb::program::every_unit(&rom);
            let ram: Vec<(u16, u16)> = learned
                .ram
                .iter()
                .copied()
                .chain(r.ram_ops.ops.iter().map(|o| (o.addr, o.key)))
                .collect::<std::collections::BTreeSet<_>>()
                .into_iter()
                .collect();
            let ram = relift_gb::program::complete_ram_slots(&ram, relift_gb_analyze::MAX_KEYS);
            let mut l = relift_gb::program::lift_with_hooks(
                &rom,
                r,
                &ram,
                image_id,
                &keys,
                (!mods.is_empty()).then_some(&hook_src as relift_gb::program::Hooks<'_>),
            );
            let live: Vec<_> = r
                .ram_ops
                .live
                .iter()
                .map(|&(bank, addr, k)| (relift_gb_analyze::Loc { bank, addr }, k))
                .collect();
            relift_gb::program::lift_live(&live, image_id, &mut l);
            l.sleds.extend(
                r.ram_ops
                    .sleds
                    .iter()
                    .map(|&(s, e)| (relift_gb::program::RAM_UNIT, s, e)),
            );
            l.sleds.extend(
                r.ram_ops
                    .unbound
                    .iter()
                    .map(|&(s, e)| (relift_gb::program::RT_RANGE, s, e)),
            );
            l
        }
        None => relift_gb::program::lift_nothing(image_id),
    };
    mods.check_placed()?;
    let mut files = Vec::new();
    let mut unlifted_list = String::new();
    for u in &lifted.unlifted {
        unlifted_list.push_str(&format!(
            "{:03x}:{:04x}  {:06x}  {}\n",
            u.at.bank, u.at.addr, u.failure.insn, u.failure.message
        ));
    }
    for u in lifted.units.iter().filter(|u| !u.output.files.is_empty()) {
        let dir = cdir.join(&u.dir);
        std::fs::create_dir_all(&dir)?;
        for f in &u.output.files {
            let path = dir.join(&f.name);
            relift_cache::write_if_changed(&path, f.text.as_bytes())?;
            if f.name.ends_with(".c") {
                files.push(path);
            }
        }
        let prelude = dir.join(relift_emit::PRELUDE_NAME);
        relift_cache::write_if_changed(&prelude, relift_emit::PRELUDE.as_bytes())?;
    }
    let undefined: usize = lifted.units.iter().map(|u| u.output.undefined).sum();
    ui.done(
        row,
        Line::new().text(format!(
            "{} in {}, {} not lifted, {} left to dispatch, {}",
            noun(
                lifted.units.iter().map(|u| u.functions as u64).sum(),
                "function"
            ),
            noun(lifted.units.len() as u64, "unit"),
            lifted.unlifted.len().max(undefined),
            lifted.filler,
            noun(lifted.sleds.len() as u64, "nop sled")
        )),
    );
    let unlifted_file = out.join("unlifted.txt");
    relift_cache::write_if_changed(&unlifted_file, unlifted_list.as_bytes())?;
    let source = p.source.to_string_lossy();
    let save = if wasi {
        Save::File("")
    } else if cross.is_some() {
        Save::File("battery.sav")
    } else if source.is_empty() {
        Save::File("")
    } else {
        Save::BesideRom(&source)
    };
    let mut prog = Vec::new();
    relift_cache::write_if_changed(&cdir.join("rom.bin"), &rom)?;
    for (n, text) in [
        (
            "rom.c",
            relift_gb::program::rom_c(&rom) + marker.as_deref().unwrap_or_default(),
        ),
        (
            "program.c",
            relift_gb::program::program_c_with_mods(
                &lifted.units,
                &lifted.sleds,
                &lifted.ram,
                &lifted.halt_bug,
                &lifted.live,
                &relift_gb::program::Program {
                    title: &name,
                    model: &p.model,
                    save,
                    entry: cross
                        .as_ref()
                        .map_or(relift_guest::Entry::Main, cross::Build::entry),
                    learn: &if wasi {
                        String::new()
                    } else {
                        learn.display().to_string()
                    },
                },
                !mods.is_empty(),
            ),
        ),
    ] {
        let path = cdir.join(n);
        relift_cache::write_if_changed(&path, text.as_bytes())?;
        prog.push(path);
    }
    let mut game_settings = crate::game_settings::read(Path::new("relift.toml"))?;
    game_settings.extend(mods.settings());
    mods.check_settings(&game_settings)?;
    prog.extend(mods.write_program_units(&cdir, &[("rom".into(), 0)], false)?);
    // The browser compiles the emitted C itself, including the hook table and
    // the setting declarations that gate each bundled hook.
    if wasi {
        prog.push(crate::wasm_c::write_settings(&cdir, &game_settings)?);
    }
    if wasi && !crate::wasm_c::can_compile() {
        ui.summary(&Line::new().text(crate::wasm_c::stopped_at_c(&out)));
        return Ok(Built {
            exe: PathBuf::new(),
            source: p.source,
            title: name,
            cross: None,
            screenfx_llvm: false,
        });
    }
    if wasi {
        let runtime = crate::build::runtime_dir(settings)?;
        let lib = device_library(settings, &runtime, Some("wasm32-wasip1"))?;
        let zig = crate::build::tool(&settings.toolchain.zig, "zig")
            .ok_or("wasm32-wasip1 needs zig cc")?;
        let exe = std::env::current_dir()?.join("program.wasm");
        let mut cc = relift_proc::command(zig);
        cc.args([
            "cc",
            "-target",
            "wasm32-wasi",
            "-mcpu=generic",
            "-mtail-call",
            "-std=gnu11",
            "-O2",
            "-ffp-contract=off",
            "-D_WASI_EMULATED_MMAN",
            "-D_GNU_SOURCE",
            "-I.",
        ]);
        cc.args(lifted_only(release));
        for inc in WASI_INCLUDE {
            cc.arg("-I").arg(runtime.join(inc));
        }
        let sources = crate::wasm_c::console_sources(&runtime)
            .chain(wasi_platform_sources(&runtime))
            .chain(files)
            .chain(prog)
            .collect::<Vec<_>>();
        cc.current_dir(&out)
            .args(["-lwasi-emulated-mman", "-lwasi-emulated-signal"]);
        crate::wasm_c::link(&mut cc, &out, &sources, &[lib], &exe)?;
        ui.summary(&Line::new().text(format!("output: {}", exe.display())));
        return Ok(Built {
            exe,
            source: p.source,
            title: name,
            cross: None,
            screenfx_llvm: false,
        });
    }
    let platform = if is_color(&rom) { "gbc" } else { "gb" };
    let mut ports = relift_input::native_ports(platform)?;
    if cross.is_some()
        && let Some(t) = relift_input::touchpad_port(platform)
    {
        ports.add_port(t)?;
    }
    let mut mods_section = mods_section;
    mods_section.bundled = mods.bundled_keys();
    let mut doc = crate::info::handheld_document(
        &name,
        &rom,
        game_settings.clone(),
        &ports,
        mods_section.clone(),
        hack.as_ref(),
    )
    .or_else(|_| {
        let mut fixed = rom.clone();
        if let Some(b) = fixed.get_mut(0x147) {
            *b = 0;
        }
        crate::info::handheld_document(
            &name,
            &fixed,
            game_settings.clone(),
            &ports,
            mods_section,
            hack.as_ref(),
        )
    })?;
    let defaults =
        crate::game_settings::take_defaults(Path::new("relift.toml"), &mut doc.settings.runtime)?;
    crate::kind::stamp(&mut doc)?;
    crate::cpu::stamp(&mut doc, settings, cross.is_none())?;
    let info_c = cdir.join(crate::info::C_FILE);
    relift_cache::write_if_changed(&info_c, crate::info::c_file(&doc).as_bytes())?;
    prog.push(info_c);
    prog.extend(crate::winres::write(
        &cdir,
        doc.identity.title(&[]).unwrap_or(&name),
        doc.identity.icon.as_ref(),
    )?);
    let settings_c = cdir.join("game_settings.c");
    relift_cache::write_if_changed(
        &settings_c,
        (crate::game_settings::generate_c(&game_settings)
            + &crate::game_settings::defaults_c(&defaults))
            .as_bytes(),
    )?;
    prog.push(settings_c);
    let screenfx_llvm = compile(
        settings,
        &out,
        &cdir,
        &files,
        &prog,
        (release, cross.as_ref()),
        ui,
    )?;
    let exe = match &cross {
        Some(c) => out.join(c.program(&crate::progname::stem())),
        None => out.join(crate::progname::program()),
    };
    ui.summary(&Line::new().paint(Paint::Green, "built").text(format!(
        " {}, {} instructions not lifted, {} in all",
        noun(
            lifted.units.iter().map(|u| u.functions as u64).sum(),
            "function"
        ),
        lifted.unlifted.len(),
        duration(ui.elapsed())
    )));
    ui.summary(&Line::new().text(format!("  output: {}", exe.display())));
    Ok(Built {
        exe,
        source: p.source,
        title: doc.identity.title(&[]).unwrap_or(&name).to_string(),
        cross,
        screenfx_llvm,
    })
}

pub(crate) const WASI_INCLUDE: &[&str] = &[
    "core",
    "core/include",
    "cpus/sm83",
    "cpus/sm83/include",
    "guests/gb",
    "guests/gb/exact",
    "guests/gb/exact/include",
    "host/wasm",
];

pub(crate) fn wasi_platform_sources(runtime: &Path) -> impl Iterator<Item = PathBuf> {
    include_str!("../../runtime/host/wasm/console-gb-sources.txt")
        .lines()
        .map(|src| runtime.join(src))
}

/// The Game Boy runtime: compiled from a copy in the cache, with the
/// device library the program links.
pub(crate) const GB_LAYERS: Layers = Layers {
    dirs: &["core", "cpus/sm83", "guests/gb/exact"],
    files: &[
        "guests/gb/gameid.c",
        "guests/gb/ports_gen.c",
        "guests/gb/touchpad.c",
    ],
    mirror: &[
        "core",
        "cpus/sm83",
        "guests/gb",
        "host/android_display.c",
        "host/code_failure.h",
        "host/code_lock.h",
        "host/code_park.h",
        "host/code_swap.h",
        "host/code_threads.h",
        "host/code_trap.h",
        "host/metalfx.m",
        "host/menu_rmlui.cpp",
        "host/android_sdl3.c",
        "host/apple_availability.c",
        "host/audio_sdl3.c",
        "host/data_sdl3.c",
        "host/ios_sdl3.c",
        "host/opus_libopus.c",
        "host/window_sdl3.c",
        "third_party/renderdoc",
    ],
    lifted_inc: &[
        "core/include",
        "cpus/sm83/include",
        "guests/gb/exact/include",
    ],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/sm83/include",
        "cpus/sm83",
        "guests/gb",
        "guests/gb/exact",
        "guests/gb/exact/include",
    ],
    lifted_opt: LIFTED_OPT,
    release_lifted_opt: Some(LIFTED_OPT),
    lifted_extra_flags: &["-mllvm", "-enable-machine-outliner=always"],
    omit_release_line_tables: true,
    cache: "gb-runtime",
    rt_defines: lifted_only,
    libraries: Some(devices),
    ..Layers::BASE
};

const GB_WINDOWS_LAYERS: Layers = Layers {
    lifted_extra_flags: &[],
    ..GB_LAYERS
};

/// A release program's runtime runs lifted code, and the interpreter only
/// for code written at run time.
fn lifted_only(release: bool) -> Vec<String> {
    release
        .then(|| "-DRL_GB_LIFTED_ONLY".to_string())
        .into_iter()
        .collect()
}

fn devices(
    settings: &Settings,
    rt: &Path,
    triple: Option<&str>,
    _release: bool,
) -> Result<Vec<PathBuf>, BoxError> {
    Ok(vec![device_library(settings, rt, triple)?])
}

fn compile(
    settings: &Settings,
    out: &Path,
    cdir: &Path,
    lifted: &[PathBuf],
    prog: &[PathBuf],
    (release, cross): (bool, Option<&cross::Build>),
    ui: &mut Ui,
) -> Result<bool, BoxError> {
    let layers = if cfg!(windows) && cross.is_none() {
        &GB_WINDOWS_LAYERS
    } else {
        &GB_LAYERS
    };
    compile_layers(
        settings,
        out,
        cdir,
        (lifted, prog),
        (layers, &[]),
        (release, cross),
        ui,
    )
}

/// `relift run` of the Game Boy project: builds, then runs the program
/// with its save next to the imported ROM. Returns the exit code.
///
/// # Errors
///
/// As [`build`], or the program cannot start.
pub fn run(settings: &Settings, ui: &mut Ui) -> Result<i32, BoxError> {
    let built = build(settings, &[], false, None, ui)?;
    let status = relift_proc::command(&built.exe).status()?;
    Ok(status.code().unwrap_or(128))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn wasi_save_marker_uses_the_original_rom_digest() {
        let marker = wasi_save_marker([0x0a; 32]);
        assert!(marker.contains(&format!(
            "export_name(\"relift_save_v1_gb_{}\")",
            "0a".repeat(32)
        )));
        assert_ne!(marker, wasi_save_marker([0x0b; 32]));
    }

    #[test]
    fn wasi_links_the_guest_touchpad_with_the_gb_host() {
        let runtime = Path::new("runtime");
        for src in ["host/wasm/gb.c", "guests/gb/touchpad.c"] {
            let path = runtime.join(src);
            assert_eq!(
                wasi_platform_sources(runtime)
                    .filter(|source| *source == path)
                    .count(),
                1,
                "{src}"
            );
        }
    }

    #[test]
    fn gb_lifted_c_uses_size_optimization_and_machine_outlining() {
        let base = ["-std=c11".to_string(), "-O2".to_string()];
        for release in [false, true] {
            for cross in [false, true] {
                let flags = GB_LAYERS.lifted_flags(&base, release, cross, true);
                assert_eq!(
                    flags
                        .iter()
                        .filter(|f| f.starts_with("-O"))
                        .map(String::as_str)
                        .collect::<Vec<_>>(),
                    ["-Os"],
                    "release={release}, cross={cross}: {flags:?}",
                );
                assert!(
                    flags
                        .windows(2)
                        .any(|f| f == ["-mllvm", "-enable-machine-outliner=always"])
                );
            }
        }
    }

    #[test]
    fn gb_lifted_c_omits_release_line_tables() {
        let base = ["-O2".to_string()];
        let flags = |release, cross, line_tables| {
            GB_LAYERS.lifted_flags(&base, release, cross, line_tables)
        };
        for line_tables in [false, true] {
            assert!(flags(true, false, line_tables).iter().any(|f| f == "-g0"));
            assert!(
                !flags(true, false, line_tables)
                    .iter()
                    .any(|f| f == "-gline-tables-only")
            );
        }
        assert!(
            flags(false, false, true)
                .iter()
                .any(|f| f == "-gline-tables-only")
        );
        assert!(flags(false, false, false).iter().any(|f| f == "-g0"));
        for release in [false, true] {
            assert!(
                !flags(release, true, true)
                    .iter()
                    .any(|f| f.starts_with("-g"))
            );
        }
        assert!(
            Layers::BASE
                .lifted_flags(&base, true, false, true)
                .iter()
                .any(|f| f == "-gline-tables-only")
        );
    }

    #[test]
    fn packaged_devices_select_the_exact_target_without_cargo_sources() {
        let settings = configulator::Configulator::<Settings>::new()
            .load()
            .unwrap();
        let root = std::env::temp_dir().join(format!("gb-devices-{}", std::process::id()));
        let rt = root.join("runtime");
        for triple in [None, Some("aarch64-linux-android")] {
            let target = triple.unwrap_or(env!("RELIFT_TARGET"));
            let dir = rt.join("lib").join(target);
            std::fs::create_dir_all(&dir).unwrap();
            let lib = dir.join(device_library_name(target.ends_with("-msvc")));
            relift_cache::write_if_changed(&lib, b"!<arch>\n").unwrap();
            assert_eq!(device_library(&settings, &rt, triple).unwrap(), lib);
        }
        assert!(device_library(&settings, &rt, Some("wasm32-wasip1")).is_err());
        std::fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn the_device_library_is_a_lib_only_for_the_msvc_abi() {
        assert_eq!(device_library_name(true), "relift_gb_devices.lib");
        assert_eq!(device_library_name(false), "librelift_gb_devices.a");
    }

    #[test]
    fn a_header_without_a_known_name_or_the_logo_is_not_a_rom() {
        let d = Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("../target/tmp")
            .join(format!("gb-is-rom-{}", std::process::id()));
        std::fs::create_dir_all(&d).unwrap();
        let mut rom = vec![0u8; 0x8000];
        rom[0x147] = 0;
        let bin = d.join("x.bin");
        let gb = d.join("x.gb");
        relift_cache::write_if_changed(&bin, &rom).unwrap();
        relift_cache::write_if_changed(&gb, &rom).unwrap();
        assert!(!is_rom(&bin));
        assert!(is_rom(&gb));
        assert!(!is_rom(&d));
        std::fs::remove_dir_all(&d).unwrap();
    }
}
