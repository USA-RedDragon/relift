//! GameCube disc projects. The host program holds the code images used for
//! dispatch validation. BS2 and DI read the mounted disc at run time.
mod import;
pub use import::{import, import_with_system_data, is_disc};

use relift_cache::write_if_changed;
use relift_progress::{Discovery, Line, Paint, discover, noun};
use relift_stage::{BoxError, Built, Layers, Package, Stage, Toolkit, Ui};
use sha2::{Digest, Sha256};
use std::path::{Path, PathBuf};

/// The stage of the guest table.
pub const STAGE: Stage = Stage {
    key: "gc",
    label: "GameCube and Wii",
    input: "a GameCube disc image or decrypted Wii partition",
    dev_build: true,
    package: Package::Never,
    sysroot: false,
    companion: false,
    is_input: is_disc,
    import: |tk, p, _, ui| import(tk, p, ui),
    build,
    run,
    check_original: None,
    wasi: None,
    root_module: None,
    rom_patches: None,
    runtime_settings: None,
    learned_file: None,
    rom_len: None,
    system_data: Some(|tk, p, data, ui| import_with_system_data(tk, p, Some(data), ui)),
};

const INCLUDE: &[&str] = &[
    "core/include",
    "core",
    "cpus/ppc/include",
    "cpus/ppc",
    "guests/gc",
    "guests/gc/run",
    "guests/gc/run/include",
];

const LAYERS: Layers = Layers {
    dirs: &["core", "cpus/ppc", "guests/gc", "guests/gc/run"],
    lifted_inc: INCLUDE,
    rt_inc: INCLUDE,
    cache: "gc-runtime",
    release_compiler: false,
    lifted_defines: |_| vec!["-fno-strict-aliasing".into(), "-D_GNU_SOURCE".into()],
    rt_defines: |_| vec!["-fno-strict-aliasing".into()],
    ..Layers::BASE
};

fn flipper(tk: &dyn Toolkit, rt: &Path) -> Result<(PathBuf, PathBuf), BoxError> {
    const NAME: &str = "librelift_gpu_flipperc.a";
    const HINT: &str = "use the launcher to install rustlib-flipper, or build it from a matching source checkout with Cargo";
    let cache = relift_stage::canonical(tk.cache_root()?)?;
    let prebuilt = cache.join("gc-flipper-prebuilt");
    if let Some(lib) = tk.managed_library(
        "RELIFT_FLIPPER_COMPONENT",
        ("rustlib-flipper", NAME),
        &["std"],
        &prebuilt,
    )? {
        let header = include_bytes!("../../../../gpus/flipperc/include/rlfl.h");
        return Ok((lib, header_dir(&prebuilt, "rlfl.h", header)?));
    }
    let dir = rt.join("../gpus/flipperc");
    let target = cache.join("gc-flipper");
    let out = relift_proc::command("cargo")
        .args(["build", "--locked", "--release", "--quiet", "--target-dir"])
        .arg(&target)
        .current_dir(&dir)
        .output()
        .map_err(|e| format!("building Flipper in {}: {e}; {HINT}", dir.display()))?;
    if !out.status.success() {
        return Err(format!("building Flipper: {}", String::from_utf8_lossy(&out.stderr)).into());
    }
    Ok((target.join("release").join(NAME), dir.join("include")))
}

/// Writes the header `name` with `bytes` into a folder of `root` named by
/// its SHA-256; the folder.
fn header_dir(root: &Path, name: &str, bytes: &[u8]) -> Result<PathBuf, BoxError> {
    let include = root
        .join("include")
        .join(relift_stage::hex(&relift_stage::sha256(bytes)));
    std::fs::create_dir_all(&include)?;
    write_if_changed(&include.join(name), bytes)?;
    Ok(include)
}

