//! The Game Boy Advance stage: `relift import` of a cartridge ROM, `relift
//! build` of a native program from it, and `relift run`.
//!
//! The import copies the ROM into the project's import directory and writes
//! `relift.toml` with `guest = "gba"`. The build finds the code
//! (`relift-gba-analyze`), lifts it into one unit (`relift-gba`), and links
//! it with the runtime's core, ARMv4T and GBA layers, for this host or for
//! another target (`relift build --target`), where it enters from the app
//! glue and shows the on-screen controller on a touch screen. `relift run`
//! opens the program's window.

use std::path::{Path, PathBuf};

use relift_progress::{Line, Paint, duration, noun};

use crate::cross;
use crate::gb::Built;
use crate::import::BoxError;
use crate::layers::{Layers, compile_layers};
use crate::settings::Settings;
use crate::ui::Ui;

use relift_gba::LIFTED_OPT;

/// The ROM's file name in the import directory.
const ROM_FILE: &str = "rom.gba";

/// The runtime directories the program compiles, below the runtime root.
const LAYERS: [&str; 6] = [
    "core",
    "cpus/arm32",
    "guests/gba",
    "guests/gba/bios",
    "guests/gba/ppu",
    "guests/gba/run",
];

/// Whether `path` is a Game Boy Advance cartridge image: a file whose
/// header has the fixed byte and a branch at the entry, with the logo or a
/// `.gba` name.
#[must_use]
pub fn is_rom(path: &Path) -> bool {
    let named = path
        .extension()
        .and_then(|e| e.to_str())
        .is_some_and(|e| e.eq_ignore_ascii_case("gba"));
    crate::guests::header::<{ relift_gba_formats::header::HEADER_END }>(path).is_some_and(
        |(rom, len)| len <= relift_gba_formats::header::MAX_ROM as u64 && is_rom_image(&rom, named),
    )
}

/// Whether `rom` is a cartridge image: its header decodes, and it has the
/// logo or comes from a file named `.gba` (`named`).
#[must_use]
pub fn is_rom_image(rom: &[u8], named: bool) -> bool {
    relift_gba_formats::Header::parse(rom)
        .is_ok_and(|h| h.entry_target().is_some() && (named || h.checks().logo))
}

/// The module name of the cartridge ROM in hints and stop reports.
pub const ROM_MODULE: &str = "rom";

/// The roots of the hints that name the ROM (`rom+0x<offset>`, the offset
/// from `0x08000000`; an odd offset is Thumb code).
#[must_use]
pub fn rom_hints(
    hints: &std::collections::BTreeSet<crate::hints::Hint>,
) -> Vec<relift_gba_analyze::Loc> {
    hints
        .iter()
        .filter(|h| h.module == ROM_MODULE)
        .filter_map(|h| {
            let a = u32::try_from(0x0800_0000 + h.offset).ok()?;
            Some(relift_gba_analyze::Loc::rom(a & !1, a & 1 == 1))
        })
        .collect()
}

fn title(rom: &[u8]) -> String {
    relift_gba_formats::Header::parse(rom)
        .map(|h| h.title)
        .unwrap_or_default()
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
    let h =
        relift_gba_formats::Header::parse(&rom).map_err(|e| format!("{}: {e}", path.display()))?;
    let out = crate::import::import_dir(settings, Path::new("."))?;
    std::fs::create_dir_all(&out)?;
    relift_cache::write_if_changed(&out.join(ROM_FILE), &rom)?;
    let source = crate::paths::canonical(path)?;
    let sha = relift_gba_formats::checksum::hex(&relift_switch_formats::sha256(&rom));
    let text = format!(
        "# The project file, written by relift import.\n\n[game]\nguest = \"gba\"\ntitle = {}\ngame_code = {}\nversion = {}\nimport_dir = {}\nrom = {}\nrom_sha256 = \"{sha}\"\n",
        quote(&h.title),
        quote(&h.game_code),
        h.version,
        quote(&out.display().to_string()),
        quote(&source.display().to_string()),
    );
    let manifest = Path::new("relift.toml");
    let wrote = crate::projectfile::write_stub(manifest, &text)?;
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " {} ({}, {} bytes, Game Boy Advance), into {}{}, {}",
        h.title,
        h.game_code,
        rom.len(),
        out.display(),
        if wrote { "; wrote relift.toml" } else { "" },
        duration(ui.elapsed())
    )));
    Ok(())
}

pub(crate) fn check_original() -> Result<(), BoxError> {
    project_rom().map(drop)
}

fn project_rom() -> Result<(Vec<u8>, String, PathBuf), BoxError> {
    let t = crate::cartridge::manifest()?;
    let g = t.get("game").ok_or("relift.toml has no [game]")?;
    let s = |k: &str| g.get(k).and_then(|v| v.as_str()).map(String::from);
    let input = crate::cartridge::Input::read(g, ROM_FILE, None)?;
    input.verify(&input.bytes)?;
    let rom = input.bytes;
    Ok((rom, s("title").unwrap_or_default(), input.source))
}

