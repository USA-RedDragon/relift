//! The Nintendo 3DS stage: `relift import` of a decrypted 3DSX or CXI,
//! and `relift build` and `relift run` of it on this host.
//!
//! The import copies the file into the project's import directory and
//! writes `relift.toml` with `guest = "3ds"`. The build reads the program's
//! units (`relift-3ds-analyze`), finds their code and lifts each unit into
//! a C unit of its own (`relift-3ds`), written under the build directory's
//! `c/` with the code set's segments and the program's entry, and compiles
//! and links them with the runtime's 3DS layer (`runtime/guests/3ds`: the
//! kernel, IPC and `srv:`; the system services come later). The program
//! runs headless.

use std::path::{Path, PathBuf};

use relift_info::Save;
use relift_progress::{Line, Paint, duration, noun};
use relift_stage::{BoxError, Built, Layers, Package, Stage, Toolkit, Ui};

/// The stage of the guest table.
pub const STAGE: Stage = Stage {
    key: "3ds",
    label: "Nintendo 3DS",
    input: "a decrypted 3DSX or CXI",
    dev_build: true,
    package: Package::Never,
    sysroot: false,
    commands: false,
    companion: false,
    is_input,
    import: |tk, p, _, ui| import(tk, p, ui),
    build,
    run: |tk, _, ui| run(tk, ui),
    check_original: Some(|tk| project(tk).map(drop)),
    wasi: None,
    root_module: None,
    rom_patches: None,
    runtime_settings: None,
    learned_file: None,
    rom_len: None,
    system_data: None,
};

/// The 3DSX file name in the import directory.
const X3DSX_FILE: &str = "program.3dsx";
/// The CXI file name in the import directory.
const CXI_FILE: &str = "program.cxi";

/// What the program compiles: the core, the ARM32 layer and the 3DS kernel.
pub const CTR_LAYERS: Layers = Layers {
    dirs: &["core", "cpus/arm32", "guests/3ds"],
    lifted_inc: &["core/include", "cpus/arm32/include", "guests/3ds/include"],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/arm32/include",
        "cpus/arm32",
        "guests/3ds",
        "guests/3ds/include",
    ],
    cache: "3ds-runtime",
    ..Layers::BASE
};

/// The PICA200 command processor's static library (`gpus/picac`), built
/// from the runtime's source tree into the cache, and its include folder.
fn picac(tk: &dyn Toolkit, rt: &Path) -> Result<(PathBuf, PathBuf), BoxError> {
    const NAME: &str = "librelift_gpu_picac.a";
    let cache = relift_stage::canonical(tk.cache_root()?)?;
    let dir = rt.join("../gpus/picac");
    let target = cache.join("3ds-picac");
    let out = relift_proc::command("cargo")
        .args(["build", "--locked", "--release", "--quiet", "--target-dir"])
        .arg(&target)
        .current_dir(&dir)
        .output()
        .map_err(|e| {
            format!(
                "building the PICA200 command processor in {}: {e}",
                dir.display()
            )
        })?;
    if !out.status.success() {
        return Err(format!(
            "building the PICA200 command processor: {}",
            String::from_utf8_lossy(&out.stderr)
        )
        .into());
    }
    Ok((target.join("release").join(NAME), dir.join("include")))
}

/// What hands the runtime the command processor (`pica.h`'s table).
const PICA_BIND: &str = r#"#include "pica.h"
#include "rlpc.h"

static const ctr_pica_api api = {
    rlpc_abi, rlpc_new, rlpc_free, rlpc_run, rlpc_color_to_rgba, rlpc_rgba_to_color, rlpc_depth_to_float,
    rlpc_float_to_depth, rlpc_format_bytes,
};

__attribute__((constructor)) static void bind(void) { ctr_pica_bind(&api); }
"#;

/// What a 3DS input is.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Input {
    /// A 3DSX homebrew executable.
    X3dsx,
    /// A decrypted CXI (an executable NCCH).
    Cxi,
}