fn program(
    cdir: &Path,
    disc: &Path,
    dol: &[u8],
    app: &[u8],
    wii: bool,
) -> Result<PathBuf, BoxError> {
    let mut text = String::new();
    for (symbol, file, bytes) in [("dol", "main.dol", dol), ("loader", "loader.bin", app)] {
        write_if_changed(&cdir.join(file), bytes)?;
        text.push_str(&relift_guest::blob::blob_c(
            symbol,
            &format!("c/{file}"),
            bytes,
        ));
    }
    let path = disc.to_str().ok_or("GameCube disc path is not UTF-8")?;
    let literal: String = path.bytes().map(|b| format!("\\{b:03o}")).collect();
    text.push_str(&format!(
        "\n#define DISC \"{literal}\"\n#define DOL_LEN {}\n#define APP_LEN {}\n#define MODEL {}\n",
        dol.len(),
        app.len(),
        if wii { "RL_GC_WII" } else { "RL_GC_GAMECUBE" }
    ));
    text.push_str(include_str!("program.c"));
    let src = cdir.join("program.c");
    write_if_changed(&src, text.as_bytes())?;
    Ok(src)
}

/// Include the generated file list so a partially evicted cache is rebuilt.
fn sources(cdir: &Path, mut key: Sha256) -> Result<(Vec<PathBuf>, [u8; 32]), BoxError> {
    let mut files = Vec::new();
    let mut dirs = vec![cdir.join("dol"), cdir.join("app")];
    for entry in std::fs::read_dir(cdir)? {
        let path = entry?.path();
        if path.is_dir()
            && path.file_name().and_then(|n| n.to_str()).is_some_and(|n| {
                n.strip_prefix("rel")
                    .is_some_and(|id| id.parse::<u32>().is_ok())
            })
        {
            dirs.push(path);
        }
    }
    for dir in dirs {
        if dir.is_dir() {
            for entry in std::fs::read_dir(dir)? {
                let path = entry?.path();
                if path.extension().is_some_and(|ext| ext == "c" || ext == "h") {
                    files.push(path);
                }
            }
        }
    }
    files.sort();
    for file in &files {
        key.update(file.strip_prefix(cdir)?.as_os_str().as_encoded_bytes());
        key.update(file.metadata()?.len().to_le_bytes());
    }
    files.retain(|file| file.extension().is_some_and(|ext| ext == "c"));
    Ok((files, key.finalize().into()))
}

/// Callback discovery uses the region in the disc header as well as the
/// apploader entry, code and trailer. Invalidate before updating either unit.
fn units(
    tk: &dyn Toolkit,
    import: &Path,
    cdir: &Path,
    (dol, loader): (&[u8], &[u8]),
    modules: &std::collections::BTreeMap<u32, Vec<u8>>,
    ui: &mut Ui,
    row: usize,
) -> Result<Vec<PathBuf>, BoxError> {
    let mut hash = Sha256::new();
    let tool = relift_liftcache::sha256(tk.lift_hash("gc").unwrap_or_default().as_bytes());
    hash.update(tool);
    let (header, _) =
        relift_stage::header::<32>(&import.join("disc.iso")).ok_or("missing disc header")?;
    hash.update(header);
    hash.update(Sha256::digest(dol));
    hash.update(Sha256::digest(loader));
    for (id, bytes) in modules {
        hash.update(id.to_le_bytes());
        hash.update(Sha256::digest(bytes));
    }
    let stamp = cdir.join("gc.key");
    let (files, key) = sources(cdir, hash.clone())?;
    if std::fs::read(&stamp).ok().as_deref() == Some(&key) {
        ui.begin(row, "lift");
        return Ok(files);
    }
    write_if_changed(&stamp, &[])?;
    // A module dropped from the disc leaves no directory behind to compile.
    for entry in std::fs::read_dir(cdir)? {
        let path = entry?.path();
        let id = path
            .file_name()
            .and_then(|n| n.to_str())
            .and_then(|n| n.strip_prefix("rel"))
            .and_then(|id| id.parse::<u32>().ok());
        if path.is_dir() && id.is_some_and(|id| !modules.contains_key(&id)) {
            std::fs::remove_dir_all(&path)?;
        }
    }
    discover(ui, row, "lift", "on disc", |report| {
        let mut visits = 0;
        relift_gc::disc::emit_with_progress(import, cdir, tool, modules, &mut |name, count| {
            visits += count;
            let unit = if visits == 1 {
                "entry visit"
            } else {
                "entry visits"
            };
            let event = Discovery::new(visits as u64, unit).note(name.to_owned());
            report(if visits == 1 {
                event.milestone()
            } else {
                event
            });
        })
    })?;
    let (files, key) = sources(cdir, hash)?;
    write_if_changed(&stamp, &key)?;
    Ok(files)
}

