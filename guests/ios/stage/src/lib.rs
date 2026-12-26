//! The iOS stage: `relift import` of an iOS or iPadOS app (an `.ipa`, an
//! extracted `.app` folder or a bare platform 2 or 6 Mach-O file) with the
//! player's macOS dyld shared cache.
//!
//! The import reads the bundle with [`relift_ios_formats`] (an encrypted
//! or simulator binary is refused by name), finds the app's closure with
//! [`relift_ios::closure`] and keeps in the import directory the
//! executable, each binary embedded in the bundle (under `bundle/` by its
//! path inside the app), the Mac's dyld and feature flags, and `ios.toml`:
//! the app, the cache's path and UUID, the cache images the closure
//! reaches and the load bias of every embedded binary. The cache is the
//! player's own and is never copied. A library no image provides fails the
//! import unless every link to it is weak.
//!
//! The build uses [`relift_macos_stage`] to lift the executable, dyld,
//! the embedded binaries and the cache images.
//! Running an iOS app is not wired yet: it needs the runtime's start-up
//! for iOS processes.

mod sysroot;

use std::io::Read;
use std::path::{Path, PathBuf};

use relift_guest::Module;
use relift_ios::closure::{Closure, Source, closure};
use relift_ios_formats::bundle::App;
use relift_ios_formats::macho::{
    PLATFORM_IOS, PLATFORM_IOS_SIMULATOR, PLATFORM_MACCATALYST, check_binary,
};
use relift_macos::{image, slice};
use relift_macos_stage::{Sysroot, open_sysroot};
use relift_objfile::macho;
use relift_progress::{Line, Paint, duration, noun};
use relift_stage::{BoxError, Built, Package, Stage, Toolkit, Ui};
use sha2::{Digest, Sha256};

use sysroot::{
    DYLD_FILE, FEATURE_FLAGS_FILE, PROGRAM_FILE, hex, high_end, place_above, project_stub, quote,
};

/// The stage of the guest table. It is probed before the macOS stage, so a
/// platform 2 or 6 Mach-O file is an iOS app.
pub const STAGE: Stage = Stage {
    key: "ios",
    label: "iOS and iPadOS",
    input: "an iOS app (.ipa or .app)",
    dev_build: true,
    package: Package::Never,
    sysroot: true,
    commands: false,
    companion: false,
    is_input,
    import: |tk, p, (root, _), ui| import(tk, p, root, ui),
    build,
    run,
    check_original: None,
    wasi: None,
    wasi_command: false,
    program_check: None,
    mod_includes: None,
    root_module: None,
    rom_patches: None,
    runtime_settings: None,
    learned_file: None,
    rom_len: None,
    system_data: None,
};

const MANIFEST: &str = "ios.toml";
const BUNDLE_DIR: &str = "bundle";

/// Where the guest sees the app's folder: the container iOS installs
/// apps in, with a fixed name for the random one.
const GUEST_ROOT: &str = "/private/var/containers/Bundle/Application/relift";

fn is_ios_platform(platform: u32) -> bool {
    matches!(
        platform,
        PLATFORM_IOS | PLATFORM_MACCATALYST | PLATFORM_IOS_SIMULATOR
    )
}

fn platform_of(bytes: &[u8]) -> Option<u32> {
    let thin = macho::thin_files(bytes).ok()?;
    let (_, slice) = thin
        .into_iter()
        .find(|(s, _)| s.cpu_type == macho::CPU_TYPE_ARM64)?;
    let m = macho::parse_macho(slice).ok()?;
    m.build_version.or(m.version_min).map(|v| v.0)
}

fn header<const N: usize>(path: &Path) -> Option<[u8; N]> {
    let mut magic = [0; N];
    path.is_file()
        .then(|| std::fs::File::open(path).ok()?.read_exact(&mut magic).ok())
        .flatten()?;
    Some(magic)
}

/// Whether `path` is an iOS app: an `.ipa`, an `.app` folder (or a folder
/// holding `Payload`), or an arm64 Mach-O file built for iOS or Mac
/// Catalyst.
#[must_use]
pub fn is_input(path: &Path) -> bool {
    if path.is_dir() {
        let ext = path.extension().and_then(|e| e.to_str());
        return (ext == Some("app") && path.join("Info.plist").is_file())
            || path.join("Payload").is_dir();
    }
    let Some(magic) = header::<8>(path) else {
        return false;
    };
    if magic.starts_with(b"PK") {
        return path.extension().and_then(|e| e.to_str()) == Some("ipa");
    }
    if !(macho::is_macho(&magic) || macho::is_fat(&magic)) {
        return false;
    }
    std::fs::read(path)
        .ok()
        .and_then(|b| platform_of(&b))
        .is_some_and(is_ios_platform)
}