impl Input {
    fn file(self) -> &'static str {
        match self {
            Input::X3dsx => X3DSX_FILE,
            Input::Cxi => CXI_FILE,
        }
    }

    fn key(self) -> &'static str {
        match self {
            Input::X3dsx => "3dsx",
            Input::Cxi => "cxi",
        }
    }
}

/// What the first bytes of a file say it is: a 3DSX by its magic, a CXI
/// by the `NCCH` magic at 0x100.
#[must_use]
pub fn kind_of(head: &[u8]) -> Option<Input> {
    if head.starts_with(b"3DSX") {
        return Some(Input::X3dsx);
    }
    (head.get(0x100..0x104) == Some(b"NCCH")).then_some(Input::Cxi)
}

/// Whether `path` is a 3DS program relift imports: a 3DSX, or an NCCH
/// whose name ends in `.cxi`, `.app` or `.ncch` (a CCI or CIA holds other
/// headers first and is not taken).
#[must_use]
pub fn is_input(path: &Path) -> bool {
    let named = path.extension().and_then(|e| e.to_str()).is_some_and(|e| {
        ["cxi", "app", "ncch", "3dsx"]
            .iter()
            .any(|x| e.eq_ignore_ascii_case(x))
    });
    named && head(path).is_some_and(|h| kind_of(&h).is_some())
}

fn head(path: &Path) -> Option<Vec<u8>> {
    use std::io::Read;
    if !path.metadata().ok()?.is_file() {
        return None;
    }
    let mut bytes = Vec::with_capacity(0x104);
    std::fs::File::open(path)
        .ok()?
        .take(0x104)
        .read_to_end(&mut bytes)
        .ok()?;
    Some(bytes)
}

fn quote(s: &str) -> String {
    toml::Value::String(s.into()).to_string()
}

fn units(input: Input, bytes: &[u8]) -> Result<relift_3ds_analyze::Program, BoxError> {
    Ok(match input {
        Input::X3dsx => relift_3ds::program::import_3dsx(bytes)?,
        Input::Cxi => relift_3ds::program::import_cxi(bytes)?,
    })
}

/// `relift import` of the program at `path` into the project in the
/// working directory.
///
/// # Errors
///
/// The file cannot be read or its units do not read (an encrypted CXI
/// among them), or the import directory or `relift.toml` cannot be
/// written.
pub fn import(tk: &mut dyn Toolkit, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    let bytes = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let input = kind_of(&bytes).ok_or_else(|| format!("{}: not a 3DSX or CXI", path.display()))?;
    let program = units(input, &bytes).map_err(|e| format!("{}: {e}", path.display()))?;
    let out = tk.import_dir(Path::new("."))?;
    std::fs::create_dir_all(&out)?;
    relift_cache::write_if_changed(&out.join(input.file()), &bytes)?;
    let title = path
        .file_stem()
        .map(|s| s.to_string_lossy().into_owned())
        .unwrap_or_default();
    let source = relift_stage::canonical(path)?;
    let sha = relift_3ds::program::sha256_hex(&bytes);
    let text = format!(
        "# The project file, written by relift import.\n\n[game]\nguest = \"3ds\"\ntitle = {}\nformat = \"{}\"\nimport_dir = {}\nrom = {}\nrom_sha256 = \"{sha}\"\n",
        quote(&title),
        input.key(),
        quote(&out.display().to_string()),
        quote(&source.display().to_string()),
    );
    let wrote = tk.write_stub(Path::new("relift.toml"), &text)?;
    let text_len = program.units.first().map_or(0, |u| u.text.bytes.len());
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " {title} ({}, {} KiB of code, Nintendo 3DS), into {}{}, {}",
        input.key(),
        text_len / 1024,
        out.display(),
        if wrote { "; wrote relift.toml" } else { "" },
        duration(ui.elapsed())
    )));
    Ok(())
}

