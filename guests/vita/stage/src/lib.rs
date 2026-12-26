//! The PS Vita stage: `relift import` of a decrypted eboot.bin (a SELF
//! around a decrypted ELF), a Vita ELF or an extracted app tree, and
//! `relift build` and `relift run` of its module on this host.
//!
//! The import copies the main module into the project's import directory
//! and writes `relift.toml` with `guest = "vita"`. The build maps the
//! module (`relift-vita-analyze`), finds its code and lifts it into one C
//! unit (`relift-vita`), written under the build directory's `c/` with the
//! module's segments, `module_start` and the names of its imports from the
//! NID database (`relift-vita-nids`) and the folder `app0:` reads (the app
//! folder the import came from, or the import directory), and compiles and
//! links it with the runtime's Vita layer (`runtime/guests/vita`).
//! `relift run` runs the program headless.

use std::path::{Path, PathBuf};

use relift_info::Save;
use relift_progress::{Line, Paint, duration, noun};
use relift_stage::{BoxError, Built, Layers, Package, Stage, Toolkit, Ui};
use relift_vita::program::{self, ImportName};
use relift_vita_analyze::Module;

/// The stage of the guest table.
pub const STAGE: Stage = Stage {
    key: "vita",
    label: "PlayStation Vita",
    input: "a decrypted eboot.bin, Vita ELF or extracted app folder",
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

/// The module's file name in the import directory.
const MODULE_FILE: &str = "eboot.bin";

/// What the program compiles: the core, the ARM32 layer and the Vita layer.
pub const VITA_LAYERS: Layers = Layers {
    dirs: &["core", "cpus/arm32", "guests/vita"],
    lifted_inc: &["core/include", "cpus/arm32/include", "guests/vita/include"],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/arm32/include",
        "cpus/arm32",
        "guests/vita",
        "guests/vita/include",
    ],
    cache: "vita-runtime",
    ..Layers::BASE
};

/// Whether `head` starts a module relift imports: a SELF (`SCE\0`) or an
/// ELF32 for ARM.
#[must_use]
pub fn is_module(head: &[u8]) -> bool {
    if relift_vita_formats::SelfFile::is_self(head) {
        return true;
    }
    head.len() >= 20 && head.starts_with(b"\x7fELF\x01\x01") && head[18] == 40 && head[19] == 0
}

fn head(path: &Path) -> Option<Vec<u8>> {
    use std::io::Read;
    if !path.metadata().ok()?.is_file() {
        return None;
    }
    let mut bytes = Vec::with_capacity(0x40);
    std::fs::File::open(path)
        .ok()?
        .take(0x40)
        .read_to_end(&mut bytes)
        .ok()?;
    Some(bytes)
}

/// Whether `path` is a Vita input: an app folder with `eboot.bin` and
/// `sce_sys/param.sfo`, or a file named `eboot.bin`, `*.self`, `*.velf` or
/// `*.elf` whose first bytes are a SELF or an ARM ELF32.
#[must_use]
pub fn is_input(path: &Path) -> bool {
    if path.is_dir() {
        return path.join("eboot.bin").is_file() && path.join("sce_sys/param.sfo").is_file();
    }
    let name = path
        .file_name()
        .map(|n| n.to_string_lossy().to_ascii_lowercase())
        .unwrap_or_default();
    let named = name == "eboot.bin" || [".self", ".velf", ".elf"].iter().any(|x| name.ends_with(x));
    named && head(path).is_some_and(|h| is_module(&h))
}

fn quote(s: &str) -> String {
    toml::Value::String(s.into()).to_string()
}

/// The module bytes and the title of an input: the file itself, or an app
/// folder's `eboot.bin` and its `PARAM.SFO` title.
fn read_input(path: &Path) -> Result<(Vec<u8>, Option<String>), BoxError> {
    if path.is_dir() {
        let mut app = relift_vita_formats::App::open(path);
        let bytes = app.boot_executable()?;
        let title = app
            .param_sfo()
            .ok()
            .and_then(|s| s.str("TITLE").map(str::to_owned));
        return Ok((bytes, title));
    }
    Ok((
        std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?,
        None,
    ))
}

