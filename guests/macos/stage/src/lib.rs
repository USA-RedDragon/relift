//! The macOS stage: `relift import` of an arm64 or x86_64 Mach-O program (thin or fat)
//! with the player's dyld shared cache, `relift build` of a native program
//! from it, and `relift run`.
//!
//! The import copies the executable into the project's import directory,
//! finds the cache's images the program's code can reach
//! ([`relift_macos::images::reached`]) and lists them in `macos.toml` with
//! the cache's path and UUID. `--sysroot` names the cache's main file (or the
//! folder holding `dyld_shared_cache_arm64e`). The cache is the player's own
//! and is never copied into the project. The build picks the slice of a fat
//! file ([`relift_macos::slice`], `game.slice` forces one), lifts the program,
//! the cache's dyld and every listed image into a unit each, and links them
//! with the runtime's core, A64 and macOS layers; at run time the macOS layer
//! maps the cache and starts its dyld as the kernel does.

use std::path::{Path, PathBuf};

use relift_guest::Module;
use relift_info::Save;
use relift_macos::{cpu, image, images, lift, program, slice};
use relift_macos_formats::dsc::Cache;
use relift_objfile::macho;

use relift_progress::{Discovery, Line, Paint, discover_events, duration, noun};
use relift_stage::{BoxError, Built, Layers, Package, ProgramCheck, Stage, Toolkit, Ui};

/// The stage of the guest table. `--sysroot` names the player's dyld
/// shared cache.
pub const STAGE: Stage = Stage {
    key: "macos",
    label: "macOS",
    input: "a Mac program",
    dev_build: true,
    package: Package::Never,
    sysroot: true,
    commands: false,
    companion: false,
    is_input: is_executable,
    import: |tk, p, (root, _), ui| import(tk, p, root, ui),
    build: |tk, _, release, ui| build(tk, release, ui),
    run,
    check_original: None,
    wasi: None,
    wasi_command: false,
    root_module: None,
    rom_patches: None,
    runtime_settings: None,
    learned_file: None,
    rom_len: None,
    system_data: None,
    program_check: Some(ProgramCheck {
        any_original: false,
        check: preflight_original,
    }),
    mod_includes: None,
};

const PROGRAM_FILE: &str = "program";
const DYLD_FILE: &str = "dyld";
/// The Mac's feature-flags object (`com.apple.featureflags.shm`), as
/// `runtime/tools/macos/shmcap.c` writes it on the player's Mac.
const FEATURE_FLAGS_FILE: &str = "featureflags.shm";
const MANIFEST: &str = "macos.toml";

const LAYERS: [&str; 3] = ["core", "cpus/arm64", "guests/macos"];

/// The runtime directories an x86_64 slice compiles.
const LAYERS_X64: [&str; 3] = ["core", "cpus/x64", "guests/macos"];

const MACOS_LAYERS: Layers = Layers {
    dirs: &LAYERS,
    lifted_inc: &["core/include", "cpus/arm64/include", "guests/macos"],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/arm64/include",
        "cpus/arm64",
        "guests/macos",
    ],
    lifted_opt: "-O0",
    cache: "macos-runtime",
    cx16: true,
    share_lifted: true,
    lifted_defines: data_tbi,
    rt_defines: data_tbi,
    ..Layers::BASE
};

/// The x86_64 slice: the macOS layer for the x64 CPU (`RL_MAC_X64`), its
/// two far 64 GiB slots behind the address table (`RL_ADDR_TABLE`) and its
/// code spread over the cache's subcaches dispatched through code windows
/// (`RL_CODE_WINDOWS`), in lifted code and runtime alike.
const MACOS_LAYERS_X64: Layers = Layers {
    dirs: &LAYERS_X64,
    lifted_inc: &["core/include", "cpus/x64/include", "guests/macos"],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/x64/include",
        "cpus/x64",
        "guests/macos",
    ],
    lifted_opt: "-O0",
    cache: "macos-runtime-x64",
    cx16: true,
    share_lifted: true,
    lifted_defines: x64_defines,
    rt_defines: x64_defines,
    ..Layers::BASE
};