struct Project {
    image_id: [u8; 32],
    input: Input,
    bytes: Vec<u8>,
    title: String,
}

fn project(tk: &dyn Toolkit) -> Result<Project, BoxError> {
    let t = tk.manifest()?;
    let g = t.get("game").ok_or("relift.toml has no [game]")?;
    let format = g
        .get("format")
        .and_then(toml::Value::as_str)
        .unwrap_or("3dsx");
    let input = match format {
        "3dsx" => Input::X3dsx,
        "cxi" => Input::Cxi,
        other => {
            return Err(format!("relift.toml: game.format {other:?} is not 3dsx or cxi").into());
        }
    };
    let file = tk.cartridge(g, input.file(), None)?;
    Ok(Project {
        image_id: tk.verify(&file, &file.bytes)?,
        input,
        bytes: file.bytes,
        title: g
            .get("title")
            .and_then(toml::Value::as_str)
            .unwrap_or_default()
            .to_owned(),
    })
}

/// The main thread's entry, stack size and priority and the service access
/// list of the program: a 3DSX gets the Homebrew Launcher's (any service),
/// a CXI its extended header's.
fn process(p: &Project, units: &relift_3ds_analyze::Program) -> Result<Process, BoxError> {
    let entry = units
        .units
        .first()
        .map_or(relift_3ds::program::CODE_BASE, |u| u.text.base);
    Ok(match p.input {
        Input::X3dsx => Process {
            entry,
            stack: relift_3ds::program::STACK_3DSX,
            priority: relift_3ds::program::MAIN_PRIORITY,
            services: None,
        },
        Input::Cxi => {
            let ncch = relift_3ds_formats::Ncch::parse(&p.bytes)?;
            let h = ncch.exheader()?.ok_or("the NCCH has no extended header")?;
            let local = &h.access.local;
            Process {
                entry,
                stack: h.system.stack_size,
                priority: i32::from(local.priority),
                services: Some(local.services.clone()),
            }
        }
    })
}

struct Process {
    entry: u32,
    stack: u32,
    priority: i32,
    services: Option<Vec<String>>,
}

