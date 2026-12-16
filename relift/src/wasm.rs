//! WebAssembly projects share the desktop compiler and runtime cache.

use crate::{
    cross,
    gb::Built,
    import::BoxError,
    layers::{Layers, compile_layers},
    settings::Settings,
    ui::Ui,
};
use relift_progress::Line;
use std::io::Read;
use std::path::{Path, PathBuf};

const INCLUDE: &[&str] = &["core/include", "cpus/wasm/include", "cpus/wasm"];
const HOST: Layers = Layers {
    files: &["cpus/wasm/wasm.c", "guests/wasm/run/module.c"],
    lifted_inc: INCLUDE,
    rt_inc: INCLUDE,
    cache: "wasm-runtime",
    release_compiler: false,
    game_backends: false,
    ..Layers::BASE
};

pub(crate) fn is_module(path: &Path) -> bool {
    let mut magic = [0; 4];
    path.is_file()
        && std::fs::File::open(path)
            .and_then(|mut f| f.read_exact(&mut magic))
            .is_ok()
        && magic == *b"\0asm"
}

pub(crate) fn import(settings: &Settings, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    let bytes = std::fs::read(path)?;
    relift_wasm_formats::parse(&bytes).map_err(|e| format!("{}: {e:?}", path.display()))?;
    let dir = crate::import::import_dir(settings, Path::new("."))?;
    std::fs::create_dir_all(&dir)?;
    relift_cache::write_if_changed(&dir.join("module.wasm"), &bytes)?;
    let value = toml::Value::String(crate::import::import_dir_value(settings, &dir)?);
    let stub = format!("[game]\nguest = \"wasm\"\ngame = false\nimport_dir = {value}\n");
    crate::projectfile::write_stub(Path::new("relift.toml"), &stub)?;
    ui.summary(&Line::new().text(format!("Imported {}", path.display())));
    Ok(())
}

pub(crate) fn build(
    settings: &Settings,
    mods: &[PathBuf],
    release: bool,
    target: Option<cross::Target>,
    ui: &mut Ui,
) -> Result<Built, BoxError> {
    if target.is_some() || !mods.is_empty() {
        return Err("WebAssembly supports host builds without mods only".into());
    }
    let (title, out) = crate::build::project_out(settings)?;
    let dir = out.join("c");
    std::fs::create_dir_all(&dir)?;
    let source = crate::build::import_dir(settings)?.join("module.wasm");
    let bytes = std::fs::read(&source)?;
    ui.title(&format!("relift build: {title} (WebAssembly)"));
    let built = relift_wasm::build(&bytes, "m")?;
    if let Some((pc, reason)) = built.failed.first() {
        return Err(format!("WebAssembly instruction at {pc:#x} not lifted: {reason}").into());
    }
    let mut files = Vec::new();
    for f in built.files {
        let path = dir.join(f.name);
        relift_cache::write_if_changed(&path, f.text.as_bytes())?;
        if path.extension().is_some_and(|ext| ext == "c") {
            files.push(path);
        }
    }
    let module = dir.join("module.c");
    relift_cache::write_if_changed(&module, built.module_c.as_bytes())?;
    compile_layers(
        settings,
        &out,
        &dir,
        (&files, &[module]),
        (&HOST, &[]),
        (release, None),
        ui,
    )?;
    let exe = out.join(crate::progname::program());
    ui.summary(&Line::new().text(format!("  output: {}", exe.display())));
    Ok(Built {
        exe,
        source,
        title,
        cross: None,
    })
}

pub(crate) fn run(settings: &Settings, args: &[String], ui: &mut Ui) -> Result<i32, BoxError> {
    let built = build(settings, &[], false, None, ui)?;
    let status = relift_proc::command(&built.exe).args(args).status()?;
    Ok(status.code().unwrap_or(128))
}