/// `relift import` of the module or app folder at `path` into the project
/// in the working directory.
///
/// # Errors
///
/// The input cannot be read or its module does not map, or the import
/// directory or `relift.toml` cannot be written.
pub fn import(tk: &mut dyn Toolkit, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    let (bytes, sfo_title) = read_input(path)?;
    if !is_module(&bytes) {
        return Err(format!("{}: not a decrypted SELF or Vita ELF", path.display()).into());
    }
    let module = Module::from_elf(&bytes).map_err(|e| format!("{}: {e}", path.display()))?;
    let out = tk.import_dir(Path::new("."))?;
    std::fs::create_dir_all(&out)?;
    relift_cache::write_if_changed(&out.join(MODULE_FILE), &bytes)?;
    let title = sfo_title.unwrap_or_else(|| {
        path.file_stem()
            .map(|s| s.to_string_lossy().into_owned())
            .unwrap_or_default()
    });
    let source = relift_stage::canonical(path)?;
    let sha = program::sha256_hex(&bytes);
    let text = format!(
        "# The project file, written by relift import.\n\n[game]\nguest = \"vita\"\ntitle = {}\nimport_dir = {}\nrom = {}\nrom_sha256 = \"{sha}\"\n",
        quote(&title),
        quote(&out.display().to_string()),
        quote(&source.display().to_string()),
    );
    let wrote = tk.write_stub(Path::new("relift.toml"), &text)?;
    let code: usize = module
        .segments
        .iter()
        .filter(|s| s.exec)
        .map(|s| s.bytes.len())
        .sum();
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " {title} ({} KiB of code, {}, PlayStation Vita), into {}{}, {}",
        code / 1024,
        noun(module.stubs.len() as u64, "import"),
        out.display(),
        if wrote { "; wrote relift.toml" } else { "" },
        duration(ui.elapsed())
    )));
    Ok(())
}

struct Project {
    image_id: [u8; 32],
    bytes: Vec<u8>,
    title: String,
    app_dir: PathBuf,
}

fn project(tk: &dyn Toolkit) -> Result<Project, BoxError> {
    let t = tk.manifest()?;
    let g = t.get("game").ok_or("relift.toml has no [game]")?;
    let file = tk.cartridge(g, MODULE_FILE, None)?;
    let rom = g
        .get("rom")
        .and_then(toml::Value::as_str)
        .map(PathBuf::from)
        .filter(|p| p.is_dir());
    let app_dir = match rom {
        Some(dir) => dir,
        None => tk.import_dir_of(g.as_table())?,
    };
    Ok(Project {
        app_dir,
        image_id: tk.verify(&file, &file.bytes)?,
        bytes: file.bytes,
        title: g
            .get("title")
            .and_then(toml::Value::as_str)
            .unwrap_or_default()
            .to_owned(),
    })
}

/// The names of the module's imports from the NID database.
#[must_use]
pub fn import_names(module: &Module) -> Vec<ImportName> {
    module
        .stubs
        .values()
        .map(|s| {
            let lib = relift_vita_nids::library_name(s.library_nid)
                .map(|(n, _)| n.to_owned())
                .or_else(|| (!s.library.is_empty()).then(|| s.library.clone()));
            let func = relift_vita_nids::function_name(s.library_nid, s.nid).map(str::to_owned);
            (s.library_nid, s.nid, lib, func)
        })
        .collect()
}