/// What the import reads: an app bundle, or one Mach-O file.
enum Input {
    App(Box<App>),
    Bare,
}

struct Program {
    name: String,
    exec: String,
    bundle_id: String,
    platform: u32,
    bytes: Vec<u8>,
}

fn open_input(path: &Path) -> Result<(Input, Program), BoxError> {
    let shown = |e: &dyn std::fmt::Display| format!("{}: {e}", path.display());
    let bundle = path.is_dir() || header::<2>(path).is_some_and(|m| &m == b"PK");
    if bundle {
        let app = App::open(path).map_err(|e| shown(&e))?;
        let bytes = app.read(&app.info.executable).map_err(|e| shown(&e))?;
        let program = Program {
            name: app.name.clone(),
            exec: app.info.executable.clone(),
            bundle_id: app.info.identifier.clone(),
            platform: app.main.platform,
            bytes,
        };
        return Ok((Input::App(Box::new(app)), program));
    }
    let bytes = std::fs::read(path).map_err(|e| shown(&e))?;
    let name = path
        .file_name()
        .map_or_else(|| "program".into(), |n| n.to_string_lossy().into_owned());
    let info = check_binary(&name, &bytes).map_err(|e| shown(&e))?;
    let program = Program {
        name: name.clone(),
        exec: name,
        bundle_id: String::new(),
        platform: info.platform,
        bytes: bytes.clone(),
    };
    Ok((Input::Bare, program))
}

/// The dyld file's slice for the program's architecture.
fn thin_dyld(dyld: &[u8], arch: &str) -> Result<Vec<u8>, String> {
    slice::thin(dyld, slice::Host::Arm64, Some(arch))
        .or_else(|_| slice::thin(dyld, slice::Host::Arm64, None))
        .map(|(_, t)| t)
        .map_err(|e| format!("dyld: {e}"))
}

/// The load bias of each embedded binary, at an aligned address above
/// the program, dyld and any earlier embedded binaries.
///
/// # Errors
///
/// An image's range cannot be placed or its bias cannot be stored in TOML.
pub fn biases(
    (exec, main): (&str, &macho::MachO),
    dyld: &macho::MachO,
    extra: &[(&str, macho::MachO)],
) -> Result<Vec<u64>, BoxError> {
    let high = high_end(main).map_err(|err| format!("{exec}: {err}"))?;
    let (_, mut next) = place_above(high, dyld).map_err(|err| format!("dyld: {err}"))?;
    extra
        .iter()
        .map(|(path, m)| {
            let (bias, end) = place_above(next, m).map_err(|err| format!("{path}: {err}"))?;
            i64::try_from(bias)
                .map_err(|_| format!("{path}: Mach-O load bias does not fit TOML"))?;
            next = end;
            Ok(bias)
        })
        .collect()
}

fn unresolved(c: &Closure) -> Option<String> {
    let hard: Vec<String> = c
        .missing
        .iter()
        .filter(|m| !m.weak)
        .map(|m| format!("{} (linked by {})", m.name, m.from))
        .collect();
    (!hard.is_empty()).then(|| hard.join(", "))
}