fn x64_defines(_: bool) -> Vec<String> {
    let mut d: Vec<String> = ["-DRL_MAC_X64", "-DRL_ADDR_TABLE", "-DRL_CODE_WINDOWS"]
        .map(String::from)
        .to_vec();
    // The CPU the lifter takes: the commpage and hw.optional advertise only it.
    d.push(format!(
        "-DRL_MAC_X86_CPUID_EDX={:#x}u",
        lift::x86_features::edx()
    ));
    d.push(format!(
        "-DRL_MAC_X86_CPUID_ECX={:#x}u",
        lift::x86_features::ecx()
    ));
    d
}

/// `-DRL_ARM64_DATA_TBI` when the guest's address layout ignores the top
/// byte of data addresses (`relift/arm64/abi.h`): the lifted code and the
/// runtime both strip it, so a tagged pointer reaches the same memory and
/// the same exclusive monitor as the Mac's.
fn data_tbi(_: bool) -> Vec<String> {
    relift_macos::cpu::VA
        .tbi
        .then(|| "-DRL_ARM64_DATA_TBI".to_string())
        .into_iter()
        .collect()
}

/// Whether `path` is a Mach-O file or a fat file with a slice relift lifts.
#[must_use]
pub fn is_executable(path: &Path) -> bool {
    if !relift_stage::header::<8>(path)
        .is_some_and(|(b, _)| macho::is_macho(&b) || macho::is_fat(&b))
    {
        return false;
    }
    std::fs::read(path).is_ok_and(|b| {
        macho::thin_files(&b).is_ok_and(|t| {
            t.iter().any(|(s, _)| {
                s.cpu_type == macho::CPU_TYPE_ARM64 || s.cpu_type == macho::CPU_TYPE_X86_64
            })
        })
    })
}

fn quote(s: &str) -> String {
    toml::Value::String(s.into()).to_string()
}

fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

/// The cache's main file from `--sysroot`: the file itself, or the cache
/// inside a folder (the arm64e one, else the x86_64 one).
#[must_use]
pub fn cache_file(root: &Path) -> PathBuf {
    if root.is_dir() {
        let arm = root.join("dyld_shared_cache_arm64e");
        let x86 = root.join("dyld_shared_cache_x86_64");
        if !arm.is_file() && x86.is_file() {
            x86
        } else {
            arm
        }
    } else {
        root.to_path_buf()
    }
}

/// Whether a shared cache of `arch` (its header's) serves an x86_64 slice.
#[must_use]
pub fn x86_cache(arch: &str) -> bool {
    arch.starts_with("x86_64")
}

/// The `relift.toml` import writes: the slice it chose is recorded, so the
/// build lifts that slice and not the one this host would pick first.
fn project_stub(slice: &str, title: &str, out: &Path, exec: &str, sha: &str) -> String {
    format!(
        "# The project file, written by relift import.\n\n[game]\nguest = \"macos\"\nslice = {}\ntitle = {}\nimport_dir = {}\nprogram = {}\nprogram_sha256 = \"{sha}\"\n",
        quote(slice),
        quote(title),
        quote(&out.display().to_string()),
        quote(exec),
    )
}

/// The player's Mac files of the `--sysroot` folder or cache an import of
/// the program at `path` reads: the shared cache's canonical path and the
/// open cache, the Mac's `/usr/lib/dyld` and its feature flags.
pub struct Sysroot {
    /// The shared cache's main file, canonical.
    pub cache_path: PathBuf,
    /// The open shared cache.
    pub cache: Cache,
    /// The bytes of the Mac's `/usr/lib/dyld`.
    pub dyld: Vec<u8>,
    /// The bytes of the Mac's feature flags (`com.apple.featureflags.shm`).
    pub feature_flags: Vec<u8>,
}