/// `relift build` of the 3DS project in the working directory: discovery,
/// C emission, and the program compiled and linked with the runtime's 3DS
/// layer for this host.
///
/// # Errors
///
/// Mods or a cross target (not supported yet), no import, units that do
/// not read, or a compile or link that fails.
pub fn build(
    tk: &mut dyn Toolkit,
    mods: &[std::path::PathBuf],
    release: bool,
    ui: &mut Ui,
) -> Result<Built, BoxError> {
    if !mods.is_empty() {
        return Err("mods are not supported for Nintendo 3DS programs yet".into());
    }
    if tk.cross_requested() {
        return Err("a Nintendo 3DS build is for this host only for now".into());
    }
    let p = project(tk)?;
    let (name, out) = tk.project_out()?;
    let cdir = out.join("c");
    std::fs::create_dir_all(&cdir)?;
    ui.title(&format!(
        "relift build: {name} ({}, {}, {} KiB)",
        p.title,
        p.input.key(),
        p.bytes.len() / 1024
    ));
    let units = units(p.input, &p.bytes)?;
    let proc_info = process(&p, &units)?;
    let row = ui.row("analyze");
    let reports = units.analyze();
    let found: usize = reports.iter().map(|r| r.report.functions.len()).sum();
    let unresolved: usize = reports.iter().map(|r| r.report.unresolved.len()).sum();
    ui.done(
        row,
        Line::new().text(format!(
            "{} in {}, {unresolved} unresolved",
            noun(found as u64, "function"),
            noun(units.units.len() as u64, "unit"),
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
    let lifted = relift_3ds::program::lift(&units, &reports, p.image_id);
    let mut files: Vec<PathBuf> = Vec::new();
    let mut dirs = Vec::new();
    for u in &lifted.units {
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
        dirs.push(u.dir.clone());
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
    let segs = relift_3ds::program::segments(&units);
    for (k, g) in segs.iter().enumerate() {
        relift_cache::write_if_changed(&cdir.join(relift_3ds::program::segment_file(k)), &g.bytes)?;
    }
    let title = if p.title.is_empty() {
        name.clone()
    } else {
        p.title.clone()
    };
    let romfs_file = out.join("romfs.bin");
    let romfs = match relift_3ds::program::romfs_level3(&p.bytes)? {
        Some(level3) => {
            relift_cache::write_if_changed(&romfs_file, level3)?;
            Some(std::path::absolute(&romfs_file)?.display().to_string())
        }
        None => {
            if romfs_file.exists() {
                std::fs::remove_file(&romfs_file)?;
            }
            None
        }
    };
    let mut prog = Vec::new();
    for (n, text) in [
        ("data.c", relift_3ds::program::data_c(&segs)),
        (
            "program.c",
            relift_3ds::program::program_c(
                &title,
                &lifted,
                &segs,
                proc_info.entry,
                proc_info.stack,
                proc_info.priority,
                proc_info.services.as_deref(),
                romfs.as_deref(),
            ),
        ),
    ] {
        let path = cdir.join(n);
        relift_cache::write_if_changed(&path, text.as_bytes())?;
        prog.push(path);
    }
    let mut doc = tk.info();
    doc.identity.platform = "3ds".into();
    doc.identity.names = std::iter::once(("default".to_string(), title.clone())).collect();
    doc.identity.default_language = doc.identity.first_language();
    doc.save = Save {
        kind: "none".into(),
        ..Save::default()
    };
    tk.stamp(&mut doc)?;
    prog.push(tk.write_info(&cdir, &doc)?);
    let (lib, include) = picac(&*tk, &tk.runtime_dir()?)?;
    let bind_c = cdir.join("pica_bind.c");
    relift_cache::write_if_changed(&bind_c, PICA_BIND.as_bytes())?;
    prog.push(bind_c);
    let screenfx_llvm = tk.compile_with(
        (&out, &cdir),
        (&files, &prog),
        &CTR_LAYERS,
        (Some(&include), &[lib]),
        release,
        ui,
    )?;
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

/// `relift run` of the 3DS project: builds, then runs the program headless
/// with its debug output on stdout. Returns the exit code.
///
/// # Errors
///
/// As [`build`], or the program cannot start.
pub fn run(tk: &mut dyn Toolkit, ui: &mut Ui) -> Result<i32, BoxError> {
    let built = build(tk, &[], false, ui)?;
    let status = relift_proc::command(&built.exe)
        .args(["--headless", "--debug-out", "-"])
        .status()?;
    Ok(status.code().unwrap_or(128))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_magic_names_the_input() {
        let x = relift_3ds_formats::synth::x3dsx(&relift_3ds_formats::synth::X3dsxSpec {
            code: vec![0xE12F_FF1E],
            ..Default::default()
        });
        assert_eq!(kind_of(&x), Some(Input::X3dsx));
        let c = relift_3ds_formats::synth::ncch(&relift_3ds_formats::synth::NcchSpec::default());
        assert_eq!(kind_of(&c), Some(Input::Cxi));
        assert_eq!(kind_of(&[0u8; 0x200]), None);
    }

    #[test]
    fn a_synthetic_3dsx_imports_to_one_unit() {
        let x = relift_3ds_formats::synth::x3dsx(&relift_3ds_formats::synth::X3dsxSpec {
            code: vec![0xE3A0_0000, 0xEF00_0003],
            ..Default::default()
        });
        let p = units(Input::X3dsx, &x).expect("reads");
        assert_eq!(p.units.len(), 1);
        assert_eq!(p.units[0].text.base, 0x0010_0000);
    }
}