/// `relift import` of the iOS app at `path` with the shared cache
/// `--sysroot` names.
///
/// # Errors
///
/// The input is not an unencrypted iOS or Mac Catalyst app, no cache was
/// named or it does not read, a non-weak library has no image, or the
/// import directory cannot be written.
pub fn import(
    tk: &mut dyn Toolkit,
    path: &Path,
    sysroot: Option<&Path>,
    ui: &mut Ui,
) -> Result<(), BoxError> {
    let (input, prog) = open_input(path)?;
    require_decrypted(&prog.exec, &prog.bytes)?;
    let Sysroot {
        cache_path,
        cache,
        dyld,
        feature_flags: flags,
    } = open_sysroot(path, sysroot)?;
    let c = closure(path, &cache).map_err(|e| format!("{}: {e}", path.display()))?;
    if let Some(list) = unresolved(&c) {
        return Err(format!(
            "{}: libraries no image of the shared cache or the app provides: {list}",
            path.display()
        )
        .into());
    }
    let (slice, thin) = slice::thin(&prog.bytes, slice::Host::Arm64, None)
        .map_err(|e| format!("{}: {e}", path.display()))?;
    let arch = slice.arch_name();
    let main = macho::parse_macho(&thin).map_err(|e| format!("{}: {e}", path.display()))?;
    let dyld_thin = thin_dyld(&dyld, &arch)?;
    let dyld_m = macho::parse_macho(&dyld_thin).map_err(|e| format!("dyld: {e}"))?;
    let rels: Vec<&str> = c
        .of(Source::Bundle)
        .map(|e| e.path.as_str())
        .filter(|p| *p != prog.exec)
        .collect();
    let mut files = Vec::new();
    let mut parsed = Vec::new();
    for rel in &rels {
        let Input::App(app) = &input else {
            return Err(format!("{rel}: a bare file has no bundle").into());
        };
        let bytes = app.read(rel).map_err(|e| format!("{rel}: {e}"))?;
        require_decrypted(rel, &bytes)?;
        let (_, t) =
            slice::thin(&bytes, slice::Host::Arm64, None).map_err(|e| format!("{rel}: {e}"))?;
        parsed.push((
            *rel,
            macho::parse_macho(&t).map_err(|e| format!("{rel}: {e}"))?,
        ));
        files.push(bytes);
    }
    let bias = biases((&prog.exec, &main), &dyld_m, &parsed)?;
    let out = tk.import_dir(Path::new("."))?;
    std::fs::create_dir_all(&out)?;
    let bundle = out.join(BUNDLE_DIR);
    if bundle.exists() {
        std::fs::remove_dir_all(&bundle)?;
    }
    relift_cache::write_if_changed(&out.join(PROGRAM_FILE), &prog.bytes)?;
    relift_cache::write_if_changed(&out.join(DYLD_FILE), &dyld)?;
    relift_cache::write_if_changed(&out.join(FEATURE_FLAGS_FILE), &flags)?;
    for (rel, bytes) in rels.iter().zip(&files) {
        let dest = bundle.join(rel);
        if let Some(dir) = dest.parent() {
            std::fs::create_dir_all(dir)?;
        }
        relift_cache::write_if_changed(&dest, bytes)?;
    }
    let images: Vec<&str> = c.cache_paths();
    let weak: Vec<&str> = c
        .missing
        .iter()
        .filter(|m| m.weak)
        .map(|m| m.name.as_str())
        .collect();
    let guest_exec = if matches!(input, Input::App(_)) {
        format!("{GUEST_ROOT}/{}/{}", prog.name, prog.exec)
    } else {
        format!("{GUEST_ROOT}/{}", prog.name)
    };
    let manifest = render_manifest(&Manifest {
        exec_path: &guest_exec,
        exec: &prog.exec,
        bundle_id: &prog.bundle_id,
        platform: prog.platform,
        cache: &cache_path.to_string_lossy(),
        cache_uuid: &hex(&cache.uuid),
        images: &images,
        weak: &weak,
        embedded: &rels
            .iter()
            .copied()
            .zip(bias.iter().copied())
            .collect::<Vec<_>>(),
    });
    relift_cache::write_if_changed(&out.join(MANIFEST), manifest.as_bytes())?;
    let sha = hex(&Sha256::digest(&prog.bytes));
    let text = project_stub(
        "ios",
        &arch,
        &prog.name,
        &out.display().to_string(),
        &guest_exec,
        &sha,
    );
    let wrote = tk.write_stub(Path::new("relift.toml"), &text)?;
    let cached = c.entries.len() - c.of(Source::Bundle).count();
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " {} (platform {}, {}, {} embedded, {} of the shared cache, {} weak libraries missing), into {}{}, {}",
        prog.name,
        prog.platform,
        arch,
        rels.len(),
        noun(cached as u64, "image"),
        weak.len(),
        out.display(),
        if wrote { "; wrote relift.toml" } else { "" },
        duration(ui.elapsed())
    )));
    Ok(())
}

struct Manifest<'a> {
    exec_path: &'a str,
    exec: &'a str,
    bundle_id: &'a str,
    platform: u32,
    cache: &'a str,
    cache_uuid: &'a str,
    images: &'a [&'a str],
    weak: &'a [&'a str],
    embedded: &'a [(&'a str, u64)],
}

fn render_manifest(m: &Manifest<'_>) -> String {
    let mut out = format!(
        "exec_path = {}\nexec = {}\nbundle_id = {}\nplatform = {}\ncache = {}\ncache_uuid = \"{}\"\n",
        quote(m.exec_path),
        quote(m.exec),
        quote(m.bundle_id),
        m.platform,
        quote(m.cache),
        m.cache_uuid
    );
    for (key, list) in [("images", m.images), ("weak_missing", m.weak)] {
        out.push_str(&format!("{key} = [\n"));
        for i in list {
            out.push_str(&format!("    {},\n", quote(i)));
        }
        out.push_str("]\n");
    }
    for (path, bias) in m.embedded {
        out.push_str(&format!(
            "\n[[embedded]]\npath = {}\nbias = {bias}\n",
            quote(path)
        ));
    }
    out
}

