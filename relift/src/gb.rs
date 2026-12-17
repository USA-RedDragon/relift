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

use relift_progress::{Line, Paint, duration, noun};

use crate::cross;
use crate::import::{BoxError, cache_root, import_dir_value};
use crate::layers::{Layers, compile_layers};
use crate::settings::Settings;
use crate::ui::Ui;

/// Optimize each compiled bank for size: in exact mode the device library
/// still does the work at each access and boundary.
const LIFTED_OPT: &str = "-Os";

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

/// The battery save path of the ROM at `rom`: the same name with `.sav`.
#[must_use]
pub fn save_path(rom: &Path) -> PathBuf {
    rom.with_extension("sav")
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

fn project(settings: &Settings) -> Result<Project, BoxError> {
    let t = crate::projectfile::merged(Path::new("relift.toml"))?;
    let g = t.get("game").ok_or("relift.toml has no [game]")?;
    let s = |k: &str| g.get(k).and_then(|v| v.as_str()).map(String::from);
    let dir = crate::import::import_dir_of(settings, g.as_table())?;
    let rom = std::fs::read(dir.join(ROM_FILE)).map_err(|e| {
        format!(
            "{}: {e}; run relift import again",
            dir.join(ROM_FILE).display()
        )
    })?;
    Ok(Project {
        rom,
        dir,
        source: s("rom").map(PathBuf::from).unwrap_or_default(),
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

/// The device library, built with cargo from `guests/gb/devices` into the
/// cache the first time and whenever its sources change. It holds rustyboi's
/// CPU interpreter: a development program runs unlifted code on it, and a
/// release program runs code written at run time (the runtime decides).
fn device_library(
    settings: &Settings,
    rt: &Path,
    triple: Option<&str>,
) -> Result<PathBuf, BoxError> {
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

pub(crate) fn build_wasi(settings: &Settings, ui: &mut Ui) -> Result<(), BoxError> {
    build_for(settings, &[], true, None, true, ui).map(|_| ())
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
    let (rom, hack, mods_section) = crate::mods::rom::patched(p.rom, mods, false, ui, false)?;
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
    ui.begin(row, "analyze");
    let learn = p.dir.join(LEARNED_FILE);
    let learned = if release {
        relift_gb::program::Learned::default()
    } else {
        std::fs::read_to_string(&learn)
            .map(|t| relift_gb::program::read_learned(&t))
            .unwrap_or_default()
    };
    let seen = &learned.rom;
    let report = match relift_gb_analyze::analyze_with(&rom, seen) {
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
            let mut l = relift_gb::program::lift_superset(&rom, r, &ram, image_id, &keys);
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
    let save = if wasi {
        String::new()
    } else if cross.is_some() {
        "battery.sav".to_string()
    } else if p.source.as_os_str().is_empty() {
        String::new()
    } else {
        save_path(&p.source).display().to_string()
    };
    let mut prog = Vec::new();
    relift_cache::write_if_changed(&cdir.join("rom.bin"), &rom)?;
    for (n, text) in [
        ("rom.c", relift_gb::program::rom_c(&rom)),
        (
            "program.c",
            relift_gb::program::program_c(
                &lifted.units,
                &lifted.sleds,
                &lifted.ram,
                &lifted.halt_bug,
                &lifted.live,
                &relift_gb::program::Program {
                    title: &name,
                    model: &p.model,
                    save: &save,
                    entry: cross
                        .as_ref()
                        .map_or(relift_guest::Entry::Main, cross::Build::entry),
                    learn: &if wasi {
                        String::new()
                    } else {
                        learn.display().to_string()
                    },
                },
            ),
        ),
    ] {
        let path = cdir.join(n);
        relift_cache::write_if_changed(&path, text.as_bytes())?;
        prog.push(path);
    }
    if wasi && !crate::wasm_c::can_compile() {
        ui.summary(&Line::new().text(crate::wasm_c::stopped_at_c(&out)));
        return Ok(Built {
            exe: PathBuf::new(),
            source: p.source,
            title: name,
            cross: None,
        });
    }
    if wasi {
        let runtime = crate::build::runtime_dir(settings);
        let lib = device_library(settings, &runtime, Some("wasm32-wasip1"))?;
        let zig = crate::build::tool(&settings.toolchain.zig, "zig")
            .ok_or("wasm32-wasip1 needs zig cc")?;
        let exe = std::env::current_dir()?.join("program.wasm");
        let mut cc = relift_proc::command(zig);
        cc.args([
            "cc",
            "-target",
            "wasm32-wasi",
            "-mtail-call",
            "-std=gnu11",
            "-O2",
            "-ffp-contract=off",
            "-DRL_GB_LIFTED_ONLY",
            "-I.",
        ]);
        for inc in [
            "core",
            "core/include",
            "cpus/sm83",
            "cpus/sm83/include",
            "guests/gb",
            "guests/gb/exact",
            "guests/gb/exact/include",
        ] {
            cc.arg("-I").arg(runtime.join(inc));
        }
        for src in [
            "core/desc.c",
            "core/dispatch.c",
            "core/crash.c",
            "core/finish.c",
            "core/thread.c",
            "cpus/sm83/sm83.c",
            "guests/gb/exact/exact.c",
            "host/wasm/channel.c",
            "host/wasm/gb.c",
            "host/wasm/support.c",
        ] {
            cc.arg(runtime.join(src));
        }
        let status = cc
            .current_dir(&out)
            .args(files)
            .args(prog)
            .arg(lib)
            .arg("-o")
            .arg(&exe)
            .status()?;
        if !status.success() {
            return Err(format!("zig cc for wasm32-wasip1 failed: {status}").into());
        }
        ui.summary(&Line::new().text(format!("output: {}", exe.display())));
        return Ok(Built {
            exe,
            source: p.source,
            title: name,
            cross: None,
        });
    }
    let platform = if is_color(&rom) { "gbc" } else { "gb" };
    let mut ports = relift_input::native_ports(platform)?;
    if cross.is_some()
        && let Some(t) = relift_input::touchpad_port(platform)
    {
        ports.add_port(t)?;
    }
    let game_settings = crate::game_settings::read(Path::new("relift.toml"))?;
    let mut doc = crate::info::handheld_document(
        &name,
        &rom,
        false,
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
            false,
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
    compile(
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
    })
}

/// The Game Boy runtime: compiled from a copy in the cache, with the
/// device library the program links.
const GB_LAYERS: Layers = Layers {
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
        "host",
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
) -> Result<(), BoxError> {
    compile_layers(
        settings,
        out,
        cdir,
        (lifted, prog),
        (&GB_LAYERS, &[]),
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
    let mut cmd = relift_proc::command(&built.exe);
    if !built.source.as_os_str().is_empty() {
        cmd.arg("--save").arg(save_path(&built.source));
    }
    let status = cmd.status()?;
    Ok(status.code().unwrap_or(128))
}

#[cfg(test)]
mod tests {
    use super::*;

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
    fn the_device_library_is_a_lib_only_for_the_msvc_abi() {
        assert_eq!(device_library_name(true), "relift_gb_devices.lib");
        assert_eq!(device_library_name(false), "librelift_gb_devices.a");
    }

    #[test]
    fn the_save_sits_next_to_the_rom() {
        assert_eq!(
            save_path(Path::new("/games/Some Game (USA).gbc")),
            Path::new("/games/Some Game (USA).sav")
        );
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