/// Opens the player's Mac files for the program at `path` from `sysroot`
/// (the shared cache, or the folder holding it).
///
/// # Errors
///
/// No sysroot was named, or the cache, dyld or the feature flags are
/// missing or do not read.
pub fn open_sysroot(path: &Path, sysroot: Option<&Path>) -> Result<Sysroot, BoxError> {
    let root = sysroot.ok_or_else(|| {
        format!(
            "{}: a macOS program runs on the Mac's own system libraries: pass --sysroot with the dyld shared cache \
             (dyld_shared_cache_arm64e, or the folder holding it, copied from /System/Volumes/Preboot/Cryptexes/OS/System/Library/dyld)",
            path.display()
        )
    })?;
    let cache_path = relift_stage::canonical(cache_file(root))?;
    let cache = Cache::open(&cache_path)?;
    let dyld_path = [
        cache_path.with_file_name("dyld"),
        root.join("dyld"),
        root.join("usr/lib/dyld"),
    ]
    .into_iter()
    .find(|p| p.is_file())
    .ok_or_else(|| {
        format!(
            "{}: the Mac's /usr/lib/dyld is needed beside the shared cache (copy it as dyld into {})",
            path.display(),
            root.display()
        )
    })?;
    let dyld_bytes =
        std::fs::read(&dyld_path).map_err(|e| format!("{}: {e}", dyld_path.display()))?;
    let flags_path = [
        cache_path.with_file_name(FEATURE_FLAGS_FILE),
        root.join(FEATURE_FLAGS_FILE),
    ]
    .into_iter()
    .find(|p| p.is_file())
    .ok_or_else(|| {
        format!(
            "{}: the Mac's feature flags (com.apple.featureflags.shm) are needed beside the shared cache: build \
             runtime/tools/macos/shmcap.c on the Mac, run it as `shmcap {FEATURE_FLAGS_FILE}` and copy the file into {}",
            path.display(),
            root.display()
        )
    })?;
    let flags_bytes =
        std::fs::read(&flags_path).map_err(|e| format!("{}: {e}", flags_path.display()))?;
    Ok(Sysroot {
        cache_path,
        cache,
        dyld: dyld_bytes,
        feature_flags: flags_bytes,
    })
}

/// `relift import` of the Mach-O program at `path` with the shared cache
/// `--sysroot` names.
///
/// # Errors
///
/// The file is not a Mach-O program relift takes, no cache was named or it
/// does not read, or the import directory cannot be written.
pub fn import(
    tk: &mut dyn Toolkit,
    path: &Path,
    sysroot: Option<&Path>,
    ui: &mut Ui,
) -> Result<(), BoxError> {
    let bytes = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let Sysroot {
        cache_path,
        cache,
        dyld: dyld_bytes,
        feature_flags: flags_bytes,
    } = open_sysroot(path, sysroot)?;
    // The cache picks the slice: an x86_64 cache runs the x86_64 slice.
    let (s, thin) = if x86_cache(&cache.arch) {
        slice::thin(&bytes, slice::Host::Arm64, Some("x86_64"))
    } else {
        slice::thin(&bytes, slice::Host::Arm64, None)
            .or_else(|_| slice::thin(&bytes, slice::Host::this(), None))
    }
    .map_err(|e| format!("{}: {e}", path.display()))?;
    let m = macho::parse_macho(&thin).map_err(|e| format!("{}: {e}", path.display()))?;
    let roots: Vec<&str> = m.dylibs.iter().map(|d| d.name.as_str()).collect();
    let reached = images::reached(&cache, &roots)?;
    let out = tk.import_dir(Path::new("."))?;
    std::fs::create_dir_all(&out)?;
    relift_cache::write_if_changed(&out.join(PROGRAM_FILE), &bytes)?;
    relift_cache::write_if_changed(&out.join(DYLD_FILE), &dyld_bytes)?;
    relift_cache::write_if_changed(&out.join(FEATURE_FLAGS_FILE), &flags_bytes)?;
    let exec = relift_stage::canonical(path)?
        .to_string_lossy()
        .replace('\\', "/");
    let mut manifest = format!(
        "exec_path = {}\ncache = {}\ncache_uuid = \"{}\"\nimages = [\n",
        quote(&exec),
        quote(&cache_path.to_string_lossy()),
        hex(&cache.uuid)
    );
    for i in &reached {
        manifest.push_str(&format!("    {},\n", quote(&i.path)));
    }
    manifest.push_str("]\n");
    relift_cache::write_if_changed(&out.join(MANIFEST), manifest.as_bytes())?;
    let title = path
        .file_name()
        .and_then(|s| s.to_str())
        .unwrap_or("program")
        .to_string();
    let sha: String = hex(&relift_stage::sha256(&bytes));
    let text = project_stub(&s.arch_name(), &title, &out, &exec, &sha);
    let wrote = tk.write_stub(Path::new("relift.toml"), &text)?;
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " {title} ({} bytes, macOS {}, {} of the shared cache), into {}{}, {}",
        bytes.len(),
        s.arch_name(),
        noun(reached.len() as u64, "image"),
        out.display(),
        if wrote { "; wrote relift.toml" } else { "" },
        duration(ui.elapsed())
    )));
    Ok(())
}