fn require_decrypted(name: &str, bytes: &[u8]) -> Result<(), BoxError> {
    for (_, bytes) in macho::thin_files(bytes).map_err(|e| format!("{name}: {e}"))? {
        let binary = macho::parse_macho(bytes).map_err(|e| format!("{name}: {e}"))?;
        if binary.encryption.is_some_and(|(_, _, id)| id != 0) {
            return Err(relift_ios_formats::Error::Encrypted { path: name.into() }.into());
        }
    }
    Ok(())
}

fn embedded_modules(
    dir: &Path,
    manifest: &toml::Table,
    executable: &[u8],
    _: &str,
) -> Result<Vec<Module>, BoxError> {
    let exec = manifest
        .get("exec")
        .and_then(toml::Value::as_str)
        .ok_or("ios.toml names no executable; run relift import again")?;
    check_binary(exec, executable)?;
    let Some(embedded) = manifest.get("embedded") else {
        return Ok(Vec::new());
    };
    let embedded = embedded
        .as_array()
        .ok_or("ios.toml: embedded must be an array")?;
    let bundle = dir.join(BUNDLE_DIR).canonicalize()?;
    embedded
        .iter()
        .map(|entry| {
            let rel = entry
                .get("path")
                .and_then(toml::Value::as_str)
                .ok_or("ios.toml: an embedded binary has no path")?;
            if Path::new(rel)
                .components()
                .any(|part| !matches!(part, std::path::Component::Normal(_)))
            {
                return Err(format!("ios.toml: invalid embedded path {rel}").into());
            }
            let bias = entry
                .get("bias")
                .and_then(toml::Value::as_integer)
                .and_then(|bias| u64::try_from(bias).ok())
                .ok_or("ios.toml: an embedded binary has no valid bias")?;
            let file = bundle.join(rel);
            let file = file
                .canonicalize()
                .map_err(|e| format!("{}: {e}; run relift import again", file.display()))?;
            if !file.starts_with(&bundle) {
                return Err(format!("ios.toml: embedded path {rel} leaves the bundle").into());
            }
            let bytes =
                std::fs::read(file).map_err(|e| format!("{rel}: {e}; run relift import again"))?;
            require_decrypted(rel, &bytes)?;
            let (_, thin) =
                slice::thin(&bytes, slice::Host::Arm64, None).map_err(|e| format!("{rel}: {e}"))?;
            check_binary(rel, &thin)?;
            let binary = macho::parse_macho(&thin).map_err(|e| format!("{rel}: {e}"))?;
            let exports = binary
                .exports(thin.as_slice())
                .into_iter()
                .filter_map(|(_, addr, _)| addr)
                .collect::<Vec<_>>();
            Ok(image::module_at(rel, &binary, &exports, bias)?)
        })
        .collect()
}

/// Lifts and links an imported iOS app and its dependency closure for this host.
///
/// # Errors
/// Missing or incompatible import data, or a failed lift, compile or link.
pub fn build(
    tk: &mut dyn Toolkit,
    _: &[PathBuf],
    release: bool,
    ui: &mut Ui,
) -> Result<Built, BoxError> {
    relift_macos_stage::build_with_modules(tk, release, (&STAGE, MANIFEST), embedded_modules, ui)
}

/// `relift run`: not wired yet.
///
/// # Errors
///
/// Always: iOS apps do not run yet.
pub fn run(_: &mut dyn Toolkit, _: &[String], _: &mut Ui) -> Result<i32, BoxError> {
    Err("iOS apps don't run yet (stage 3): the runtime's start-up for iOS processes is not built; relift build lifts the app".into())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_manifest_round_trips_through_toml() {
        let text = render_manifest(&Manifest {
            exec_path: "/a/App.app/App",
            exec: "App",
            bundle_id: "dev.x",
            platform: 2,
            cache: "/c/cache",
            cache_uuid: "00ff",
            images: &["/usr/lib/libSystem.B.dylib"],
            weak: &["/w"],
            embedded: &[("Frameworks/E.framework/E", 0x400_0000)],
        });
        let t: toml::Table = text.parse().unwrap();
        assert_eq!(t["exec"].as_str(), Some("App"));
        assert_eq!(t["weak_missing"].as_array().unwrap().len(), 1);
        assert_eq!(t["embedded"][0]["bias"].as_integer(), Some(0x400_0000));
    }
}