/// `relift build` of the Game Boy Advance project in the working directory,
/// for this host or for `target`; a `release` build for this host takes the
/// release compiler.
///
/// # Errors
///
/// No import, a target whose tools are missing, or a failed compile or
/// link.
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

fn build_for(
    settings: &Settings,
    mods: &[PathBuf],
    release: bool,
    target: Option<cross::Target>,
    wasi: bool,
    ui: &mut Ui,
) -> Result<Built, BoxError> {
    let (rom, project_title, source) = project_rom()?;
    let save_marker = wasi.then(|| crate::wasm_c::save_marker("gba", &rom));
    let rom_path = source.to_string_lossy();
    let (rom, hack, mods_section) = crate::mods::rom::patched(
        rom,
        mods,
        |r| Ok(crate::identity::from_gba(r)?.0),
        ui,
        false,
    )?;
    let (name, host_out) = crate::build::project_out(settings)?;
    let host_out = if wasi {
        host_out.with_file_name("wasm32-wasip1")
    } else {
        host_out
    };
    let cross = target
        .map(|t| cross::Build::prepare(settings, t, &name, 0))
        .transpose()?;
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
    let hints = rom_hints(&crate::hints::read(Path::new("relift.toml"))?);
    let report = crate::ui::discover(ui, row, "analyze", "in ROM", |_| {
        relift_gba_analyze::analyze_with(&rom, &hints)
    })
    .map_err(|e| format!("analyze: {e}"))?;
    ui.done(
        row,
        Line::new().text(format!(
            "{}, {} RAM copies, {} IRQ handlers, {} unresolved",
            noun(report.functions.len() as u64, "function"),
            report.copies.len(),
            report.irq_handlers.len(),
            report.unresolved.len()
        )),
    );
    let mut notes = String::new();
    for u in &report.unresolved {
        notes.push_str(&format!("{}  {}  {}\n", u.at, u.kind.name(), u.detail));
    }
    relift_cache::write_if_changed(&out.join("unresolved.txt"), notes.as_bytes())?;
    ui.begin(row, "lift");
    const ROM_BASE: u64 = 0x0800_0000;
    let mods = crate::mods::guest::read_project(crate::mods::cpus::ARM32, &["rom"])?;
    let hook_src = |entry, insts: &[(u64, bool)]| {
        mods.hooks_of(entry, insts, &|m, off| {
            (m == "rom" && off < rom.len() as u64).then(|| ROM_BASE + off)
        })
    };
    let lifted = relift_gba::program::lift_with_hooks(
        &rom,
        &report,
        relift_switch_formats::sha256(&rom),
        (!mods.is_empty()).then_some(&hook_src as relift_emit::HookSource<'_>),
    );
    mods.check_placed()?;
    let mut files = Vec::new();
    let outputs = std::iter::once(&lifted.output).chain(&lifted.variants);
    for (k, output) in outputs.enumerate() {
        let udir = cdir.join(if k == 0 {
            "rom".to_owned()
        } else {
            format!("rom_v{k}")
        });
        std::fs::create_dir_all(&udir)?;
        for f in &output.files {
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
    for k in lifted.variants.len() + 1.. {
        let stale = cdir.join(format!("rom_v{k}"));
        if !stale.exists() {
            break;
        }
        std::fs::remove_dir_all(&stale)?;
    }
    let mut list = String::new();
    for u in &lifted.unlifted {
        list.push_str(&format!(
            "{}  {:08x}  {}\n",
            u.at, u.failure.insn as u32, u.failure.message
        ));
    }
    relift_cache::write_if_changed(&out.join("unlifted.txt"), list.as_bytes())?;
    ui.done(
        row,
        Line::new().text(format!(
            "{} in 1 unit, {} instructions, {} not lifted",
            noun(lifted.functions as u64, "function"),
            lifted.instructions,
            lifted.unlifted.len()
        )),
    );
    let mut prog = Vec::new();
    relift_cache::write_if_changed(&cdir.join("rom.bin"), &rom)?;
    let title = if project_title.is_empty() {
        title(&rom)
    } else {
        project_title
    };
    let entry = cross
        .as_ref()
        .map_or(relift_guest::Entry::Main, cross::Build::entry);
    let (rom_path, save) = if wasi {
        ("", "")
    } else if cross.is_some() {
        ("", "battery.sav")
    } else {
        (rom_path.as_ref(), "")
    };
    for (n, text) in [
        ("rom.c", relift_gba::program::rom_c(&rom)),
        (
            "program.c",
            relift_gba::program::program_c_with_mods(
                &relift_gba::program::Program {
                    title: &title,
                    rom_path,
                    save,
                    entry,
                    variant_units: lifted.variants.len(),
                    ram: &lifted.ram,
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
    prog.extend(mods.write_program_units(&cdir, &[("rom".into(), ROM_BASE)], false)?);
    if let Some(save_marker) = save_marker {
        prog.push(crate::wasm_c::write_settings(&cdir, &game_settings)?);
        let path = cdir.join("wasm_save_id.c");
        relift_cache::write_if_changed(&path, save_marker.as_bytes())?;
        prog.push(path);
        let Some(exe) = compile_wasi(settings, (&out, &files, &prog))? else {
            ui.summary(&Line::new().text(crate::wasm_c::stopped_at_c(&out)));
            return Ok(Built {
                exe: PathBuf::new(),
                source,
                title,
                cross: None,
                screenfx_llvm: false,
            });
        };
        ui.summary(&Line::new().text(format!("output: {}", exe.display())));
        return Ok(Built {
            exe,
            source,
            title,
            cross: None,
            screenfx_llvm: false,
        });
    }
    let mut ports = relift_input::native_ports("gba")?;
    if cross.is_some()
        && let Some(t) = relift_input::touchpad_port("gba")
    {
        ports.add_port(t)?;
    }
    let mut mods_section = mods_section;
    mods_section.bundled = mods.bundled_keys();
    let mut doc = crate::info::handheld_document(
        &title,
        &rom,
        true,
        game_settings.clone(),
        &ports,
        mods_section,
        hack.as_ref(),
    )?;
    let defaults =
        crate::game_settings::take_defaults(Path::new("relift.toml"), &mut doc.settings.runtime)?;
    crate::kind::stamp(&mut doc)?;
    crate::cpu::stamp(&mut doc, settings, cross.is_none())?;
    let info_c = cdir.join(crate::info::C_FILE);
    relift_cache::write_if_changed(&info_c, crate::info::c_file(&doc).as_bytes())?;
    prog.push(info_c);
    let label = doc.identity.title(&[]).unwrap_or(&title).to_string();
    prog.extend(crate::winres::write(
        &cdir,
        &label,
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
        noun(lifted.functions as u64, "function"),
        lifted.unlifted.len(),
        duration(ui.elapsed())
    )));
    ui.summary(&Line::new().text(format!("  output: {}", exe.display())));
    Ok(Built {
        exe,
        source,
        title: label,
        cross,
        screenfx_llvm,
    })
}

/// The program for `wasm32-wasip1`: the lifted units, the Game Boy Advance
/// machine and the ARM32 layer with the single-CPU WASI frame host in place
/// of the window, audio and settings layers.
pub(crate) const WASI_RUNTIME: crate::wasm_c::RuntimePlan = crate::wasm_c::RuntimePlan {
    include: &[
        "core",
        "core/include",
        "cpus/arm32",
        "cpus/arm32/include",
        "guests/gba",
        "guests/gba/ppu",
        "guests/gba/run",
        "guests/gba/run/include",
    ],
    sources: &[
        "core/desc.c",
        "core/dispatch.c",
        "core/crash.c",
        "core/sched.c",
        "core/sync.c",
        "core/finish.c",
        "core/thread.c",
        "cpus/arm32/arm32.c",
        "cpus/arm32/cp15.c",
        "guests/gba/run/cpu.c",
        "host/wasm/gba.c",
    ],
    globs: &[
        "guests/gba/*.c",
        "guests/gba/ppu/*.c",
        "guests/gba/bios/*.c",
    ],
};

fn compile_wasi(
    settings: &Settings,
    (out, lifted, prog): (&Path, &[PathBuf], &[PathBuf]),
) -> Result<Option<PathBuf>, BoxError> {
    if !crate::wasm_c::can_compile() {
        return Ok(None);
    }
    let runtime = crate::build::runtime_dir(settings)?;
    let exe = std::env::current_dir()?.join("program.wasm");
    let built = crate::wasm_c::compile(
        settings,
        &runtime,
        &crate::wasm_c::Program {
            host: crate::wasm_c::Host::Console,
            out,
            exe: &exe,
            lifted,
            prog,
            runtime: &WASI_RUNTIME,
        },
    )?;
    Ok(built.then_some(exe))
}

const GBA_LAYERS: Layers = Layers {
    dirs: &LAYERS,
    lifted_inc: &[
        "core/include",
        "cpus/arm32/include",
        "guests/gba/run/include",
    ],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/arm32/include",
        "cpus/arm32",
        "guests/gba",
        "guests/gba/run",
        "guests/gba/run/include",
    ],
    lifted_opt: LIFTED_OPT,
    cache: "gba-runtime",
    cx16: false,
    share_lifted: false,
    ..Layers::BASE
};

fn compile(
    settings: &Settings,
    out: &Path,
    cdir: &Path,
    lifted: &[PathBuf],
    prog: &[PathBuf],
    (release, cross): (bool, Option<&cross::Build>),
    ui: &mut Ui,
) -> Result<bool, BoxError> {
    compile_layers(
        settings,
        out,
        cdir,
        (lifted, prog),
        (&GBA_LAYERS, &[]),
        (release, cross),
        ui,
    )
}

/// `relift run` of the Game Boy Advance project: builds, then runs the
/// program. Returns the exit code.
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
    fn bytes_without_a_header_are_not_a_rom() {
        assert!(!is_rom_image(&[0u8; 0x200], true));
        assert!(!is_rom_image(&[0u8; 4], true));
    }
}
