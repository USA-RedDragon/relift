//! Read-only build preflight for the launcher. Do not unpack the runtime,
//! create signing keys or execute tools named in an untrusted project.

use std::collections::BTreeMap;
use std::io::{Read as _, Seek as _, SeekFrom};
use std::path::Path;

use crate::import::{BoxError, cache_root};
use crate::settings::Settings;
use crate::{android, build, cross, guests, ios};
use serde_json::json;

pub(crate) mod access;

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

/// An existing project determines the build. Before import, use the same
/// input probe as `import`. The guest that takes the rest counts as none.
fn host_guest(
    manifest: Option<&toml::Table>,
    source: Option<&Path>,
) -> Result<Option<&'static guests::Guest>, BoxError> {
    let guest = if manifest.is_some_and(|doc| doc.contains_key("game")) {
        Some(guests::of_project()?)
    } else {
        source.map(guests::of_input)
    };
    Ok(guest.filter(|g| g.whole().is_none()))
}

fn switch_build(manifest: Option<&toml::Table>, source: Option<&Path>) -> bool {
    if manifest.is_some_and(|doc| doc.contains_key("game")) {
        return guests::of_project().is_ok_and(|g| g.whole().is_some());
    }
    let has_main = |root: &Path| {
        let main = root.join("exefs/main");
        let mut magic = [0; 4];
        main.is_file()
            && std::fs::File::open(main)
                .and_then(|mut file| file.read_exact(&mut magic))
                .is_ok()
            && &magic == b"NSO0"
    };
    source.is_some_and(|path| {
        has_main(path)
            || has_main(&path.join("base"))
            || path
                .join("updates")
                .read_dir()
                .is_ok_and(|entries| entries.flatten().any(|entry| has_main(&entry.path())))
            || crate::info::open_nup(path).is_some()
    })
}

fn linux_rustlib(source: &Path) -> Option<&'static str> {
    let mut header = [0; 20];
    std::fs::File::open(source)
        .ok()?
        .read_exact(&mut header)
        .ok()?;
    match (&header[..6], u16::from_le_bytes([header[18], header[19]])) {
        (b"\x7fELF\x02\x01", 183) => Some("ARM64 run-time code library"),
        (b"\x7fELF\x01\x01", 3) => Some("x86 run-time code library"),
        _ => None,
    }
}