struct Project {
    dir: PathBuf,
    manifest: toml::Table,
    bytes: Vec<u8>,
    dyld: Vec<u8>,
    feature_flags: PathBuf,
    exec_path: String,
    title: String,
    cache: PathBuf,
    cache_uuid: String,
    images: Vec<String>,
    slice: Option<String>,
}

fn project(tk: &dyn Toolkit, manifest: &str) -> Result<Project, BoxError> {
    let t: toml::Table = std::fs::read_to_string("relift.toml")?.parse()?;
    let g = t
        .get("game")
        .and_then(|v| v.as_table())
        .ok_or("relift.toml has no [game]")?;
    let originals = ["game.program", "game.import_dir"]
        .into_iter()
        .filter_map(|slot| tk.original(slot).map(|p| (slot.to_string(), p)))
        .collect();
    load_project(g, &originals, manifest)
}

fn load_project(
    g: &toml::Table,
    originals: &std::collections::BTreeMap<String, PathBuf>,
    manifest: &str,
) -> Result<Project, BoxError> {
    let original = originals.get("game.program").map(PathBuf::as_path);
    let s = |k: &str| g.get(k).and_then(|v| v.as_str()).map(String::from);
    let dir = originals
        .get("game.import_dir")
        .cloned()
        .or_else(|| s("import_dir").map(PathBuf::from));
    if manifest != MANIFEST && original.is_some() && !g.contains_key("program_sha256") {
        return Err(
            "the imported closure needs a pinned game.program; run relift import again".into(),
        );
    }
    let bytes = relift_stage::read_program(g, original, dir.as_deref(), PROGRAM_FILE)?;
    let dir = dir.ok_or_else(|| {
        format!("game.import_dir is required for dyld, feature flags and {manifest}")
    })?;
    let dyld = std::fs::read(dir.join(DYLD_FILE)).map_err(|e| {
        format!(
            "{}: {e}; run relift import again",
            dir.join(DYLD_FILE).display()
        )
    })?;
    let feature_flags = dir.join(FEATURE_FLAGS_FILE);
    if !feature_flags.is_file() {
        return Err(format!(
            "{}: missing; run relift import again",
            feature_flags.display()
        )
        .into());
    }
    let m: toml::Table = std::fs::read_to_string(dir.join(manifest))
        .map_err(|e| {
            format!(
                "{}: {e}; run relift import again",
                dir.join(manifest).display()
            )
        })?
        .parse()?;
    let ms = |k: &str| m.get(k).and_then(|v| v.as_str()).map(String::from);
    Ok(Project {
        dir,
        bytes,
        dyld,
        feature_flags,
        exec_path: s("program")
            .or_else(|| ms("exec_path"))
            .unwrap_or_else(|| "/program".into()),
        title: s("title").unwrap_or_else(|| "program".into()),
        cache: PathBuf::from(
            ms("cache")
                .ok_or_else(|| format!("{manifest} names no cache; run relift import again"))?,
        ),
        cache_uuid: ms("cache_uuid").unwrap_or_default(),
        images: m
            .get("images")
            .and_then(|v| v.as_array())
            .map(|a| {
                a.iter()
                    .filter_map(|p| p.as_str().map(String::from))
                    .collect()
            })
            .unwrap_or_default(),
        slice: s("slice"),
        manifest: m,
    })
}