/// `relift build` of the Vita project in the working directory: discovery,
/// C emission, and the program compiled and linked with the runtime's Vita
/// layer for this host.
///
/// # Errors
///
/// Mods or a cross target (not supported yet), no import, a module that
/// does not map, or a compile or link that fails.
pub fn build(
    tk: &mut dyn Toolkit,
    mods: &[PathBuf],
    release: bool,
    ui: &mut Ui,
) -> Result<Built, BoxError> {
    if !mods.is_empty() {
        return Err("mods are not supported for PlayStation Vita modules yet".into());
    }
    if tk.cross_requested() {
        return Err("a PlayStation Vita build is for this host only for now".into());
    }
    let p = project(tk)?;
    let (name, out) = tk.project_out()?;
    let cdir = out.join("c");
    std::fs::create_dir_all(&cdir)?;
    ui.title(&format!(
        "relift build: {name} ({}, {} KiB)",
        p.title,
        p.bytes.len() / 1024
    ));
    let module = Module::from_elf(&p.bytes)?;
    let row = ui.row("analyze");
    let analysis = module.analyze();
    ui.done(
        row,
        Line::new().text(format!(
            "{}, {} unresolved",
            noun(analysis.report.functions.len() as u64, "function"),
            analysis.report.unresolved.len()
        )),
    );
    let mut notes = String::new();
    for u in &analysis.report.unresolved {
        notes.push_str(&format!("{}  {}  {}\n", u.at, u.kind.name(), u.detail));
    }
    relift_cache::write_if_changed(&out.join("unresolved.txt"), notes.as_bytes())?;
    ui.begin(row, "lift");
    let lifted = program::lift(&module, &analysis, p.image_id);
    let udir = cdir.join(&lifted.dir);
    std::fs::create_dir_all(&udir)?;
    let mut files: Vec<PathBuf> = Vec::new();
    for f in &lifted.output.files {
        let path = udir.join(&f.name);
        if let Some(parent) = path.parent() {
            std::fs::create_dir_all(parent)?;
        }
        relift_cache::write_if_changed(&path, f.text.as_bytes())?;
        if f.name.ends_with(".c") {
            files.push(path);
        }
    }
    relift_cache::write_if_changed(
        &udir.join(relift_emit::PRELUDE_NAME),
        relift_emit::PRELUDE.as_bytes(),
    )?;
    for e in std::fs::read_dir(&cdir)?.flatten() {
        if e.path().is_dir() && e.file_name().to_string_lossy() != lifted.dir.as_str() {
            std::fs::remove_dir_all(e.path())?;
        }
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
            "{}, {} instructions, {} not lifted",
            noun(lifted.functions.len() as u64, "function"),
            lifted.instructions,
            lifted.unlifted.len()
        )),
    );
    let segs = program::segments(&module);
    for (k, g) in segs.iter().enumerate() {
        relift_cache::write_if_changed(&cdir.join(program::segment_file(k)), &g.bytes)?;
    }
    let title = if p.title.is_empty() {
        name.clone()
    } else {
        p.title.clone()
    };
    let mut prog = Vec::new();
    for (n, text) in [
        ("data.c", program::data_c(&segs)),
        (
            "program.c",
            program::program_c(
                &title,
                &lifted,
                &segs,
                program::module_start(&module),
                &import_names(&module),
                Some(&p.app_dir.display().to_string()),
            ),
        ),
    ] {
        let path = cdir.join(n);
        relift_cache::write_if_changed(&path, text.as_bytes())?;
        prog.push(path);
    }
    let mut doc = tk.info();
    doc.identity.platform = "vita".into();
    doc.identity.names = std::iter::once(("default".to_string(), title.clone())).collect();
    doc.identity.default_language = doc.identity.first_language();
    doc.input = relift_input::input_section(&relift_input::native_ports(STAGE.key)?);
    doc.save = Save {
        kind: "none".into(),
        ..Save::default()
    };
    tk.stamp(&mut doc)?;
    prog.push(tk.write_info(&cdir, &doc)?);
    let screenfx_llvm = tk.compile((&out, &cdir), (&files, &prog), &VITA_LAYERS, release, ui)?;
    let exe = out.join(tk.program());
    ui.summary(&Line::new().paint(Paint::Green, "built").text(format!(
        " {}, {} instructions not lifted, {} in all",
        noun(lifted.functions.len() as u64, "function"),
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

/// `relift run` of the Vita project: builds, then runs the module headless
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
    fn the_magic_names_a_module() {
        let mut elf = vec![0u8; 0x40];
        elf[..6].copy_from_slice(b"\x7fELF\x01\x01");
        elf[18] = 40;
        assert!(is_module(&elf));
        elf[18] = 3;
        assert!(!is_module(&elf));
        assert!(!is_module(b"NCCH"));
    }
}