fn rustlib_rows(
    settings: &Settings,
    source: Option<&Path>,
    manifest: Option<&toml::Table>,
    out: &Path,
    tools: &mut BTreeMap<String, bool>,
) {
    if env!("RELIFT_TARGET") != "x86_64-unknown-linux-gnu" {
        return;
    }
    let Ok(guest) = host_guest(manifest, source) else {
        return;
    };
    match guest.map(|g| g.key) {
        Some("gc") => {
            tools.insert("Flipper library".into(), false);
        }
        Some("linux") => {
            let imported = crate::import::import_dir_of(
                settings,
                manifest
                    .and_then(|doc| doc.get("game"))
                    .and_then(toml::Value::as_table),
            )
            .ok()
            .map(|root| root.join("program"));
            let row = imported
                .as_deref()
                .and_then(linux_rustlib)
                .or_else(|| source.and_then(linux_rustlib));
            if let Some(row) = row {
                tools.insert(row.into(), false);
            }
        }
        None if switch_build(manifest, source) => {
            if crate::switch::shaders::has_programs(out) {
                tools.insert("Shader translator library".into(), false);
            }
            if out.join("c/rtcode.c").is_file() {
                tools.insert("ARM64 run-time code library".into(), false);
            }
        }
        _ => {}
    }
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
    let cache_identity = relift_cache::directory_identity(&cache).ok();
    let cache = match &cache_identity {
        Some(path) => crate::paths::plain(path.clone()),
        None => std::path::absolute(cache)?,
    };
    let name = crate::import::cache_project_name(Path::new("."))?.ok_or("no project name")?;
    let slot = crate::import::project_cache_slot(&cache, Path::new("."), &name, false)?;
    let dir = cache.join(&slot);
    let namespace = cache_identity.map(|path| path.join(slot));
    let t = &settings.toolchain;
    let found = |p: &Path, name| build::tool(p, name).is_some_and(|path| access::executable(&path));
    let runtime = if settings.runtime_dir.as_os_str().is_empty() {
        !build::RUNTIME_PACK.is_empty() || build::checkout_runtime().is_some()
    } else {
        settings.runtime_dir.join("core").is_dir()
    };
    let mut tools = BTreeMap::from([
        ("Ninja".to_string(), found(&t.ninja, "ninja")),
        ("relift runtime".to_string(), runtime),
    ]);
    let manifest = crate::projectfile::merged(Path::new(crate::projectfile::FILE)).ok();
    let library = manifest
        .as_ref()
        .is_some_and(|doc| doc.contains_key("library"));
    let source = source.filter(|_| !library);
    let mut appimage_supported = false;
    let x86_av1 = !library
        && runtime
        && (settings.runtime_dir.as_os_str().is_empty()
            || crate::runtime_link::has_dav1d_glue(&settings.runtime_dir))
        && switch_build(manifest.as_ref(), source)
        && crate::runtime_link::dav1d_expected(&cache)
        && !crate::runtime_link::dav1d_asm_disabled();
    for name in targets {
        let target = cross::target(name)?;
        if x86_av1 && crate::runtime_link::dav1d_nasm_format(target).is_some() {
            tools.insert(
                "NASM".into(),
                crate::runtime_link::nasm_executable().is_some(),
            );
        }
        match target {
            None => {
                rustlib_rows(
                    settings,
                    source,
                    manifest.as_ref(),
                    &dir.join("build").join(name),
                    &mut tools,
                );
                let guest = host_guest(manifest.as_ref(), source);
                let compiler = if matches!(guest, Ok(Some(g)) if g.key == "windows") {
                    found(&t.zig, "zig")
                } else {
                    build::c_compiler(t).is_ok_and(|cc| access::executable(Path::new(&cc[0])))
                };
                tools.insert("C compiler".into(), compiler);
                if let Some(available) = crate::pgo::profile_tool_available(settings) {
                    tools.insert("llvm-profdata".into(), available);
                }
                appimage_supported = !library
                    && cfg!(target_os = "linux")
                    && guest.is_ok_and(|g| g.is_none_or(|g| g.package == guests::Package::Always));
                if appimage_supported && settings.package.appimage != "never" {
                    tools.insert(
                        "AppImage runtime".into(),
                        crate::appimage_runtime::cached(&cache, std::env::consts::ARCH).is_some(),
                    );
                    tools.insert(
                        "AppImage tool".into(),
                        crate::appimage_tool::find(&t.appimagetool, &cache)
                            .is_some_and(|path| access::executable(&path)),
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
                if cfg!(target_os = "linux") {
                    tools.insert(
                        format!("Apple SDK ({})", i.name),
                        matches!(crate::apple::select(&cache, i, None), Ok(Some(_))),
                    );
                    tools.insert("Clang".into(), found(&t.clang, "clang"));
                    for name in ["ld64.lld", "rcodesign"] {
                        tools.insert(name.into(), found(Path::new(""), name));
                    }
                } else {
                    tools.insert(format!("Xcode ({})", i.sdk), ios::Xcode::find(i).is_ok());
                }
                let with_vk = !library
                    && (switch_build(manifest.as_ref(), source)
                        || matches!(host_guest(manifest.as_ref(), source), Ok(Some(g)) if g.key == "n64"));
                apple_libraries(&mut tools, &cache, i, with_vk);
            }
        }
    }
    let work = source.and_then(workload).or_else(|| {
        let game = manifest.as_ref()?.get("game")?.as_table()?;
        workload(&crate::import::import_dir_of(settings, Some(game)).ok()?)
    });
    let kib = settings.emit.shard_kib.max(settings.emit.piece_kib);
    let mut data = json!({
        "tools": tools,
        "appimage_supported": appimage_supported,
        "available_bytes": relift_build::available_memory(),
        "cpus": relift_build::job_count(0), "jobs": settings.jobs,
        "job_bytes": relift_build::compile_memory(u64::from(kib) << 10),
        "work": work,
    });
    data["cache_namespace"] = serde_json::to_value(namespace)?;
    let logs: Vec<_> = targets
        .iter()
        .map(|t| dir.join("build").join(t).join(".ninja_log"))
        .collect();
    data["logs"] = serde_json::to_value(logs)?;
    let arch = std::env::consts::ARCH;
    if tools.contains_key("AppImage runtime")
        && let Some(sha256) = crate::appimage_runtime::expected(arch)
    {
        data["appimage_runtime"] = json!({
            "tag": crate::appimage_runtime::TAG,
            "legacy_tag": crate::appimage_runtime::LEGACY_TAG,
            "arch": arch,
            "sha256": sha256,
            "cache": std::path::absolute(&cache)?.to_str(),
        });
    }
    println!("{data}");
    Ok(())
}

fn apple_libraries(
    tools: &mut BTreeMap<String, bool>,
    cache: &Path,
    t: ios::Target,
    with_vk: bool,
) {
    if with_vk {
        tools.insert(
            format!("MoltenVK ({})", t.name),
            apple_archive(&ios::Deps::moltenvk(cache, t), t),
        );
    }
    if with_vk || ios::Deps::required(cache, t) {
        tools.insert(
            format!("Apple libraries ({})", t.name),
            ios::Deps::find(cache, t).is_ok_and(|deps| {
                apple_archive(&deps.sdl3_lib, t) && apple_archive(&deps.opus_lib, t)
            }),
        );
    }
}

fn apple_archive(path: &Path, target: ios::Target) -> bool {
    if !path.is_file() {
        return false;
    }
    if target.sdk != "macosx" {
        return true;
    }
    let cpu = match target.triple.split('-').next() {
        Some("aarch64") => 0x0100_000c,
        Some("x86_64") => 0x0100_0007,
        _ => return false,
    };
    std::fs::File::open(path)
        .ok()
        .and_then(|file| mac_archive_cpu(file, cpu))
        .unwrap_or(false)
}

fn mac_archive_cpu(mut file: std::fs::File, cpu: u32) -> Option<bool> {
    let mut limit = file.metadata().ok()?.len();
    let mut magic = [0; 8];
    file.read_exact(&mut magic).ok()?;
    if magic[..4] == 0xcafe_babe_u32.to_be_bytes() {
        let n = u32::from_be_bytes(magic[4..].try_into().ok()?);
        let mut found = false;
        for _ in 0..n.min(64) {
            let mut entry = [0; 20];
            file.read_exact(&mut entry).ok()?;
            if entry[..4] != cpu.to_be_bytes() {
                continue;
            }
            let offset = u64::from(u32::from_be_bytes(entry[8..12].try_into().ok()?));
            let size = u64::from(u32::from_be_bytes(entry[12..16].try_into().ok()?));
            let end = offset + size;
            if offset < 8 + 20 * u64::from(n) || size < 8 || end > limit {
                return None;
            }
            limit = end;
            file.seek(SeekFrom::Start(offset)).ok()?;
            file.read_exact(&mut magic).ok()?;
            found = true;
            break;
        }
        if !found {
            return Some(false);
        }
    }
    if &magic != b"!<arch>\n" {
        return None;
    }
    let decimal = |bytes: &[u8]| std::str::from_utf8(bytes).ok()?.trim().parse::<u64>().ok();
    for _ in 0..16 {
        if file.stream_position().ok()?.checked_add(60)? > limit {
            return None;
        }
        let mut header = [0; 60];
        file.read_exact(&mut header).ok()?;
        if &header[58..] != b"`\n" {
            return None;
        }
        let size = decimal(&header[48..58])?;
        let start = file.stream_position().ok()?;
        let end = start.checked_add(size)?;
        if end > limit {
            return None;
        }
        let name_len = if header.starts_with(b"#1/") {
            decimal(&header[3..16])?
        } else {
            0
        };
        if size.checked_sub(name_len)? >= 32 {
            file.seek(SeekFrom::Start(start + name_len)).ok()?;
            file.read_exact(&mut magic).ok()?;
            if magic[..4] == 0xfeed_facf_u32.to_le_bytes() {
                return Some(magic[4..] == cpu.to_le_bytes());
            }
        }
        file.seek(SeekFrom::Start(end.checked_add(size % 2)?))
            .ok()?;
    }
    None
}

#[cfg(test)]
mod tests {
    use super::*;

    fn archive(cpu: u32) -> Vec<u8> {
        let mut bytes =
            b"!<arch>\nobject.o/       0           0     0     644     32        `\n".to_vec();
        bytes.extend(
            [0xfeed_facf, cpu, 0, 1, 0, 0, 0, 0]
                .into_iter()
                .flat_map(u32::to_le_bytes),
        );
        bytes
    }

    fn universal(cpus: [u32; 2]) -> Vec<u8> {
        let slices = cpus.map(archive);
        let mut bytes = [0xcafe_babe_u32, 2]
            .into_iter()
            .flat_map(u32::to_be_bytes)
            .collect::<Vec<_>>();
        let mut offset = 48;
        for (cpu, slice) in cpus.into_iter().zip(&slices) {
            let size = u32::try_from(slice.len()).unwrap();
            bytes.extend(
                [cpu, 0, offset, size, 0]
                    .into_iter()
                    .flat_map(u32::to_be_bytes),
            );
            offset += size;
        }
        bytes.extend(slices.into_iter().flatten());
        bytes
    }

    #[test]
    fn mac_readiness_checks_static_archive_cpu() {
        let root = std::env::temp_dir().join(format!(
            "relift-mac-archive-{}",
            crate::appimage_runtime::unique()
        ));
        let cpus = [0x0100_000c, 0x0100_0007];
        let found = ios::MAC_TARGETS
            .into_iter()
            .zip(cpus)
            .map(|(target, cpu)| {
                let install = |dir: &str, lib: &str, content: &[u8]| {
                    let p = root
                        .join("sdk")
                        .join(dir)
                        .join(target.sdk_dir)
                        .join("lib")
                        .join(lib);
                    std::fs::create_dir_all(p.parent().unwrap()).unwrap();
                    relift_cache::write_if_changed(&p, content).unwrap();
                };
                let probe = || {
                    let mut tools = BTreeMap::new();
                    apple_libraries(&mut tools, &root, target, true);
                    [
                        tools[&format!("Apple libraries ({})", target.name)],
                        tools[&format!("MoltenVK ({})", target.name)],
                    ]
                };
                let wrong = cpus.into_iter().find(|&c| c != cpu).unwrap();
                install("sdl3", "libSDL3.a", &archive(wrong));
                install("opus", "libopus.a", &archive(cpu));
                install("moltenvk", "libMoltenVK.a", &archive(wrong));
                let mismatched = probe();
                install("sdl3", "libSDL3.a", &archive(cpu));
                install("moltenvk", "libMoltenVK.a", &universal(cpus));
                let matched = probe();
                install("opus", "libopus.a", b"not an archive");
                let malformed = probe();
                (target.name, mismatched, matched, malformed)
            })
            .collect::<Vec<_>>();
        std::fs::remove_dir_all(root).unwrap();
        for (name, mismatched, matched, malformed) in found {
            assert_eq!(mismatched, [false, false], "{name}: wrong CPU");
            assert_eq!(
                matched,
                [true, true],
                "{name}: matching thin and universal archives"
            );
            assert_eq!(malformed, [false, true], "{name}: malformed archive");
        }
    }
}
