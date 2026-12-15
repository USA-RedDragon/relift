//! Read-only build preflight for the launcher. Do not unpack the runtime,
//! create signing keys or execute tools named in an untrusted project.

use std::collections::BTreeMap;
use std::path::Path;

use crate::import::{BoxError, cache_root};
use crate::settings::Settings;
use crate::{android, build, cross, ios};
use serde_json::json;

/// Return just the program bytes. Counting the RomFS would make the size of
/// the textures and movies dominate the estimated compilation time.
pub(crate) fn workload(source: &Path) -> Option<(&'static str, u64)> {
    use relift_switch_formats::nup::UpdateSelect;
    let module = |name: &str| matches!(name, "rtld" | "main" | "sdk") || name.starts_with("subsdk");
    if source
        .extension()
        .is_some_and(|ext| ext.eq_ignore_ascii_case("nup"))
    {
        let title = crate::info::open_nup(source)?
            .effective_title(UpdateSelect::Newest)
            .ok()?;
        let bytes = title
            .exefs
            .iter()
            .filter(|(name, _)| module(name))
            .map(|(_, e)| e.size)
            .fold(0u64, u64::saturating_add);
        return Some(("exefs", bytes));
    }
    if source.is_file() {
        return Some(("image", source.metadata().ok()?.len()));
    }
    for file in ["rom.gb", "rom.gba", "rom.nds", "rom.z64", "rom.bin"] {
        if let Ok(meta) = source.join(file).metadata() {
            return Some(("image", meta.len()));
        }
    }
    let entries = source
        .join("exefs")
        .read_dir()
        .or_else(|_| source.read_dir())
        .ok()?;
    let bytes = entries
        .flatten()
        .filter(|e| module(&e.file_name().to_string_lossy()))
        .filter_map(|e| e.metadata().ok())
        .filter(std::fs::Metadata::is_file)
        .map(|m| m.len())
        .fold(0u64, u64::saturating_add);
    (bytes > 0).then_some(("exefs", bytes))
}

/// Print a snapshot for the selected targets, using the build's own tool
/// resolution and compiler memory model.
///
/// # Errors
///
/// A target is unknown or the cache directory cannot be resolved.
pub fn describe(
    settings: &Settings,
    targets: &[String],
    source: Option<&Path>,
) -> Result<(), BoxError> {
    let cache = cache_root(settings)?;
    let project = crate::paths::canonical(".")?;
    let dir = cache
        .join("projects")
        .join(project.file_name().ok_or("no project name")?);
    let t = &settings.toolchain;
    let found = |p: &Path, name| build::tool(p, name).is_some_and(|path| path.is_file());
    let runtime = if settings.runtime_dir.as_os_str().is_empty() {
        Path::new(build::RUNTIME_DIR).join("core").is_dir() || !build::RUNTIME_PACK.is_empty()
    } else {
        settings.runtime_dir.join("core").is_dir()
    };
    let mut tools = BTreeMap::from([
        ("Ninja".to_string(), found(&t.ninja, "ninja")),
        ("relift runtime".to_string(), runtime),
    ]);
    for name in targets {
        match cross::target(name)? {
            None => {
                let compiler = if build::tool(&t.clang, "clang").is_some() {
                    found(&t.clang, "clang")
                } else {
                    found(&t.zig, "zig")
                };
                tools.insert("C compiler".into(), compiler);
                if cfg!(target_os = "linux") {
                    tools.insert(
                        "AppImage tool".into(),
                        found(&t.appimagetool, "appimagetool"),
                    );
                }
            }
            Some(cross::Target::Android(a)) => {
                tools.insert("Android SDK".into(), android::Sdk::find(settings).is_ok());
                tools.insert(
                    format!("Android NDK ({})", a.abi),
                    android::Ndk::find(settings, a).is_ok(),
                );
                tools.insert(
                    format!("Android libraries ({})", a.abi),
                    android::Deps::find(&cache, a).is_ok(),
                );
            }
            Some(cross::Target::Ios(i)) => {
                tools.insert(format!("Xcode ({})", i.sdk), ios::Xcode::find(i).is_ok());
                tools.insert(
                    format!("iOS libraries ({})", i.sdk),
                    ios::Deps::find(&cache, i).is_ok(),
                );
            }
        }
    }
    let work = source.and_then(workload).or_else(|| {
        let doc = crate::projectfile::merged(Path::new("relift.toml")).ok()?;
        let game = doc.get("game")?.as_table()?;
        workload(&crate::import::import_dir_of(settings, Some(game)).ok()?)
    });
    let kib = settings.emit.shard_kib.max(settings.emit.piece_kib);
    let data = json!({
        "tools": tools,
        "available_bytes": relift_build::available_memory(),
        "cpus": relift_build::job_count(0), "jobs": settings.jobs,
        "job_bytes": relift_build::compile_memory(u64::from(kib) << 10),
        "work": work,
        "logs": targets.iter().map(|t| dir.join("build").join(t).join(".ninja_log")).collect::<Vec<_>>(),
    });
    println!("{data}");
    Ok(())
}