/// Checks a program bound with `--original game.program` against the
/// project before anything is cached.
///
/// # Errors
///
/// The bound program does not read, has no slice relift lifts, or its
/// shared cache does not fit it.
pub fn preflight_original(tk: &mut dyn Toolkit) -> Result<(), BoxError> {
    let p = project(&*tk, MANIFEST)?;
    let (s, thin) = slice::thin(&p.bytes, slice::Host::this(), p.slice.as_deref())?;
    let m = macho::parse_macho(&thin).map_err(|e| format!("game.program: {e}"))?;
    checked_cache(
        &p,
        s.cpu_type == macho::CPU_TYPE_X86_64,
        &s.arch_name(),
        (&m.dylibs, tk.original("game.program").is_some()),
    )
    .map(drop)
}

fn checked_cache(
    p: &Project,
    x64: bool,
    arch: &str,
    (dylibs, bound): (&[macho::Dylib], bool),
) -> Result<Cache, BoxError> {
    let cache = Cache::open(&p.cache)?;
    if x64 != x86_cache(&cache.arch) {
        return Err(format!(
            "the {} slice cannot run on the {} shared cache {}; import it again with the cache of its architecture",
            arch,
            cache.arch,
            p.cache.display()
        )
        .into());
    }
    if hex(&cache.uuid) != p.cache_uuid {
        return Err(format!(
            "{} is not the shared cache the import read; run relift import again",
            p.cache.display()
        )
        .into());
    }
    if bound {
        for d in dylibs {
            if d.kind != macho::LinkKind::Weak && cache.find(&d.name).is_none() {
                return Err(format!(
                    "missing macOS dependency {} in the selected shared cache",
                    d.name
                )
                .into());
            }
        }
    }
    Ok(cache)
}

/// `relift build` of the project in the working directory for this host.
///
/// # Errors
///
/// No import, a cache that changed or is gone, a slice this build cannot
/// lift, or a failed compile or link.
pub fn build(tk: &mut dyn Toolkit, release: bool, ui: &mut Ui) -> Result<Built, BoxError> {
    build_with_modules(
        tk,
        release,
        (&STAGE, MANIFEST),
        |_, _, _, _| Ok(Vec::new()),
        ui,
    )
}

