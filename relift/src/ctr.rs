//! The Nintendo 3DS stage: `relift import` of a decrypted 3DSX or CXI,
//! and `relift build` of its code as far as C.
//!
//! The import copies the file into the project's import directory and
//! writes `relift.toml` with `guest = "3ds"`. The build reads the program's
//! units (`relift-3ds-analyze`), finds their code and lifts each unit into
//! a C unit of its own (`relift-3ds`), written under the build directory's
//! `c/`. The runtime's 3DS layer (kernel, services, GPU) is not written
//! yet, so the build stops there: it compiles and links nothing and says
//! so.

use std::path::Path;

use relift_progress::{Line, Paint, duration, noun};

use crate::cross;
use crate::gb::Built;
use crate::import::BoxError;
use crate::settings::Settings;
use crate::ui::Ui;

/// The 3DSX file name in the import directory.
const X3DSX_FILE: &str = "program.3dsx";
/// The CXI file name in the import directory.
const CXI_FILE: &str = "program.cxi";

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
    named && crate::guests::header::<0x104>(path).is_some_and(|(h, _)| kind_of(&h).is_some())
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
pub fn import(settings: &Settings, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    let bytes = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let input = kind_of(&bytes).ok_or_else(|| format!("{}: not a 3DSX or CXI", path.display()))?;
    let program = units(input, &bytes).map_err(|e| format!("{}: {e}", path.display()))?;
    let out = crate::import::import_dir(settings, Path::new("."))?;
    std::fs::create_dir_all(&out)?;
    relift_cache::write_if_changed(&out.join(input.file()), &bytes)?;
    let title = path
        .file_stem()
        .map(|s| s.to_string_lossy().into_owned())
        .unwrap_or_default();
    let source = crate::paths::canonical(path)?;
    let sha = relift_3ds::program::sha256_hex(&bytes);
    let text = format!(
        "# The project file, written by relift import.\n\n[game]\nguest = \"3ds\"\ntitle = {}\nformat = \"{}\"\nimport_dir = {}\nrom = {}\nrom_sha256 = \"{sha}\"\n",
        quote(&title),
        input.key(),
        quote(&out.display().to_string()),
        quote(&source.display().to_string()),
    );
    let wrote = crate::projectfile::write_stub(Path::new("relift.toml"), &text)?;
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

pub(crate) fn check_original() -> Result<(), BoxError> {
    project().map(drop)
}

struct Project {
    image_id: [u8; 32],
    input: Input,
    bytes: Vec<u8>,
    title: String,
}

fn project() -> Result<Project, BoxError> {
    let t = crate::cartridge::manifest()?;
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
    let file = crate::cartridge::Input::read(g, input.file(), None)?;
    Ok(Project {
        image_id: file.verify(&file.bytes)?,
        input,
        bytes: file.bytes,
        title: g
            .get("title")
            .and_then(toml::Value::as_str)
            .unwrap_or_default()
            .to_owned(),
    })
}

/// `relift build` of the 3DS project in the working directory: discovery
/// and C emission. The 3DS runtime does not exist yet, so the build stops
/// after writing the C with an error that says where it is.
///
/// # Errors
///
/// Mods or a cross target (not supported yet), no import, units that do
/// not read; and, once the C is written, the missing runtime.
pub fn build(
    settings: &Settings,
    mods: &[std::path::PathBuf],
    _release: bool,
    target: Option<cross::Target>,
    ui: &mut Ui,
) -> Result<Built, BoxError> {
    if !mods.is_empty() {
        return Err("mods are not supported for Nintendo 3DS programs yet".into());
    }
    if target.is_some() {
        return Err("a Nintendo 3DS build is for this host only for now".into());
    }
    let p = project()?;
    let (name, out) = crate::build::project_out(settings)?;
    let cdir = out.join("c");
    std::fs::create_dir_all(&cdir)?;
    ui.title(&format!(
        "relift build: {name} ({}, {}, {} KiB)",
        p.title,
        p.input.key(),
        p.bytes.len() / 1024
    ));
    let units = units(p.input, &p.bytes)?;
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
    let mut files = 0usize;
    for u in &lifted.units {
        let udir = cdir.join(&u.dir);
        std::fs::create_dir_all(&udir)?;
        for f in &u.output.files {
            relift_cache::write_if_changed(&udir.join(&f.name), f.text.as_bytes())?;
            files += usize::from(f.name.ends_with(".c"));
        }
        relift_cache::write_if_changed(
            &udir.join(relift_emit::PRELUDE_NAME),
            relift_emit::PRELUDE.as_bytes(),
        )?;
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
    Err(format!(
        "stopped after C emission: {files} C files in {}; the Nintendo 3DS runtime (kernel, services, GPU) is not written yet, so nothing is compiled or linked",
        cdir.display()
    )
    .into())
}

/// `relift run` of the 3DS project: as [`build`], which stops before a
/// program exists.
///
/// # Errors
///
/// As [`build`].
pub fn run(settings: &Settings, ui: &mut Ui) -> Result<i32, BoxError> {
    build(settings, &[], false, None, ui).map(|_| 0)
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