/// Build the project's disc for the host.
///
/// # Errors
/// An unsupported target or mod, missing import, or a lift or build failure.
pub fn build(
    tk: &mut dyn Toolkit,
    mods: &[PathBuf],
    release: bool,
    ui: &mut Ui,
) -> Result<Built, BoxError> {
    if tk.cross_requested() || !mods.is_empty() {
        return Err("GameCube supports native host builds without mods only".into());
    }
    let (name, out) = tk.project_out()?;
    let game = tk.merged(Path::new("relift.toml"))?;
    let import = tk.import_dir_of(game.get("game").and_then(toml::Value::as_table))?;
    let disc = relift_stage::canonical(import.join("disc.iso"))?;
    let dol = std::fs::read(import.join("main.dol"))?;
    let loader = std::fs::read(import.join("apploader.img"))?;
    let app = loader.get(32..).ok_or("truncated apploader")?;
    let cdir = out.join("c");
    std::fs::create_dir_all(&cdir)?;
    let lock = relift_cache::lock_file(&out.join("gc.lock"))?;
    lock.lock()?;
    ui.title(&format!("relift build: {name} (GameCube)"));
    // The disc's relocatable modules (loose, LZ11 or in RARC archives) are
    // lifted with the DOL and registered for OSLink.
    let modules = relift_gc_formats::disc::modules(&mut std::fs::File::open(&disc)?)?;
    let (header, _) = relift_stage::header::<32>(&disc).ok_or("missing disc header")?;
    let wii = relift_gc_formats::disc::is_wii(&header);
    let row = ui.row("DOL, apploader and modules");
    let files = units(&*tk, &import, &cdir, (&dol, &loader), &modules, ui, row)?;
    ui.done(
        row,
        Line::new().text(format!(
            "{}, {}",
            noun(modules.len() as u64, "module"),
            noun(files.len() as u64, "file")
        )),
    );
    let prog = program(&cdir, &disc, &dol, app, wii)?;
    let project = tk.merged(Path::new("relift.toml"))?;
    let game = project.get("game").ok_or("missing [game] table")?;
    let title = game
        .get("title")
        .and_then(toml::Value::as_str)
        .unwrap_or(&name);
    let mut doc = tk.info();
    doc.identity.platform = "gc".into();
    doc.identity.title_id = game
        .get("title_id")
        .and_then(toml::Value::as_str)
        .map(String::from);
    doc.identity.version = game
        .get("version")
        .and_then(toml::Value::as_integer)
        .map(|v| v.to_string());
    doc.identity.names.insert("default".into(), title.into());
    doc.identity.default_language = doc.identity.first_language();
    doc.save.kind = "raw".into();
    doc.save.chip = Some("memory-card".into());
    doc.save.location = Some("save".into());
    tk.stamp(&mut doc)?;
    let info = tk.write_info(&cdir, &doc)?;
    let (lib, include) = flipper(&*tk, &tk.runtime_dir()?)?;
    let screenfx_llvm = tk.compile_with(
        (&out, &cdir),
        (&files, &[prog, info]),
        &LAYERS,
        (Some(&include), &[lib]),
        release,
        ui,
    )?;
    let exe = out.join(tk.program());
    ui.summary(
        &Line::new()
            .paint(Paint::Green, "built")
            .text(format!(" {}", exe.display())),
    );
    Ok(Built {
        exe,
        source: disc,
        title: title.to_string(),
        screenfx_llvm,
    })
}

/// Build and run, forwarding the program's card, disc and UART options.
///
/// # Errors
/// The build or the launch failed.
pub fn run(tk: &mut dyn Toolkit, args: &[String], ui: &mut Ui) -> Result<i32, BoxError> {
    let built = build(tk, &[], false, ui)?;
    Ok(relift_proc::command(built.exe)
        .args(args)
        .status()?
        .code()
        .unwrap_or(128))
}