/// Builds using the named stage's import manifest. `extra` receives the
/// import directory, manifest, selected thin executable and its architecture
/// and returns modules to lift after the cache images.
///
/// # Errors
///
/// As [`build`].
pub fn build_with_modules(
    tk: &mut dyn Toolkit,
    release: bool,
    (stage, manifest): (&Stage, &str),
    extra: impl FnOnce(&Path, &toml::Table, &[u8], &str) -> Result<Vec<Module>, BoxError>,
    ui: &mut Ui,
) -> Result<Built, BoxError> {
    if tk.cross_requested() {
        return Err(format!("{} programs build for this host only so far", stage.label).into());
    }
    let mut p = project(&*tk, manifest)?;
    let bound = manifest == MANIFEST && tk.original("game.program").is_some();
    let (s, thin) = slice::thin(&p.bytes, slice::Host::this(), p.slice.as_deref())?;
    let x64 = s.cpu_type == macho::CPU_TYPE_X86_64;
    let ordered = tk.weakly_ordered();
    let m = macho::parse_macho(&thin).map_err(|e| format!("{}: {e}", p.title))?;
    let extra = extra(&p.dir, &p.manifest, &thin, &s.arch_name())?;
    let cache = checked_cache(&p, x64, &s.arch_name(), (&m.dylibs, bound))?;
    if bound {
        let roots: Vec<_> = m.dylibs.iter().map(|d| d.name.as_str()).collect();
        p.images = images::reached(&cache, &roots)?
            .into_iter()
            .map(|i| i.path)
            .collect();
    }
    let (name, out) = tk.project_out()?;
    ui.title(&format!(
        "relift build: {name} ({}, {}, {} images)",
        p.title,
        s.arch_name(),
        p.images.len() + 3 + extra.len()
    ));
    let mut modules = vec![image::module(
        &p.title,
        &m,
        &m.exports(&thin[..])
            .into_iter()
            .filter_map(|(_, a, _)| a)
            .collect::<Vec<_>>(),
    )?];
    let (_, dyld_thin) = slice::thin(&p.dyld, slice::Host::Arm64, Some(&s.arch_name()))
        .or_else(|_| slice::thin(&p.dyld, slice::Host::Arm64, None))
        .map_err(|e| format!("dyld: {e}"))?;
    let dyld_file = macho::parse_macho(&dyld_thin).map_err(|e| format!("dyld: {e}"))?;
    let high = m
        .segment_commands
        .iter()
        .map(|s| s.vmaddr + s.vmsize)
        .max()
        .unwrap_or(0);
    let dyld_bias = high.div_ceil(0x10_0000) * 0x10_0000 - dyld_file.header_address();
    let dyld_exports: Vec<u64> = dyld_file
        .exports(&dyld_thin[..])
        .into_iter()
        .filter_map(|(_, a, _)| a)
        .collect();
    modules.push(image::module_at(
        "/usr/lib/dyld",
        &dyld_file,
        &dyld_exports,
        dyld_bias,
    )?);
    let dyld = cache.image(cache.dyld.0)?;
    modules.push(image::module("dyld", &dyld, &cache.exports(&dyld))?);
    for path in &p.images {
        let i = cache
            .find(path)
            .ok_or_else(|| format!("{path} is not in the shared cache; run relift import again"))?;
        let im = cache.image(i.addr)?;
        modules.push(image::module(path, &im, &cache.exports(&im))?);
    }
    let cdir = out.join("c");
    std::fs::create_dir_all(&cdir)?;
    let mut all = thin.clone();
    all.extend_from_slice(&dyld_thin);
    all.extend_from_slice(&cache.uuid);
    for path in &p.images {
        all.extend_from_slice(path.as_bytes());
        all.push(0);
    }
    if ordered {
        all.extend_from_slice(b"x86-tso");
    }
    for module in &extra {
        all.extend_from_slice(&(module.name.len() as u64).to_le_bytes());
        all.extend_from_slice(module.name.as_bytes());
        all.extend_from_slice(&module.base.to_le_bytes());
        all.extend_from_slice(&relift_stage::sha256(&module.image));
    }
    modules.extend(extra);
    let id = relift_stage::sha256(&all);
    let failed: std::sync::Mutex<Option<String>> = std::sync::Mutex::new(None);
    let write = |i: usize, f: relift_emit::File| {
        let udir = cdir.join("unit").join(i.to_string());
        let wrote = std::fs::create_dir_all(&udir)
            .and_then(|()| relift_cache::write_if_changed(&udir.join(&f.name), f.text.as_bytes()));
        if let Err(e) = wrote {
            failed
                .lock()
                .unwrap_or_else(std::sync::PoisonError::into_inner)
                .get_or_insert_with(|| format!("{}: {e}", udir.join(&f.name).display()));
        }
    };
    let row = ui.row("lift");
    let (mut explored, mut lifted) = (0, 0u64);
    let results = discover_events(
        ui,
        row,
        "analyze",
        &format!("in {}", noun(modules.len() as u64, "image")),
        |send| {
            let on = |index, event| send((index, event));
            if x64 {
                let fe = lift::X64.ordered(ordered);
                lift::lift_images_with(&fe, &modules, id, &write, &on)
            } else {
                let fe = relift_cpu_arm64::frontend::Arm64 {
                    cpu: cpu::apple_m2(),
                };
                lift::lift_images_with(&fe, &modules, id, &write, &on)
            }
        },
        |ui, (index, event)| {
            match event {
                relift_analyze::Progress::Found { .. } => explored += 1,
                relift_analyze::Progress::Lifted { .. } => lifted += 1,
            }
            let unit = if explored == 1 {
                "entry explored"
            } else {
                "entries explored"
            };
            let mut update = Discovery::new(explored, unit)
                .note(format!("{lifted} lifted, {}", modules[index].name));
            if explored == 1 && lifted == 0 {
                update = update.milestone();
            }
            update.render(ui, row);
        },
    );
    if let Some(e) = failed
        .into_inner()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
    {
        return Err(e.into());
    }
    let mut files = Vec::new();
    let mut units = Vec::new();
    let mut list = String::new();
    let (mut functions, mut instructions, mut not_lifted) = (0, 0, 0);
    for (i, l) in results.iter().enumerate() {
        let udir = cdir.join("unit").join(i.to_string());
        std::fs::create_dir_all(&udir)?;
        files.extend(
            l.files
                .iter()
                .filter(|n| n.ends_with(".c"))
                .map(|n| udir.join(n)),
        );
        relift_cache::write_if_changed(
            &udir.join(relift_emit::PRELUDE_NAME),
            relift_emit::PRELUDE.as_bytes(),
        )?;
        for u in &l.unlifted {
            list.push_str(&format!(
                "{}\t{:09x}  {}\n",
                modules[i].name, u.at, u.failure.message
            ));
        }
        units.push(lift::unit_symbol(i));
        functions += l.functions;
        instructions += l.instructions;
        not_lifted += l.unlifted.len();
    }
    ui.done(
        row,
        Line::new().text(format!(
            "{}, {}, {} not lifted",
            noun(functions as u64, "function"),
            noun(instructions as u64, "instruction"),
            not_lifted
        )),
    );
    relift_cache::write_if_changed(&out.join("unlifted.txt"), list.as_bytes())?;
    let lo = modules.iter().map(|m| m.base).min().unwrap_or(0) & !0x3fff;
    let hi = modules
        .iter()
        .map(|m| m.base + m.image.len() as u64)
        .max()
        .unwrap_or(0)
        .div_ceil(0x4000)
        * 0x4000;
    // An x86_64 program's code is the text of each image, far apart: the
    // dispatch table covers only the windows it touches.
    let code_ranges: Vec<(u64, u64)> = if x64 {
        modules
            .iter()
            .map(|m| (m.base, m.base + m.image.len() as u64))
            .collect()
    } else {
        Vec::new()
    };
    let mut uuid = [0u8; 16];
    uuid.copy_from_slice(&cache.uuid);
    let mut prog = Vec::new();
    for f in program::program_files(
        &m,
        &thin,
        &program::Description {
            name: &p.title,
            exec_path: &p.exec_path,
            cache_path: &p.cache.to_string_lossy(),
            feature_flags_path: &p.feature_flags.to_string_lossy(),
            cache_uuid: uuid,
            code: (lo, hi),
            units: &units,
            image_id: id,
            dyld: (&dyld_file, &dyld_thin, dyld_bias),
            code_ranges: &code_ranges,
            x64,
        },
    ) {
        let path = cdir.join(&f.name);
        relift_cache::write_if_changed(&path, &f.bytes)?;
        if f.name.ends_with(".c") {
            prog.push(path);
        }
    }
    let mut doc = tk.info();
    doc.identity.platform = stage.key.into();
    doc.identity.names = std::iter::once(("default".to_string(), p.title.clone())).collect();
    doc.identity.default_language = doc.identity.first_language();
    doc.save = Save {
        kind: "none".into(),
        ..Save::default()
    };
    tk.stamp(&mut doc)?;
    prog.push(tk.write_info(&cdir, &doc)?);
    let layers = if x64 {
        &MACOS_LAYERS_X64
    } else {
        &MACOS_LAYERS
    };
    tk.compile((&out, &cdir), (&files, &prog), layers, release, ui)?;
    let exe = out.join(tk.program());
    ui.summary(&Line::new().paint(Paint::Green, "built").text(format!(
        " {functions} functions, {instructions} instructions lifted, {not_lifted} not lifted, {} in all",
        duration(ui.elapsed())
    )));
    ui.summary(&Line::new().text(format!("  output: {}", exe.display())));
    Ok(Built {
        exe,
        source: PathBuf::new(),
        title: String::new(),
        screenfx_llvm: false,
    })
}

/// `relift run`: builds, then runs the program with `args`; returns its
/// exit code.
///
/// # Errors
///
/// As [`build`], or the program cannot start.
pub fn run(tk: &mut dyn Toolkit, args: &[String], ui: &mut Ui) -> Result<i32, BoxError> {
    let built = build(tk, false, ui)?;
    let status = relift_proc::command(&built.exe).args(args).status()?;
    Ok(status.code().unwrap_or(128))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_project_file_names_the_slice_the_import_chose() {
        let t: toml::Table = project_stub("arm64e", "echo", Path::new("/i"), "/bin/echo", "ab")
            .parse()
            .expect("parses");
        let g = t["game"].as_table().expect("game");
        assert_eq!(g["slice"].as_str(), Some("arm64e"));
        assert_eq!(g["guest"].as_str(), Some("macos"));
        assert_eq!(g["program"].as_str(), Some("/bin/echo"));
    }

    #[test]
    fn mac_original_checks_the_whole_file_before_looking_for_dyld() {
        let path = Path::new(env!("CARGO_MANIFEST_DIR")).join("Cargo.toml");
        let game: toml::Table = format!("program_sha256='{}'", "0".repeat(64))
            .parse()
            .unwrap();
        let originals = [("game.program".into(), path)].into();
        let error = load_project(&game, &originals, MANIFEST).err().unwrap();
        assert!(error.to_string().contains("game.program_sha256"));
    }

    #[test]
    fn mac_original_reads_dyld_and_flags_from_the_bound_import_dir() {
        let dir = std::env::temp_dir().join(format!("relift-dyld-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let picked = dir.join("picked");
        relift_cache::write_if_changed(&picked, b"selected").unwrap();
        relift_cache::write_if_changed(&dir.join(PROGRAM_FILE), b"stale").unwrap();
        relift_cache::write_if_changed(&dir.join(DYLD_FILE), b"loader").unwrap();
        relift_cache::write_if_changed(&dir.join(FEATURE_FLAGS_FILE), b"flags").unwrap();
        relift_cache::write_if_changed(&dir.join(MANIFEST), b"cache='cache'").unwrap();
        let game = "program='/bin/example'".parse().unwrap();
        let originals = [
            ("game.program".into(), picked),
            ("game.import_dir".into(), dir.clone()),
        ]
        .into();
        let p = load_project(&game, &originals, MANIFEST).unwrap();
        assert_eq!(p.bytes, b"selected");
        assert_eq!(p.exec_path, "/bin/example");
        assert_eq!(p.dyld, b"loader");
        assert_eq!(p.feature_flags, dir.join(FEATURE_FLAGS_FILE));
        std::fs::remove_dir_all(dir).unwrap();
    }
}
